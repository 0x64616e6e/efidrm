# efidrm

A native FreeBSD KMS driver for the EFI framebuffer — one fixed mode,
dumb buffers, legacy KMS — so a Wayland compositor (πWM) can draw on any
UEFI machine with **no GPU vendor driver, no drm-kmod, no LinuxKPI, no
linuxulator, and no drm2** (the in-base DRM core deprecated with
`gone_in(16)`).

Status: **step 4 verified; step 5 in progress** — πWM runs on efidrm with wlroots' legacy KMS
interface, the pixman renderer, and the dumb allocator. A ten-second live
session completed modeset, allocated two pixman buffers, opened
`wayland-0`, and exited 0. Step 3 also passes consecutive event clients,
modetest animation, pixel readback, and clean unload. See
[docs/design.md](docs/design.md), [docs/gem-design.md](docs/gem-design.md),
and [docs/flip-events.md](docs/flip-events.md). Boot integration is step 5.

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
make -C test              # builds test/efidrm-test and test/efidrm-fbtest
make -C test/modetest     # builds test/modetest/modetest (vendored from libdrm)
make -C test/card0fixture # harmless card0-name reservation for guard testing
```

## Run on a GPU-driver-less UEFI target

On the lab host, keep amdgpu disabled for the entire test session.
Object IDs are connector 1, encoder 2 and CRTC 3.

```sh
doas kldload /home/dann/code/efidrm/kmod/efidrm.ko
dmesg | tail                    # EFI framebuffer and /dev/dri/card0 ready
./test/efidrm-test /dev/dri/card0
./test/efidrm-evtest /dev/dri/card0   # run repeatedly: close must drop old events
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
efidrm-fbtest reads pixels back through /dev/mem and measures copy time.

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

## Layout

```
kmod/efidrm_abi.h    the vendored DRM uapi + layout constraints (read first)
kmod/efidrm.c        module glue, cdev, EFI fb probe, WC mapping
kmod/efidrm_ioctl.c  ioctl dispatch (identity surface)
kmod/efidrm_kms.c    mode objects, ADDFB*, SETCRTC, PAGE_FLIP, vblank
kmod/efidrm_gem.c    dumb buffers, handle table, d_mmap
kmod/efidrm_event.c  event queue, read, poll/select readiness
test/efidrm-test.c   libdrm startup/ABI smoke test
test/efidrm-fbtest.c pixel proof via /dev/mem (+ copy timing)
test/efidrm-evtest.c 240-flip poll/event ABI regression test
test/modetest/       modetest, vendored from libdrm 2.4.134 (MIT)
test/card0fixture/   name-only kmod for the safe EBUSY/cleanup test
docs/                PLAN.md (living plan), design.md, gem-design.md,
                     flip-events.md
```

License: BSD-2-Clause.
