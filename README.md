# efidrm

A native FreeBSD KMS driver for the EFI framebuffer — one fixed mode,
dumb buffers, legacy KMS — so a Wayland compositor (πWM) can draw on any
UEFI machine with **no GPU vendor driver, no drm-kmod, no LinuxKPI, no
linuxulator, and no drm2** (the in-base DRM core deprecated with
`gone_in(16)`).

Status: **post-step-5 hardening verified on the lab host** — a temporary boot
environment loaded the VM-object buffer, per-open event queue, and DRM master
implementation at 1920x1080, passed the full root/unprivileged regression
suite, and reached an authenticated πWM desktop through greetd. The validated
BE is now the default; the previous BE remains available for recovery. amdgpu
and Linuxulator stay unloaded. See [docs/PLAN.md](docs/PLAN.md),
[docs/design.md](docs/design.md), [docs/gem-design.md](docs/gem-design.md),
and [docs/flip-events.md](docs/flip-events.md).

## Development

[docs/PLAN.md](docs/PLAN.md) is the living development plan and the
source of truth for status. **The rule:** every step lands as its own
commit with docs updated in the same commit — PLAN.md (status,
findings), design.md (decisions, contract), README (build/run). A step
is done when the commit says what was verified and the docs say what
was learned.

## Safety: do not run scanout tests on a live GPU

The firmware framebuffer may be inside a GPU's VRAM BAR. On the original
RX 580 test host it was live amdgpu memory: writing it mangled the display
and caused GPU resets. A later guard-test load also exposed a failed-load
cleanup bug and panicked the host. That cleanup is fixed and the normal
load/unload path is now verified live with amdgpu disabled. **Never load
efidrm while amdgpu or another vendor DRM driver is active.**

When another DRM driver owns `card0`, efidrm refuses to load. The
`hw.efidrm.allow_with_gpu=1` override is only for read-only VERSION/GET_CAP/
GETRESOURCES discovery. Never use it for SETCRTC, PAGE_FLIP, DPMS changes,
`efidrm-fbtest`, modetest `-s`/`-v`, or πWM. The guard cannot protect
against a GPU driver loaded after efidrm, so the real target must prevent
vendor GPU drivers from loading at all.

## Build

Needs the kernel source tree (`/usr/src/sys`) matching the running
kernel, and libdrm for the test client (`pkg install libdrm`).

```sh
make -C kmod              # builds kmod/efidrm.ko
make -C test              # builds test/efidrm-{test,fbtest,evtest,evqtest,gemtest,authtest,stress,faulttest}
make -C test/modetest     # builds test/modetest/modetest (vendored from libdrm)
make -C test/card0fixture # harmless card0-name reservation for guard testing
make -C driver/ellesmere  # resource-only physical AMD skeleton; disabled by default
```

## Run on a GPU-driver-less UEFI target

On the lab host, keep amdgpu disabled for the entire test session.
Object IDs are connector 1, encoder 2 and CRTC 3.

```sh
doas kldload /home/dann/code/efidrm/kmod/efidrm.ko
dmesg | tail                    # EFI framebuffer and /dev/dri/card0 ready
./test/efidrm-bootgpu-test             # standalone HMETA layout/malformed-input checks
./test/efidrm-test /dev/dri/card0
./test/efidrm-evtest /dev/dri/card0   # 240 flips through libdrm's event handler
./test/efidrm-evqtest /dev/dri/card0  # per-open queues and the 128-event cap
./test/efidrm-gemtest /dev/dri/card0  # buffer lifetime, per-open handles
./test/efidrm-authtest /dev/dri/card0 # master, magic auth, per-open plane cap
./test/efidrm-stress /dev/dri/card0 30  # racing clients; then check the sysctl
./test/efidrm-faulttest /dev/dri/card0 30  # frees buffers under page-fault load
sysctl hw.efidrm_buf_bytes            # must be 0 with no client running
./test/modetest/modetest -M efidrm -c -e -p
./test/modetest/modetest -M efidrm -s 1@3:1024x768@XR24
./test/modetest/modetest -M efidrm -s 1@3:1024x768@XR24 -v
doas ./test/efidrm-fbtest /dev/dri/card0
doas kldunload efidrm
```

The smoke test checks identity, capabilities, client caps and mode-object
discovery without writing scanout. efidrm-evtest validates 240 events per
run: cookie, CRTC object ID, sequence, monotonic timestamp and poll wakeup.
modetest's `-v` test requires the `@XR24` format suffix and animates with
immediate flip completion (there is no physical vblank to pace it).
efidrm-fbtest reads visible-mode pixels back through /dev/mem and measures
copy time. Its bounds are `height × pitch`, not the firmware's potentially
larger reserved framebuffer allocation. efidrm-gemtest checks that
mappings outlive their handle and their fd, that handles cannot be
over-dropped or used from another open, and that close reclaims
framebuffers; `efidrm-gemtest /dev/dri/card0 10` then holds its mappings
for ten seconds so `kldunload efidrm` can be run underneath them.
Only one open is DRM master and only it may change the display: start a
second compositor while the first still runs and it is refused with
EACCES. Root is authenticated and may take master at will, so run
efidrm-authtest (and anything else touching PRIME) as an ordinary
video-group user as well as root. efidrm-stress races eight threads over shared and private opens; it is
most useful on an INVARIANTS/WITNESS kernel (which needs a matching
`zfs.ko` on a ZFS root). Buffer memory is wired and capped by
`hw.efidrm_buf_max`, by default a quarter of RAM. The same driver and πWM were also
verified in an isolated FreeBSD 15.1 UEFI bhyve guest at 1920×1080.

## Ellesmere resource-only staging

The first physical GPU milestone is identification and PCI resource ownership,
not modesetting. See [docs/ellesmere.md](docs/ellesmere.md) for the host BAR map,
firmware limitations, hardware substates, and register contract. The module
never maps or accesses MMIO in this milestone.

One-shot BE `este-ellesmere-rsrc-88c04ff9` is staged but **has not been run**.
Its late-boot test reserves/releases BAR 0 and BAR 5, then restores vgapci,
efidrm, and the graphical session. The previous BE remains persistent and stock
UEFI recovery remains available. After an explicitly approved test boot, inspect:

```sh
doas cat /var/run/ellesmere-attach-test.log
bectl list
```

Acceptance requires `ELLESMERE_ATTACH_TEST=PASS`, `ELLESMERE_RESTORE=PASS`, and a
normal efidrm/πWM session. If restoration fails, greetd stays disabled in the
temporary BE; use SSH for diagnostics or select the persistent/stock recovery
entry. A resource-only PASS is not evidence of register or display-engine
support.

## Safe card0-collision test

The fixture reserves only the device name. It has no framebuffer, ioctl or
mmap backing and never touches GPU memory. Start with both modules absent:

```sh
doas kldload test/card0fixture/card0fixture.ko
doas kldload kmod/efidrm.ko       # must fail with EBUSY; no card1, no panic
kldstat -m efidrm                  # must report no such module
doas kldunload card0fixture
doas kldload kmod/efidrm.ko       # normal recovery must work
./test/efidrm-test /dev/dri/card0
doas kldunload efidrm
```

## πWM on efidrm

With efidrm loaded, amdgpu absent, and no other graphical session running:

```sh
doas service seatd onestart
mkdir -p /tmp/piwm-efidrm-runtime && chmod 700 /tmp/piwm-efidrm-runtime
env XDG_RUNTIME_DIR=/tmp/piwm-efidrm-runtime \
    WLR_BACKENDS=drm WLR_DRM_DEVICES=/dev/dri/card0 \
    WLR_RENDERER=pixman LIBSEAT_BACKEND=seatd \
    ../piwm/build/src/piwm --debug --no-xwayland \
    --startup 'sleep 10' --exit-with-startup
doas service seatd onestop
doas kldunload efidrm
```

The startup/exit options make the smoke run finish by itself. Remove them
for an interactive lab session. Unload is refused with EBUSY while cdev or
PRIME fds are open; after clients close, it proceeds normally. To exercise
that guard, `./test/efidrm-evtest /dev/dri/card0 3` holds two PRIME fds for
three seconds before completing its normal 240-flip test.

## Lab boot into πWM

`tools/lab-boot.sh` installs the built module and efidrm-aware
`piwm-session`, enables efidrm/seatd/greetd, selects the largest available
UEFI GOP mode up to 5K (`efi_max_resolution=5k`), disables Linuxulator,
reserves ttyv0 for the graphical session, and preserves ttyv1–ttyv7 as
recovery consoles. It refuses to install if amdgpu is loaded or another driver owns
card0. Configuration backups use the `.efidrm-backup` suffix.

```sh
make -C kmod
doas tools/lab-boot.sh install
# Inspect loader.conf, rc.conf, ttys and /usr/local/etc/greetd/config.toml.
doas reboot
```

A successful boot shows the πWM greeter using pixman and card0. After sign-
in, `piwm-session` starts the normal user desktop. Boot messages and the
kernel vt console remain visible until πWM takes over; there is no graphical
boot splash yet. Keep the recovery gettys enabled during bring-up.

To restore every backed-up configuration and binary:

```sh
doas tools/lab-boot.sh rollback
doas reboot
```

If the kernel cannot reach userspace on this ZFS lab host, the loader
recovery is to unload the attempted modules, load only `kernel`,
`opensolaris`, and `zfs`, and boot single-user. Disable `efidrm_load` or run
the rollback script once the system is accessible, then reboot. Do not keep
retrying a panicking loader configuration.

## Layout

```
kmod/efidrm_abi.h    the vendored DRM uapi + layout constraints (read first)
kmod/efidrm.c        module glue, cdev, per-open state, EFI fb probe, WC mapping
kmod/efidrm_ioctl.c  ioctl dispatch, identity surface, master and auth
kmod/efidrm_kms.c    mode objects, ADDFB*, SETCRTC, PAGE_FLIP, vblank
kmod/efidrm_gem.c    VM-object dumb buffers, per-open handles, d_mmap_single,
                     PRIME
kmod/efidrm_event.c  per-open event queues, read, poll/select readiness
kmod/efidrm_bootgpu.c strict HMETA parsing and read-only native PCI/BAR discovery
kmod/efidrm_handoff.h kernel-only serialized ownership/attach callback contract
kmod/este_bootgpu.h  fixed HMETA v1 layout, parser and range validation
test/efidrm-test.c   libdrm startup/ABI smoke test
test/efidrm-bootgpu-test.c standalone HMETA v1 malformed-input/range tests
test/efidrm-handoff-test.c guest ownership, recovery and race checks
test/efidrm-fixture-probe.c native SETCRTC/PAGE_FLIP/event/pixel readiness probe
test/gpufixture/       guest-only native KMS attach/touch/card0 fixture
test/efidrm-fbtest.c pixel proof via /dev/mem (+ copy timing)
test/efidrm-evtest.c 240-flip poll/event ABI regression test
test/efidrm-evqtest.c per-open event queue and cap regression test
test/efidrm-gemtest.c buffer lifetime and per-open handle regression test
test/efidrm-authtest.c master, authentication and plane-cap regression test
test/efidrm-stress.c multi-threaded buffer/flip/master/close stress test
test/efidrm-faulttest.c frees buffers while userspace faults on them
test/modetest/       modetest, vendored from libdrm 2.4.134 (MIT)
test/card0fixture/   name-only kmod for the safe EBUSY/cleanup test
tools/lab-boot.sh    lab boot installer and backup-based rollback
driver/bhyvefb/      native bhyve PCI display driver with controlled vgapci
                     detach/reprobe, BAR mapping and native KMS GPU_ACTIVE
driver/ellesmere/    disabled-by-default physical AMD Polaris 20 display-engine
                     resource-only driver with exact 1002:6fdf identity
tools/ellesmere-attach-test.rc bounded one-shot resource attach/restore test
docs/                PLAN.md (living plan), design.md, gem-design.md,
                     ellesmere.md (physical GPU identity/register contract),
                     flip-events.md, gpu-handoff.md (native hand-off contract
                     and guest ownership-core verification)
```

License: BSD-2-Clause.
