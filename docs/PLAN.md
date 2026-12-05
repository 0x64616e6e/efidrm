# Development plan

**The rule:** every step lands as its own commit, with documentation
updated in the same commit — this file (status, findings), `design.md`
(decisions and the userspace contract), `README.md` (build/run) and,
when the event contract changes, `docs/flip-events.md`. A step is not
done when the code works; it is done when the commit says what was
verified and the docs say what was learned.

Commit style: `Step N: <what>` for step work, plain imperative for
fixes and docs.

## Where we are

Step 5 of 5 done on the lab host (2026-11-26). A clean boot loads efidrm,
starts seatd and greetd, displays the πWM greeter with pixman, and reaches
an authenticated πWM desktop on `/dev/dri/card0`. amdgpu and Linuxulator
remain absent. Recovery gettys deliberately remain on ttyv1–ttyv7 during
bring-up; only ttyv0 is reserved for the graphical session.

## Steps

| Step | Goal | Status | Commits |
|---|---|---|---|
| 0 | cdev + VERSION/GET_CAP/GET_UNIQUE + client caps | **done** 2026-11-26 | `eabd032`, `6abe47c` |
| 1 | mode objects + GET* ioctls + DPMS property | **done** 2026-11-26 | `27b0a69` |
| 2 | dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern | **done** 2026-11-26; host test unsafe, see incident | `92e54a9` |
| 3 | PAGE_FLIP + events + poll → animation; ownership/panic/event-lifetime fixes | **done** 2026-11-26 | `27a65dc`, `ccf37a7` |
| 4 | πWM: `WLR_RENDERER=pixman` under seatd → desktop | **done** 2026-11-26 | `5af5404` |
| 5 | boot integration: unload hardening, collision fixture, console hand-off, greetd | **done** 2026-11-26 on lab host | `2d3afd0`, `a9e36a4` + boot commit |
| 6 | native GPU ownership hand-off: metadata, quiescence, fake-driver bhyve suite | **done in bhyve** 2026-12-05 | [gpu-handoff.md](gpu-handoff.md) |
| 7 | native bhyve PCI driver: controlled vgapci reprobe, BAR mapping, KMS/HRC matrix | **done in bhyve** 2026-12-05 | [gpu-handoff.md](gpu-handoff.md) |
| 8 | physical AMD Ellesmere display-engine driver | **started** 2026-12-05; resource-only test staged, not run | [ellesmere.md](ellesmere.md) |

## Step 0 — done

**Scope.** Module glue, `/dev/dri/cardN` (first free), EFI fb probe
from loader metadata, VERSION/GET_UNIQUE/GET_CAP/SET_CLIENT_CAP/
SET_MASTER. Vendored `efidrm_abi.h` with sizes pinned against libdrm
2.4.134.

**Verified.** `kldload` on 15.1-RELEASE-p6; `test/efidrm-test
/dev/dri/card1` → PASS (driver `efidrm 1.0.0`, 9 caps as designed,
UNIVERSAL_PLANES accepted, ATOMIC rejected).

**Found.**
- 15.x requires `D_VERSION_04` for cdevsw; older versions are silently
  replaced with `dead_*` entry points (`kern_conf.c`).
- FreeBSD's `sys_ioctl` copies `_IOW`/`_IOWR` structs to a kernel buffer
  before `d_ioctl` — handlers must not `copyin` the struct (EFAULT);
  only embedded user pointers get `copyout`. (In design.md.)
- card0 was already amdgpu's → allocate the first free cardN.

## Step 1 — done

**Scope.** One connector/encoder/CRTC/primary plane, one fixed mode
from the EFI fb (exact 60 Hz nominal clock, 96-dpi physical size,
fourcc from masks), DPMS property (stored). GETRESOURCES, GETCONNECTOR,
GETENCODER, GETCRTC, GETPLANERESOURCES, GETPLANE, GETPROPERTY,
SETPROPERTY, OBJ_GETPROPERTIES, OBJ_SETPROPERTY. Two-call array
convention; EFAULT on bad user pointers.

**Verified.** `modetest -M efidrm -c -e -p` dumps all objects
(`Unknown-1` connected, 270×203 mm, `1024x768 60.00`, DPMS 4 enums,
plane formats XR24/AR24); `modetest -M efidrm -w 1:DPMS:3` round-trips;
step-0 test still PASS.

**Found.**
- GET_UNIQUE must be **empty**: libdrm's `drmOpenByName` skips devices
  with a non-empty busid ("claimed by an X server"). A made-up busid
  made the device unopenable by name. (In design.md.)
- GET_CAP table reviewed against every `drmGetCap` in wlroots 0.20.2
  startup: full coverage, nothing missing. (In design.md.)
- Kernel `copyout` is `__nodiscard` → all array copies propagate EFAULT.
- modetest build needs `-lpthread` and a vendored `libdrm_macros.h`;
  cairo optional (built without). `MAN=` keeps bsd.prog.mk from requiring
  the unvendored modetest.1 manpage on a rebuild.

## Step 2 — done

**Scope.** Dumb buffers end to end (CREATE_DUMB/MAP_DUMB/DESTROY_DUMB,
per-page-validated `d_mmap`, cookie = handle<<32; design in
[gem-design.md](gem-design.md)), ADDFB/ADDFB2/RMFB/GETFB with format
validation, SETCRTC = shadow→real-fb copy (single memcpy when pitches
match, per-row otherwise), DPMS_OFF blanks / DPMS_ON repaints, GETCRTC
reports the current fb. WC mapping of the real fb at load;
`hw.efidrm_fb_addr`/`_size` sysctls for tests.

**Verified.**
- `test/efidrm-fbtest` (doas, /dev/mem readback): red frame after
  SETCRTC, zeros after DPMS_OFF, red again after DPMS_ON — PASS.
- `modetest -M efidrm -s 1@3:1024x768`: SMPTE bars in the real fb
  (first bar 0x00c0c0c0 confirmed via /dev/mem).
- Copy cost: **1.08 ms average per full-frame SETCRTC at 1024×768×4**
  (3 MB, ~2.9 GB/s) → ~5 ms at 2560×1440. 60 fps needs no damage
  tracking at these sizes; revisit only if 4K becomes a target.
- Step-0/1 smoke test (now with GETRESOURCES/GETCONNECTOR checks)
  still PASS.

**Found.**
- fbtest caught DPMS_OFF not blanking: the step-1 handler stored the
  value but was never wired to scanout. Fixed; the test now guards it.
- modetest calls SETGAMMA unconditionally at startup; with
  `gamma_size=0` we return ENOTTY and it warns and continues —
  harmless, noted so nobody "fixes" it later.
- `d_mmap` is called per page fault by the device pager
  (device_pager.c:439), so per-page bounds validation works; the
  once-per-mmap limitation the classic docs imply does not apply here.

**Incident affecting the verification above.** The address `0xc0000000`
was the RX 580's VRAM BAR, not inert firmware memory once amdgpu was
loaded. The tests wrote live GPU memory: at 11:40:46 and 11:40:57 the
kernel logged `ring gfx timeout`, `GPU reset`, and `VRAM is lost`. The
visible session was mangled and the machine later restarted without a
shutdown record or panic dump; the resets are the last relevant evidence,
not proof of the restart's exact mechanism. The API/pixel assertions did
pass, but this host was an unsafe scanout target while amdgpu was loaded.
Those tests were only safe to repeat after the vendor driver was disabled.

## Step 3 — done on the GPU-driver-less lab host

**Scope.** PAGE_FLIP validates the CRTC/fb/flags, copies to scanout,
updates the current fb and queues a flip-complete event. The per-device
queue supports blocking/nonblocking read and poll/select readiness;
queued events are freed at unload. WAIT_VBLANK replies immediately (or
queues an event with `request.signal` as its cookie). Completion is
synchronous, so no flip remains pending and EBUSY cannot arise. Semantics:
[flip-events.md](flip-events.md).

**Verified before the ownership incident.**
- `modetest -M efidrm -s 1@3:1024x768@XR24 -v`: 241 PAGE_FLIP ioctls in
  about five seconds, reported 813.86/898.70/895.48 Hz. This demonstrates
  animation and immediate completion, **not vblank pacing**.
- Small poll(2) and select(2) clients both received queued events after
  the POLLRDNORM fix; step-0/1 discovery and step-2 fbtest still passed.
- The already measured full-frame copy cost is 1.08 ms at 1024×768;
  there is no separate interrupt-to-event latency because completion is
  synchronous in the ioctl.

**Found and fixed.**
- modetest's flip test needs the `@XR24` suffix; without it fb creation
  fails before any PAGE_FLIP is issued.
- FreeBSD select's read set requires `POLLRDNORM`; returning bare `POLLIN`
  worked for wlroots-style poll but left modetest asleep.
- Re-reading wlroots 0.20.2 found that `crtc_id` must be the CRTC **object
  ID** (3), not index 0. Its `page_flip_handler2` compares the ID with
  `conn->crtc->id`. The code and field-by-field contract are corrected;
  πWM itself has not yet run on efidrm.
- **Guard-test panic, 11:59:** `/var/crash/info.0` records a good page-
  fault dump. The original refusal path unmapped/destroyed state and
  returned EBUSY; FreeBSD then issued MOD_UNLOAD
  (`kern_module.c:120-123`), causing a second teardown. Load now leaves
  cleanup to one partial-state-safe unload handler. Device creation and
  the ownership refusal happen before framebuffer mapping. Normal load
  and unload are now verified live; the EBUSY/card0-collision refusal
  itself still needs a safe fixture and remains test debt.
- `greetd_enable=NO` is confirmed after reboot, no greetd/piwm process is
  running, and dann's login shell is bash. This restores a console test
  environment without killing a graphical session.

- **Stale events across clients:** the device-global queue survived close.
  A new modetest/evtest process could receive the previous process's
  `user_data`, usually faulting in its first callback; raw reads proved
  the pointer belonged to the preceding process. Last close now drains
  the queue while holding `lock`, closing the open/close race. A full
  multi-client future still needs per-open queues.
- Test build fixes: use `bsd.progs.mk` for multiple test programs and
  `MAN=` because these test sources have no manpages.

**Live revalidation, 15.1-RELEASE-p7, amdgpu disabled.**
- Normal `kldload` created `/dev/dri/card0`; step-0/1 discovery and
  modetest object dumps passed. Final `kldunload` was clean.
- `efidrm-evtest` (new, libdrm `page_flip_handler2`) validates cookie,
  CRTC object ID, increasing sequence, monotonic timestamp and poll.
  Three consecutive runs: **240/240 events PASS each** (720 total).
- Three uninstrumented two-second modetest `-v` runs passed at roughly
  **2.0–2.3 kHz**, with no stale-cookie crash. These rates are immediate
  CPU-copy completion, not hardware refresh.
- fbtest: red/blank/red pixel readback PASS; full-frame copy **0.43 ms**
  average over 100 at 1024×768.

**Exit criteria.** Step-0/1/2/3 regressions, poll/select event delivery,
normal load/unload and documentation are done. The card0-EBUSY refusal is
explicitly untested; do not manufacture a collision by loading amdgpu.
Proceed to πWM with `WLR_RENDERER=pixman` on the GPU-driver-less lab host.

## Step 4 — done: πWM on efidrm

**Scope.** Close the actual wlroots 0.20.2 startup contract rather than
only the earlier static GET_CAP review: native PRIME export/import, plane
type discovery, allocator reopen, and framebuffer/cursor cleanup.

**Verified.**
- `efidrm-test`: PRIME=3, empty-lease EOPNOTSUPP, second-open magic auth,
  immutable PRIMARY plane via PLANE and ANY, and cursor-hide all PASS.
- `efidrm-evtest` now performs HANDLE_TO_FD → FD_TO_HANDLE → ADDFB →
  GEM_CLOSE before 240 flips and uses CLOSEFB during cleanup: PASS.
- πWM (`WLR_BACKENDS=drm`, card0, pixman, seatd) reached legacy interface,
  dumb allocator, connector/modeset, two pixman buffers and
  `WAYLAND_DISPLAY=wayland-0`; `--startup 'sleep 10'
  --exit-with-startup` exited **0**. Final log has no cursor/CLOSEFB error.
- fbtest still PASS (0.46 ms average copy), modetest animation still
  passes, seatd stopped and efidrm unloaded cleanly.

**Found and fixed.**
- The earlier "pixman needs no PRIME" conclusion was wrong. wlroots
  requires IMPORT in `check_drm_features()` and its dumb allocator calls
  HANDLE_TO_FD for every buffer. efidrm now has same-device, passable
  FreeBSD file descriptors holding GEM refs; imports take a GEM_CLOSE-
  paired reference. No Linux dma-buf/drm2/LinuxKPI code is involved.
- **PRIME-test panic, 13:28:** `/var/crash/info.1` records a page fault.
  The kgdb backtrace reaches `efidrm_gem_ioctl` → `fget` →
  `cap_rights_contains_transient(little=NULL)`. FD_TO_HANDLE passed NULL
  rights; FreeBSD 15.1 requires an initialized `cap_rights_t`. Fixed with
  `cap_rights_init`; the same test then passed and πWM advanced.
- Plane discovery needs an immutable `type=PRIMARY` property and accepts
  `DRM_MODE_OBJECT_ANY`. Without it, wlroots stopped after "Found 1 DRM
  planes" without a specific error.
- Empty leases must return EOPNOTSUPP (not ENOTTY) to trigger wlroots'
  plain-open allocator path; that path then needs GET_MAGIC/AUTH_MAGIC.
  Single-client no-ops satisfy it.
- πWM's shutdown uses CLOSEFB; libdrm only falls back to RMFB on EINVAL.
  Implement CLOSEFB directly. SETCURSOR(handle=0) is a successful no-op;
  visible hardware cursors remain unsupported. Its libdrm ioctl is _IOWR,
  not _IOW — direction bits are part of the ABI too.
- Failed πWM backend probes also exposed a separate **πWM** cleanup bug:
  `prompt.c:292` dereferences `p=NULL` in `finish()` and segfaults. This
  is not an efidrm fault and is not fixed here; successful startup avoids
  that failure path.

**Remaining before production boot.** The card0-collision refusal still
lacks a safe fixture. VT/getty/greetd hand-off and restoring the desired
boot-time greeter are step 5, not part of this smoke session.

## Step 5 — done on the lab host: safe boot integration

### Unload hardening — done

The softc counts cdev opens and PRIME fds. MOD_UNLOAD returns EBUSY while
either is live; after the last close, unload_pending rejects a racing new
opener before device/GEM/event teardown. `efidrm-evtest` accepts an
optional hold-seconds argument for the PRIME case.

**Verified live:**
- `exec 9<>/dev/dri/card0` followed by `kldunload efidrm`: `Device busy`,
  module remains loaded; close fd 9, unload succeeds.
- `efidrm-evtest /dev/dri/card0 3` holding one cdev plus two PRIME fds:
  unload is refused, the client then completes 240/240 flips, and unload
  after its close succeeds. No panic or stale state.

The first expanded-smoke recovery exposed a close-accounting bug: devfs
only called d_close on the last close, so multiple opens left a permanent
count of one. D_TRACKCLOSE is now set and every close is accounted. One
authorized reboot cleared the old wedged instance; the full matrix then
passed, including final unload after the two-open allocator smoke test.

### Safe card0-collision fixture — done

`test/card0fixture` is a small kmod that reserves only `/dev/dri/card0`.
It has no framebuffer mapping, scanout, ioctl or mmap path, so the guard
can be exercised without loading amdgpu or risking GPU VRAM.

**Verified live:** fixture load → efidrm load fails EBUSY and is absent,
card1 is not created, the automatic failed-MOD_LOAD cleanup is safe →
fixture unload → normal efidrm load, full smoke PASS, final unload PASS.
This closes the previous failed-load recovery test debt.

**Expected unsupported probes:** nr `0xb1` is SETGAMMA and nr `0xa5` is
SETPLANE. They are deliberately unimplemented and logged once per module
load; modetest tolerates the gamma failure, and these messages are not the
πWM startup failures. Do not treat them as scanout errors.

### Loader/getty/greetd hand-off — done

`tools/lab-boot.sh install|rollback` now captures the lab configuration and
its recovery path. The loader starts efidrm, rc starts seatd and greetd,
greetd runs πWM as `_greetd` with `vt = "none"`, and successful PAM
authentication starts `piwm-session` as the user. ttyv0 has no getty;
ttyv1–ttyv7 intentionally retain gettys for recovery.

**Boot panic found and fixed.** The first loader-driven boot panicked before
a new crash dump could be saved. Source and SYSINIT inspection found that
efidrm called `make_dev_p()` at `SI_SUB_KLD`, while devfs becomes ready only
at the later `SI_SUB_DEVFS`; late kldload had hidden this invalid ordering.
Registration moved to `SI_SUB_DRIVERS`. A staged reboot with greetd disabled
then loaded efidrm successfully, created card0, passed the full smoke test,
and retained working local gettys. The initial installer had mistakenly
turned all ttyv entries off; it now disables only ttyv0 and explicitly
restores ttyv1–ttyv7. `boot_mute=NO` keeps diagnostics visible during
bring-up.

**Greeter permission failure found and fixed.** The first runtime hand-off
repeatedly exited because wlroots' allocator reopened card0 as `_greetd`
and received EACCES. seatd's initial fd hand-off does not bypass permissions
on that second open. The cdev is now `root:video 0660`, matching FreeBSD's
native video-group convention; `_greetd` and `dann` are video members.

**Verified clean boot and login, 15.1-RELEASE-p7:**
- kldstat contains efidrm and no amdgpu, Linux, Linux64, or LinuxKPI module;
  `/dev/dri/card0` is present as `root:video 0660`.
- seatd and greetd start from rc; πWM reaches connector discovery, legacy
  modeset, pixman rendering and `WAYLAND_DISPLAY=wayland-0`.
- The user authenticated at the greeter; the resulting processes include
  `dbus-run-session -- /usr/local/bin/piwm-session`, `piwm`, and `piwm-mcp`
  as `dann`. This verifies a full desktop, not only a ten-second smoke run.
- The installed `piwm-session` selects pixman/card0 only when efidrm's
  framebuffer sysctl exists. Explicit environment choices remain stronger.

**Bring-up limitations.** The kernel still uses vt/efifb for early text and
panic reporting; no graphical boot splash exists yet. Recovery gettys remain
enabled. The session log also notes that `piwm-session.target` is not started
because no systemd service manager exists; that is separate from display and
login hand-off.

## Post-step-5 hardening and UEFI VM validation

### PRIME descriptor/core-dump safety — done

A menu reboot on 2026-11-26 reached `shutdown(8)` twice but panicked while
πWM was dumping core. `/var/crash/vmcore.2` is a good page-fault dump:
`kern_proc_filedesc_out` called a null `fo_fill_kinfo` on an efidrm PRIME fd.
Every custom FreeBSD fileops table used for process descriptor export needs
this callback. PRIME now reports `KF_TYPE_DEV` and its GEM handle. Inspection
also found and fixed a close-path use-after-free: the code freed the per-fd
structure before reading its softc pointer.

**Verified:** `procstat -f` on live πWM lists both PRIME descriptors; a
controlled `SIGABRT` with two PRIME fds open produced a user core and no
kernel panic. The next actual shutdown completed without a new kernel dump.
πWM's independent wlroots session-loss assertion remained visible and was
fixed in πWM, not hidden here.

### Automatic GOP mode and visible-buffer bounds — done

The loader, not efidrm, chooses the firmware mode. Stock
`efi_max_resolution="1x1"` made the automatic path choose the smallest mode;
the lab override is now `5k`, selecting the largest available GOP mode up to
5120×2880. A clean host boot selected **1920×1080** without manual input.
Refresh remains whatever firmware selected; efidrm does not reprogram it.

The bhyve UEFI framebuffer reserves 32 MiB although 1920×1080×32 uses
8,294,400 bytes. `efidrm-fbtest` originally checked the reserved allocation's
middle and end rather than the visible mode's, producing false failures. It
now validates and checks exactly `height × pitch`; red/blank/red readback
passes on both reserved-allocation shapes.

### FreeBSD 15.1 UEFI bhyve guest — done

With VT-x enabled, an isolated ZFS guest booted the same efidrm module and
staged πWM at 1920×1080, with no drm-kmod or Linux compatibility packages.
Verified over SSH and VNC:

- native efidrm smoke PASS; pixel red/blank/red PASS, full-frame copy about
  **0.74 ms** at 1920×1080;
- πWM used legacy KMS, the dumb allocator and two pixman buffers, exposed
  `wayland-0`, reported 1920×1080, and completed the ten-second smoke test;
  VNC showed the rendered desktop with fonts;
- an actual guest shutdown with the automatic DRM+libinput backend initially
  reproduced πWM's `new_input` listener assertion. After πWM's session-loss
  fix, the same shutdown completed with no `piwm.core`. Broken-pipe messages
  after seatd exits are expected and are not an efidrm failure.
- The fixed πWM was installed on the host and its real shutdown also produced
  no new `piwm.core` or kernel dump.

### VM-object buffers and per-open handles — done (2026-11-27)

A code review found three faults in the step-2 buffer design, all reachable
by any video-group member:

- **mmap use-after-free.** `d_mmap` handed out physical addresses of
  `contigmalloc` memory and nothing tied a mapping to the buffer. mmap,
  then DESTROY_DUMB (or close, or kldunload), left the process with
  read/write access to freed kernel pages.
- **Handle over-drop.** DESTROY_DUMB/GEM_CLOSE decremented the buffer's
  one shared refcount, and the handle stayed valid while any reference
  remained. A second DESTROY_DUMB took the framebuffer's reference and
  the next flip copied freed memory. Lookup and unref were also two
  separate critical sections.
- **No reclaim on close.** Buffers and framebuffers sat in device-global
  tables until unload; a crashed compositor leaked every buffer.

Buffers are now swap-backed VM objects mapped and wired into the kernel
map, handed to userspace by `d_mmap_single`. Handles live in per-open
state (devfs cdevpriv) with their own reference counts, framebuffers have
an owning open, and the cdevpriv destructor reclaims both. `d_close` and
`D_TRACKCLOSE` are gone; the destructor carries the open count. New
buffers are zero-filled (`contigmalloc` without `M_ZERO` had exposed stale
kernel memory). Design: [gem-design.md](gem-design.md).

**Found.**
- `vm/vm_pager.h` needs `vm/vm_page.h` first on 15.1.
- `devfs_get_cdevpriv` works inside `d_mmap_single`, which is what lets
  the mmap cookie stay `handle << 32` with per-open handles.

- A debug kernel only boots with a ZFS module built to match: the
  release `zfs.ko` panics an INVARIANTS kernel in `zthr_procedure`
  ("owns no locks"). Build it with `make MODULES_OVERRIDE=zfs modules`
  in the kernel build directory.
- `mtx_assert` needs `sys/lock.h` once INVARIANTS is on; the release
  build hides the missing include.
- **Buffer memory needed a cap.** The first stress run hung a 4 GiB guest
  without a panic: a long-lived open that never destroys its buffers
  wired 2.3 GiB in three seconds. Nothing leaked (it all returned on
  exit), but nothing bounded it either. Total wired buffer memory is now
  limited to `hw.efidrm_buf_max` (default a quarter of RAM, tunable);
  CREATE_DUMB fails with ENOMEM beyond it and `hw.efidrm_buf_bytes`
  reports the current use.

**Verified, FreeBSD 15.1-RELEASE UEFI guest (QEMU/KVM, 1280×800), no GPU
driver.** πWM follows below; the lab host has not been re-run.
- `efidrm-gemtest` (new): 40 checks PASS — zero fill, mmap bounds,
  mapping intact after DESTROY_DUMB and after the last close, second
  DESTROY_DUMB is ENOENT, SETCRTC from a framebuffer whose handle is
  gone, foreign handles/RMFB refused from another open, same-open and
  cross-open PRIME import, close removes the open's framebuffers.
- `efidrm-gemtest /dev/dri/card0 N` with `kldunload efidrm` during the
  hold: unload succeeds and all three mappings stay readable and
  writable.
- `efidrm-stress` (new) for 30 s: about 12,300 iterations, the cap was
  reached (peak 1,056,768,000 of 1,059,478,528 bytes), and afterwards
  `hw.efidrm_buf_bytes` was 0 and the wired-page and `devbuf` counts
  were back at their starting values. A second run killed with SIGKILL
  after five seconds also returned everything.
- All of the above on a GENERIC + INVARIANTS + WITNESS + DIAGNOSTIC
  kernel with the module built against it: no lock-order reversal,
  sleep-with-mutex or assertion report, and the unload KASSERTs
  (no framebuffers, zero buffer bytes) held.
- Regressions on the stock kernel: `efidrm-test` PASS; `efidrm-evtest`
  240/240 four times, once holding PRIME fds while `kldunload` was
  refused with EBUSY; `efidrm-fbtest` red/blank/red PASS; modetest `-v`
  animation at about 6 kHz; card0-collision fixture still refuses the
  load and recovers.

**πWM on the new buffers, same guest (2026-11-27).** πWM `ed50877`
(0.1.15 plus the efidrm session changes) built with `-Dwerror=true`
against the packaged wlroots 0.20.2 and run on `/dev/dri/card0` with
pixman, the DRM backend and a foot client:
- legacy interface, lease fallback to plain reopen, dumb allocator, two
  1280×800 buffers (`hw.efidrm_buf_bytes` 8,192,000 while running), exit
  status 0, and 0 bytes afterwards. This is the path where the allocator's
  second open exports a buffer and the backend's open imports it, which
  now yields a handle private to the importing open.
- A `/dev/mem` dump of the firmware framebuffer taken during the session
  shows the desktop, the foot window and its text: real pixels, not only
  a clean log.
- Both `LIBSEAT_BACKEND=noop` (the efidrm session default) and `seatd`.
- `kill -9` of πWM mid-session: buffer bytes back to 0 and `kldunload`
  succeeds, with no reboot or manual cleanup.
- The noop run and the kill repeated on the INVARIANTS + WITNESS kernel:
  nothing in dmesg.


### Per-open, capped event queues — done (2026-11-27)

The event queue was the last per-client state on the device, and it had no
bound: a client that armed flip events and never read them grew kernel
memory without limit. Each open now has its own queue. PAGE_FLIP and
WAIT_VBLANK queue on the calling open, `read`/`poll` see only that open's
events, and the cdevpriv destructor frees what is unread. A queue holds at
most 128 events; the slot (and the event's memory) is reserved before the
flip, so the 129th fails with ENOMEM and the screen is not touched.
Contract: [flip-events.md](flip-events.md).

**Found and fixed.** The blocking `read` path re-locked `lock` after
`msleep` had already returned with it held — a recursion on a
non-recursive mutex. No client had hit it because wlroots, modetest and
the tests all poll before reading. `efidrm-evqtest` now does a blocking
read.

**Verified, same FreeBSD 15.1 UEFI guest, stock kernel and INVARIANTS +
WITNESS kernel.**
- `efidrm-evqtest` (new): 23 checks PASS — events reach only the arming
  open, blocking read wakes on a flip from another thread, 128 accepted
  and the 129th ENOMEM with the current framebuffer unchanged,
  WAIT_VBLANK events share the cap, flips without an event and other
  opens are unaffected, one read returns all 128 in order, close discards
  unread events and a new open starts empty.
- `efidrm-stress` now arms events on shared and private opens and reads
  the shared queue only occasionally: 20 s and a `kill -9` run, `devbuf`
  allocation count identical before and after (5654), buffer bytes 0.
- `efidrm-evtest` 240/240 (three runs on the stock kernel), `efidrm-test`,
  `efidrm-gemtest`, `efidrm-fbtest`, modetest `-v` animation: PASS.
- πWM `ed50877` with a foot client, `noop` and `seatd` seats: exit 0,
  buffers returned, clean unload.
- Nothing in dmesg on the debug kernel.

### Master, authentication and per-open UNIVERSAL_PLANES — done (2026-11-27)

SET_MASTER, DROP_MASTER, GET_MAGIC and AUTH_MAGIC were no-ops and the
UNIVERSAL_PLANES flag lived in the softc, so any second opener in the
video group could SETCRTC or PAGE_FLIP over the compositor. They now
follow DRM's rules (design.md, "One master, DRM-style"): the first open
is master, the display-changing ioctls are the master's alone, PRIME
needs an open the master has authenticated, and the plane cap is per
open. Nothing device-global and per-client is left in the softc.

**Found.**
- libdrm's `drmIsMaster` is AUTH_MAGIC with magic 0 and reads any error
  but EACCES as "master". wlroots' allocator calls it before
  authenticating its reopened fd, so a master must answer EINVAL there
  and a non-master EACCES.
- `efidrm-gemtest`'s cross-open PRIME import failed unprivileged with
  EACCES until its second open was authenticated first, as the allocator
  does. As root it had passed, because privileged openers are
  authenticated from the start. Auth changes must be tested as a normal
  video-group user, not only as root.
- `efidrm-evqtest` had a second, non-master open issue page flips; it
  now uses WAIT_VBLANK events there and checks that a refused flip queues
  nothing.

**Verified, same FreeBSD 15.1 UEFI guest, stock kernel and INVARIANTS +
WITNESS kernel; as root and as an unprivileged video-group user.**
- `efidrm-authtest` (new): 41 checks as root, 40 unprivileged, PASS —
  first open is master, a later one gets EACCES for SETCRTC, PAGE_FLIP,
  DPMS (both property ioctls) and SETCURSOR while the screen keeps the
  master's framebuffer; PRIME is EACCES before authentication; magics are
  nonzero, stable and distinct; AUTH_MAGIC is EACCES from a non-master,
  EINVAL for an unknown or already used magic; drop and retake of master;
  EBUSY (root) or EACCES (user) for an open that never held it; a new
  open inherits master once the master has closed; the plane cap is per
  open, clearable, and rejects value 2.
- `efidrm-evqtest` 25 checks, `efidrm-gemtest` 39 checks (41 with the
  hold; the earlier "40" above was the hold run), `efidrm-test`,
  `efidrm-evtest` 240/240, `efidrm-fbtest`, modetest `-v` and `-p`: PASS.
- `efidrm-stress`, now also racing SET_MASTER, DROP_MASTER and magic
  authentication: root and unprivileged runs and a `kill -9` run; buffer
  bytes 0 and the `devbuf` count unchanged afterwards.
- πWM `ed50877` with a foot client: as root with the noop seat; as the
  unprivileged user through seatd (seatd's root open is the master, the
  allocator's own open is authenticated by magic) and with the noop seat
  (the user's own open is the master). Exit 0 each time, two buffers
  while running, none after.
- Nothing in dmesg on the debug kernel.

**Not verified.** The lab host. (The greetd hand-over follows.)

### greetd hand-over in the guest, and a panic in the buffer free path — done (2026-11-27)

**greetd on FreeBSD.** There is no package, and upstream greetd
(`9cba565`) does not build or run on FreeBSD as it stands. The guest
needed: `prctl(PR_SET_PDEATHSIG)` replaced by
`procctl(PROC_PDEATHSIG_CTL)`; the `/proc/self/exe` re-exec replaced by
`std::env::current_exe()`; a `/run` directory (symlink to `/var/run`);
the PAM service in `/etc/pam.d/greetd`; an rc.d script; and a devfs rule
giving the video group `/dev/input/*`, because the no-op seat opens input
devices as the session user. The lab host must already carry equivalents;
none of this is in this repository.

**Hand-over verified.** `tools/lab-boot.sh install`, reboot, the πWM
greeter (`_greetd`) on efidrm at 2048×2048, password typed through a
uinput keyboard so the real libinput path is used, then πWM as the user:
- greeter through seatd (what `lab-boot.sh` configures) and greeter with
  `LIBSEAT_BACKEND=noop` and no seatd (what the lab host runs): the
  session's open becomes master and modesets every time. 13 hand-overs
  with the first buffer design, then 5 + 5 again after the fix below,
  including the first login after boot and repeated log-out/log-in.
  greetd starts the session only after the greeter has exited, so its
  open (or seatd's on its behalf) is gone before the session's exists.
- A second πWM started under the running session is refused (it fails
  creating its allocator), the framebuffer contents are bit-identical
  before and after, and the session keeps running.
- A reboot with the session running left no core file and no dump.
- `lab-boot.sh` still enables seatd and leaves `LIBSEAT_BACKEND` out of
  the greeter command; the lab host has since moved to the no-op seat.
  Both work, but the script and the host no longer match.

**Panic found and fixed: "sleeping thread holds vm map (system)".**
`/var/crash` in the guest held a dump from the first stress runs on the
debug kernel, which had looked like plain memory exhaustion at the time.
kgdb: one thread in `efidrm_gem_free` → `vm_map_remove(kernel_map)` →
`vm_map_entry_unwire` → `vm_object_unwire` → `vm_page_busy_sleep`,
asleep holding the kernel map's mutex; a second thread blocked on that
mutex and `propagate_priority` panicked. The buffer's kernel mapping was
a `kernel_map` entry over an object userspace also maps, so a user fault
could hold a page busy at the wrong moment.
- `efidrm-faulttest` (new) reproduces it: threads `madvise` and re-touch
  a mapped buffer while its handle is destroyed and other threads
  allocate. The previous module (`0045918`, as pushed) panicked within
  the first run on the debug kernel **and on the stock GENERIC kernel**;
  nothing in it needs privilege beyond opening the device.
- Fix: the driver wires the pages itself and maps them with `kva_alloc` +
  `pmap_qenter`; release is `pmap_qremove`, `kva_free`, `vm_page_unwire`
  and `vm_object_deallocate`, none of which sleeps under a lock.
  Rationale in [gem-design.md](gem-design.md).
- Fixed module: `efidrm-faulttest` 60 s as root (16,880 buffers on the
  stock kernel, 16,159 on the debug kernel) and as the unprivileged user;
  every other test PASS as root and unprivileged; `efidrm-stress`
  normally, with `hw.efidrm_buf_max` raised to 3.7 GB for memory
  pressure, and killed mid-run; unload under live mappings; buffer bytes
  0 and `devbuf` count unchanged afterwards; nothing in dmesg on the
  debug kernel.

**Lesson.** A hang with no console output was written off as "the test
ran the machine out of memory" without checking `/var/crash`. Look there
after every unexplained hang, and keep `dumpdev` set in test guests.

### Local rebuild of `1068eb3`; bhyve blocked by firmware VT-x (2026-11-27)

The updated module, all eight test clients, modetest and the card0 fixture
build successfully on the PIWM host against `/usr/src/sys`. The resulting
`kmod/efidrm.ko` has SHA-256
`e2633d367c18f3258a6f5f01b5e6dd3e800d1ff86eaff2bc23834eec96184667`.
The prepared `/tmp/efidrm-bhyve/disk.raw` guest is present, but bhyve exits
with `vm_openf: No such file or directory` because `/dev/vmm` is absent.
Loading `vmm.ko` logs `vmx_modinit: VMX operation disabled by BIOS` and leaves
`hw.vmm.vmx.initialized=0`; the CPU's boot-time `Features2` does include VMX.
This requires enabling Intel VT-x in firmware, not another bhyve retry.

No guest test ran in this attempt. The host's loaded efidrm module, graphical
session and boot configuration were not changed. No host replacement had been
scheduled at this point.

### Temporary-BE host validation — staged (2026-11-27)

With local bhyve blocked by firmware, the validation order changed to an
isolated host boot environment. `efidrm-1068eb3` was created from the working
`default` BE and only its `/boot/modules/efidrm.ko` was replaced with the local
build (`e2633d367c18f3258a6f5f01b5e6dd3e800d1ff86eaff2bc23834eec96184667`).
Both BEs have the same PIWM kernel
(`014b91ffd5a1d2022ed74956b5c26fb85565cc4d107f38f47a32246141f7e9e6`).
The active BE's module remains
`348131466ff2c4610cc1cae9cee0ae3e6f64db07b8d6839d7ddcdd9e0621b545`.

`bectl activate -t efidrm-1068eb3` armed exactly one test boot. `bectl list`
shows `default` as `NR` and the test BE as `T`; `pre-piwm` remains available.
No reboot or runtime test has happened yet. Before reboot,
`doas bectl activate -T` cancels the temporary selection. A failed test boot
can be followed by a normal boot of `default`; successful validation and an
explicit persistent activation are required before promotion.

### Temporary-BE host validation — passed and promoted (2026-11-28)

The temporary boot loaded the new module at 1920x1080. A detached root harness
stopped the graphical session and ran the regression suite, then restarted
greetd. The following passed on the physical host:

- root and unprivileged `efidrm-test`, `efidrm-evtest` (240 events each),
  `efidrm-evqtest`, `efidrm-gemtest` and `efidrm-authtest`;
- root and unprivileged 30-second stress runs (14,298 and 14,286 iterations)
  and fault-load runs (971 and 65 buffers freed under fault load);
- pixel red/blank/red readback (1.15 ms average full-frame copy), modetest
  object discovery and 1920x1080 `@XR24` animation;
- unload with three live GEM mappings, safe card0-collision refusal and
  recovery, and a final smoke test.

`hw.efidrm_buf_bytes` returned to 0 with no client running. `/var/crash`
contained no new dump. The graphical-session restart was initially described
as a host reboot, but `kern.boottime` remained 2026-11-27 23:30:31 throughout;
the kernel did not reboot. greetd started after the suite at 23:37:12 and a
subsequent real user login reached πWM, completing the hand-off check.

`bectl activate efidrm-1068eb3` then promoted the validated BE. It now shows
`NR`; the previous `default` BE and `pre-piwm` remain unmodified recovery
choices. No module was copied into the previous BE.

A subsequent normal reboot at 00:36:24 verified persistent activation: the
same BE remains `NR`, the PIWM kernel and new module checksum match the test
boot, and an authenticated πWM session owns exactly two 1920x1080 buffers
(16,588,800 bytes). kldstat contains no amdgpu or Linux compatibility module,
and `/var/crash` still contains no new dump.

## Step 6 — guest native KMS, GPU_ACTIVE and lifecycle scenarios implemented

[gpu-handoff.md](gpu-handoff.md) is the formal contract for a future
efidrm → native FreeBSD GPU ownership transition. The metadata producer,
strict consumer, read-only BAR discovery, guest ownership core, native fixture
KMS publication, and early-`rc` `KEEP_EFI`/`RECOVERY`/`GPU_ACTIVE` paths below
are implemented. A real hardware driver and physical transition are not. The
target remains a single pre-greeter ownership transfer, not a live πWM session
migration.

The specification includes:

- a serialized `D_FIRMWARE → D_EFI_ACTIVE → D_QUIESCING →
  D_EFI_QUIESCED → D_GPU_ATTACHING → D_GPU_ACTIVE` state machine, with
  pre-touch restoration and a separate post-touch `D_RECOVERY` state;
- a strict quiescence contract that distinguishes dangerous firmware/BAR
  mappings from surviving GEM mappings, which are detached system RAM and may
  outlive the driver after their isolation is proven;
- an optional, versioned 32-byte `este_bootgpu_v1` loader metadata item for PCI
  identity, inherited refresh, and the firmware-local GOP mode;
- an exact-GOP-handle `EFI_PCI_IO_PROTOCOL.GetLocation` producer rule and
  independent loader/kernel framebuffer containment checks against the selected
  function's memory BARs;
- `GPU_ACTIVE`, `KEEP_EFI`, and `RECOVERY` early-rc results, with greetd allowed
  only after a verified native device or restored efidrm;
- an explicit distinction between GOP's inherited-framebuffer limits and native
  hardware mode discovery: the physical Lenovo's 1280x1024 GOP ceiling does not
  prevent a future native driver from selecting 4K;
- eighteen fake-driver bhyve scenarios covering the happy path, open fds,
  detached mappings, console ownership, missing/mismatched/malformed metadata,
  exact-handle PCI absence, invalid BAR ranges, pre- and post-touch failure,
  races, refresh metadata, GOP-independent modes, teardown, and login.

**Metadata vertical slice — verified in bhyve 2026-12-05.**
`kmod/este_bootgpu.h` pins every v1 offset and the 32-byte size, rejects malformed
input atomically, and shares overflow-safe BAR containment with the loader.
`test/efidrm-bootgpu-test` passes 31 checks: valid/trailing data, short input,
bad magic/version/size/flags/reserved bytes, invalid PCI/refresh/GOP fields,
exact containment, start/end straddling, zero ranges and overflows.

The bsdloader producer uses only the cached `gop_handle` that supplied `efi_fb`,
opens PCI I/O on that same handle, and calls `GetLocation()`. Normal bhyve
metadata identifies `0000:00:1d.0`, has flags 5 (PCI ID + GOP mode), and passes
native BAR containment (`status=valid`, `bar_valid=1`). GH-16's forced missing
protocol produces flags 4, no PCI identity, `status=no-pci-id`, and no BAR
authorization. GH-17's forced consumer failure produces
`status=forced-outside-bar` and `bar_valid=0`. No amdgpu or gpufixture module is
present in any case, and every case passes the complete graphical menu,
mode-switch/recovery, early-`rc`, metadata and πWM hand-off suite.

Tested loader SHA-256:
`69ba89abc43628ff367c9b948d700b803f30acdd4ac8c37fa5d50a364a897799`.
Tested module SHA-256:
`2f03c19c20f5b229c38d6a9a5e701a51487dd4ff7f51ea21869a5d433827aeb3`.
The producer/consumer headers are byte-identical. Unit tests pass locally and
in each guest.

Native PCI lookup during efidrm's early module initialization returned
`no-device` even though the function appeared later as `vgapci0`. The
`hw.efidrm_bootgpu_status` read therefore revalidates against post-enumeration
FreeBSD PCI state and clears stale results first. A real hand-off must similarly
perform HOWN-6 validation at its early-`rc` point, not assume module-load PCI
topology is complete.

**Ownership core — verified in bhyve 2026-12-05.**
`kmod/efidrm_handoff.h` exposes a kernel-only attach callback. efidrm serializes
requests with an `sx` lock because native attach and restoration may sleep. The
request path rejects new opens and mappings, requires zero opens/PRIME/master/
framebuffers/current scanout/driver GEM bytes, withdraws card0, unmaps `fb_va`,
revalidates HMETA/BAR containment, and transitions through quiescing, quiesced,
attaching, gpu-active or recovery. A pre-touch error remaps the framebuffer and
recreates card0; a post-touch error cannot re-enable efidrm. Terminal states and
unload races return busy/already errors rather than restoring implicitly.

Three separate full-boot guests passed, each after the complete existing loader,
menu, resolution/recovery, early-`rc`, metadata and πWM suite:

- **GH-03:** 9 checks. An open fd makes the request `EBUSY`, leaves working KMS,
  and closing permits success; card0 stays withdrawn and fixture touch is one.
- **GH-04:** 17 checks. A mapping survives handle destruction and close,
  `hw.efidrm_buf_bytes` is zero, hand-off succeeds, detached RAM stays readable/
  writable, and `/dev/mem` before/after comparison proves its writes do not alter
  native scanout.
- **GH-08/pre-touch:** 7 checks prove failure, no touch, restored state/card0 and
  GETRESOURCES. The complete `efidrm-test` then passes, and a later 3-check retry
  reaches gpu-active with two total attach attempts.

`test/gpufixture` never writes GPU registers. Its native frame is a distinct
orange/blue checkerboard. `handoff-open.png`, `handoff-mapping.png` and
`handoff-pretouch.png` were reviewed and contain no stale desktop pixels. Guest
greeter teardown uses a bounded service stop plus explicit process cleanup after
an unbounded `pwait` stalled the first GH-04 attempt before its mapping test.

Tested efidrm SHA-256:
`937409e9fc36a55d07efc601960a38612a12c8e54bd3e083374f4685b7c0a7b8`.
Tested fixture SHA-256:
`b48ef2dfe5aa4d0bbd8fa9e45ee39937a71a31adad6f34898cdbe24ce939c454`.

**GH-09/GH-10/GH-11 and early-rc HRC — verified 2026-12-05.**
GH-09 passes 6 checks: post-touch failure enters recovery, touch is recorded,
card0 is not republished, a second attach returns `ENODEV`, fixture/efidrm unload
is refused, and shutdown is clean. GH-10 starts eight simultaneous requests;
6 checks prove one success, seven `EBUSY`/`EALREADY` losers, one attach, and eight
accounted requests. GH-11 uses a zero-by-default root-only 50-tick test delay;
14 checks prove a racing open receives `EBUSY`, pre-touch restoration leaves
working GETRESOURCES, and close/retry later succeeds.

The native `gpu_handoff` rc service runs after `LOGIN` and before
`bootscreen_display`/greetd. `gpu-handoffctl` issues the request. The service
writes versioned, contiguous HRC1 events and a separate result file, and
`check-gpu-handoff.py` independently validates ordering:

- no driver: `handoff_begin,gpu_failed,efi_restored,greetd_start`, `KEEP_EFI`,
  no fixture loaded and normal πWM;
- pre-touch: `handoff_begin,efi_quiesced,gpu_failed,efi_restored,greetd_start`,
  `KEEP_EFI`, zero touch and normal πWM;
- post-touch: `handoff_begin,efi_quiesced,gpu_touch,gpu_failed`, `RECOVERY`,
  no card0/greetd/πWM and no efidrm restoration.

Every case also passes the complete loader/menu, resolution/recovery, early-`rc`,
metadata and hand-off assertions applicable to its result. The post-touch native
checkerboard was visually reviewed. Recovery disables greetd until administrator
intervention; guest cleanup restores `greetd_enable=YES` and removes the test
service/configuration.

Final tested efidrm SHA-256:
`394ba028ca5ebffdd8c7189fcb0f2f7ea9fa3af519595172d6ad368cf07835e3`.
Fixture SHA-256 remains
`b48ef2dfe5aa4d0bbd8fa9e45ee39937a71a31adad6f34898cdbe24ce939c454`.
Static `gpu-handoffctl` SHA-256:
`6b0602350fcfb3d5c3ea544a610d78262a07c1e942216636f8db99bd4ea80560`.

**Native fixture KMS and GPU_ACTIVE — verified 2026-12-05.**
`test/gpufixture` now links a separate symbol-prefixed instance of the native
KMS/auth/GEM/event implementation. It reports DRM driver `gpufixture`, has an
independent softc and cdev, and publishes `/dev/dri/card0` only after successful
touch. Pre-touch publishes nothing; post-touch still has no card0. Successful
fixture unload requires zero opens/PRIME/GEM bytes before cdev/framebuffer
teardown.

`test/efidrm-fixture-probe` opens native card0, checks its driver identity,
creates two PRIME-backed dumb buffers, scans out red with SETCRTC, flips to blue
with PAGE_FLIP, consumes the flip event, and verifies three real `/dev/mem`
pixels at each color. The HRC service runs this probe before `gpu_ready`.

The full `BOOTSCREEN_HRC_CASE=success` run passes GH-02:
`handoff_begin,efi_quiesced,gpu_touch,gpu_ready,greetd_start`, result
`GPU_ACTIVE`, one attach, one native card0, bootscreen absent, and an actual
clean πWM greeter. The complete existing loader/menu, resolution/recovery,
early-`rc`, metadata and hand-off suite remains enabled. The greeter capture was
visually reviewed.

Regression runs after native publication also pass: GH-03 now has 11 checks
including native card0 name/resources, GH-04 retains all 17 detached-RAM/pixel
isolation checks, and GH-09 retains all 6 terminal recovery/no-card0 checks.
Final efidrm SHA-256:
`940dc6ec30daa2d2852356912a00f12dc4c4dbb3d9cc1c6e83f5d79bb81ff0f0`.
Native fixture SHA-256:
`680f88774d89275dd84fc1e0fa693b95797428d28485e1dc6c008c6902eaabf1`.
Probe SHA-256:
`8e5b6cd9ff574f38a205dd8a00178b7f42ad401a1eb988cf6503c795047232db`.

**Remaining fixture scenarios — completed 2026-12-05.**
GH-05 starts the actual bootscreen daemon: 11 checks prove active-writer `EBUSY`,
no touch, working KMS/writer survival, bounded fd teardown, and successful retry.
The first attempt raced asynchronous QUIT teardown; waiting for the process/fds to
disappear fixed the test without changing ownership code.

GH-12's loader-only `refresh120` injection reports flags 7 and 120000 milli-Hz,
valid BAR containment, unchanged `bootscreen.gop=1920x1080x32`, and normal πWM.
No physical 120-Hz timing is claimed. Tested loader SHA-256:
`1471fea807f53ff727af95dfe44428d38e4f23353fa42e6e47e01758b497f7fc`.

GH-18 configures native 1600x900 while GOP remains 1920x1080 and contains no such
mode. The fixture keeps firmware stride 1920; the probe requires exact dimensions
and samples real destination offsets using that stride. GPU_ACTIVE, πWM and the
subsequent fresh efidrm boot pass. The 1600x900 greeter capture was reviewed. An
early probe attempt sampled with native pitch and rejected a false bottom-right
pixel; making firmware stride explicit fixed the test while retaining strict
pixel checks.

GH-14 now performs an additional ordinary boot after success, native-mode success,
and recovery; every path reaches efidrm-active πWM with no fixture loaded. GH-15
stops the greeter and starts two sequential πWM sessions as guest user `gpu` in
the video group. Process ownership, native card0 permissions and both clean
session captures pass before shutdown/reboot. This validates unprivileged native
session restart, not a separate PAM password audit.

Final fixture SHA-256:
`682d0a43f7c4e6de063c64d5f53422281413cc8f3f59412b769f5c2f1ffb39fc`.
Final stride-aware probe SHA-256:
`806e78f859194e9369e666cdc90eca9c554cfac5a682bdbc4d0e71673bfc632c`.

## Step 7 — native bhyve PCI display hand-off verified in bhyve

`driver/bhyvefb` is the first non-fixture native newbus PCI display driver. It
matches vendor `0xfb5d`, device `0x40fb`, and remains disabled by default through
`hw.bhyvefb.enable=0`. Enabled only in the guest HRC boot, its hand-off callback:

1. Strictly parses HMETA and finds the exact segment/bus/device/function.
2. Searches every PCI memory BAR for complete EFI framebuffer containment and
   records the matching index; an initial BAR-0-only assumption correctly failed
   before touch and was replaced by this indexed association.
3. Holds the bus topology lock, detaches vgapci after efidrm quiescence, and
   reprobes with `BUS_PROBE_DEFAULT` native priority.
4. Restores generic vgapci on detach/reprobe/BAR failures before touch. The
   `pci-reprobe` scenario forces native attach failure and proves one real
   newbus attempt, zero touch, restored vgapci/efidrm, `KEEP_EFI`, and πWM.
5. After successful newbus attach/resource recheck, records the point of no
   return, maps the matching BAR write-combined, initializes its separately
   prefixed native KMS/auth/GEM/event instance, and publishes `bhyvefb` card0.

The native probe accepts `GPU_PROBE_DRIVER=bhyvefb` and passes PRIME dumb-buffer
SETCRTC-red/PAGE_FLIP-blue, flip-event and real-pixel checks. PCI HRC cases pass:

- `pci-reprobe`: actual post-detach/pre-touch rollback, restored vgapci/πWM;
- `pci-after`: bhyvefb attached after touch, terminal `RECOVERY`, no card0 or
  greetd/πWM, then a fresh ordinary boot;
- `pci-success`: ordered GPU_ACTIVE, `bhyvefb0@pci0:0:29:0`, native πWM, two
  unprivileged native sessions, and fresh vgapci/efidrm reboot;
- `pci-modes`: native 1600x900 with firmware stride 1920, exact probe dimensions/
  pixels, GPU_ACTIVE/πWM and fresh reboot.

The final `pci-success` run includes the complete graphical menu,
resolution/recovery, early-`rc`, metadata and profiling suite. It reports
`bhyvefb_status=kms-ready`, one newbus attempt, and the real probe PASS. Greeter
and session captures were reviewed. A prior full-suite wait timed out at the
service boundary; extending the bounded diagnostic wait to 120 seconds produced
a complete passing run without changing the driver.

Final `bhyvefb.ko` SHA-256:
`5b3c4f16432a5ee1574e46ebea263a03adc47a12b1819f0e128413c9e73b4eea`.
Final driver-aware probe SHA-256:
`9a2623e147d732794d84dd7dc16b457e04f2fa83edcb4a165c0683f71b5a88ed`.

This verifies a native PCI reference driver on bhyve, not physical GPU register
programming, hardware mode timing or vblank. No host files, loaded host module,
boot environment or boot configuration was changed.

## Full GH-16/GH-17 ownership variants — verified 2026-12-05

`hw.efidrm_handoff_quiesces` records completed efidrm quiescence independently of
native attach attempts. The HRC service uses it to emit `efi_quiesced` even when
metadata/BAR validation prevents the driver callback. Three real ownership boots
pass with ordered `handoff_begin,efi_quiesced,gpu_failed,efi_restored,greetd_start`,
`KEEP_EFI`, restored vgapci/efidrm and normal πWM:

- `pci-no-pci`: HMETA flags 4, no PCI identity, `status=no-pci-id`, zero BAR
  authorization and zero bhyvefb/newbus attempts (GH-16);
- `pci-outside-bar`: forced consumer BAR rejection, flags 5, `bar_valid=0`, zero
  native attempts (GH-17);
- `pci-wrong-function`: validly encoded hostbridge `0000:00:00.0` instead of the
  display function, `bar_valid=0`, `bhyvefb_status=idle`, zero newbus attempts.
  This final run includes the complete menu/profile suite and also covers the
  wrong-device association requirement.

The 31 standalone checks retain exact start/end straddling, zero-range and
overflow cases, so the pure malformed-range subtests and real ownership fallback
are both covered. Final efidrm SHA-256:
`17dbc6b36bd6abe40361bfe1a0859647c73e59eda6515cc53f098370c9f528ee`.
Final loader SHA-256:
`5abb56f91d94d7ec2306c685dc5d3b7103840de19d2a3adb7ece9a1ef9737130`.

## Step 8 — started: physical AMD Ellesmere display-engine driver

Read-only host enumeration identifies the target as `0000:01:00.0`, AMD vendor
`0x1002`, device `0x6fdf` (Polaris 20 XL/XTR, RX 580 2048SP / RX 590 GME), with
function 1 providing Ellesmere HDMI audio. The physical display BARs are:

| RID | BAR | Type | Base | Size |
| --- | --- | --- | --- | --- |
| `0x10` | 0 | prefetchable 64-bit memory | `0xc0000000` | 256 MiB VRAM |
| `0x18` | 2 | prefetchable 64-bit memory | `0xd0000000` | 2 MiB |
| `0x20` | 4 | I/O | `0xe000` | 256 bytes |
| `0x24` | 5 | 32-bit memory | `0xdfe00000` | 256 KiB MMIO registers |

`driver/ellesmere` follows bhyvefb's native newbus structure with exact
`1002:6fdf` matching and `hw.ellesmere.enable=0` default. Attach reserves BAR 0
VRAM and BAR 5 MMIO and detach releases them; it performs no mapping, register
reads or writes, ROM enabling, GPU reset, KMS publication or mode setting.
Runtime `hw.ellesmere_enable`, attach/detach/failure counters and a status string
support bounded resource-only testing. The complete PCI/firmware inventory,
unknown ATOM/VBIOS state and staged register contract are in
[ellesmere.md](ellesmere.md).

**One-shot resource-only test staged, not run — 2026-12-05.** BE
`este-ellesmere-rsrc-88c04ff9` was cloned from the running/persistent
`este-c-regions-1fc6d1c`. Only `ellesmere.ko`, its disabled-by-default rc test,
`hw.ellesmere.enable=1`, and `ellesmere_attach_test_enable=YES` were installed in
the clone. The test detaches vgapci, requires one `resource-only` attach and the
expected BAR ranges, then restores vgapci/efidrm and graphical services. It has
no MMIO operation or `devctl reset`. Built and staged module SHA-256:
`88c04ff967b1a0dea0b61a125cea633dea365c4b99f18068f5fde3e33c6389f6`.
The running BE has no `/boot/modules/ellesmere.ko`; its files and the ESP were
not modified.

The test BE is temporary (`T`) only; `este-c-regions-1fc6d1c` remains running
and persistent (`NR`). Stock UEFI `Boot0000` remains active and second in
BootOrder `0014,0000,0015,0016,0001,0002,0003`; `STOCK.EFI` and
`/boot/loader_lua.efi` retain SHA-256
`c1280e14b7f4eaa7276b660fc740bd2745f529e8f19530d1b7b5e4bd90900e2d`.
No host attach has happened and no attach success is claimed. After an explicitly
approved test boot, `/var/run/ellesmere-attach-test.log` and the restored
efidrm/πWM session are the acceptance evidence. Only after resource ownership
and restoration are proven should a separate read-only MMIO milestone be designed.
