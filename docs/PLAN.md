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

Step 3 of 5 done (2026-11-26): PAGE_FLIP, queued flip-complete events,
read/poll/select and WAIT_VBLANK are verified on the lab host with amdgpu
disabled. Failed-load cleanup and cross-client stale-event delivery are
fixed; normal load/unload, pixel readback, 720 poll events and three
modetest animation runs pass. Next is step 4: πWM with pixman. The vendor
GPU driver must stay disabled throughout efidrm testing.

## Steps

| Step | Goal | Status | Commits |
|---|---|---|---|
| 0 | cdev + VERSION/GET_CAP/GET_UNIQUE + client caps | **done** 2026-11-26 | `eabd032`, `6abe47c` |
| 1 | mode objects + GET* ioctls + DPMS property | **done** 2026-11-26 | `27b0a69` |
| 2 | dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern | **done** 2026-11-26; host test unsafe, see incident | `92e54a9` |
| 3 | PAGE_FLIP + events + poll → animation; ownership/panic/event-lifetime fixes | **done** 2026-11-26 | `27a65dc` + event-lifetime fix commit |
| 4 | πWM: `WLR_RENDERER=pixman` under seatd → desktop | next | |
| 5 | boot integration: splash hand-off, gettys off, greetd | | |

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
