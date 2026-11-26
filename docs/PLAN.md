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

Step 2 of 5 done (2026-11-26). Dumb buffers, mmap and SETCRTC work end
to end: modetest's SMPTE bars land in the real framebuffer, verified
byte-for-byte through /dev/mem. Next is step 3 (PAGE_FLIP + events).

## Steps

| Step | Goal | Status | Commits |
|---|---|---|---|
| 0 | cdev + VERSION/GET_CAP/GET_UNIQUE + client caps | **done** 2026-11-26 | `eabd032`, `6abe47c` |
| 1 | mode objects + GET* ioctls + DPMS property | **done** 2026-11-26 | `27b0a69` |
| 2 | dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern | **done** 2026-11-26 | (this commit) |
| 3 | PAGE_FLIP + events + poll → animation, flip latency measured | next | |
| 4 | πWM: `WLR_RENDERER=pixman` under seatd → desktop | | |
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
  cairo optional (built without).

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

## Step 3 — next

**Scope.** PAGE_FLIP (validate, copy, queue flip-complete event),
the event queue with read/poll, WAIT_VBLANK (immediate reply, fake
counter), EBUSY on a second pending flip. Semantics:
[flip-events.md](flip-events.md).

**Done when.** `modetest -M efidrm -s 1@3:1024x768 -v` animates
(vblank-timed flips), `poll` wakes on each flip, the step-2 tests
still pass, and flip latency under animation is recorded here.
