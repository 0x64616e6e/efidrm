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

Step 1 of 5 done (2026-11-26). The device answers the identity and
mode-object ioctls; modetest is the real client. Next is step 2, the
first pixels on the screen.

## Steps

| Step | Goal | Status | Commits |
|---|---|---|---|
| 0 | cdev + VERSION/GET_CAP/GET_UNIQUE + client caps | **done** 2026-11-26 | `eabd032`, `6abe47c` |
| 1 | mode objects + GET* ioctls + DPMS property | **done** 2026-11-26 | `27b0a69` |
| 2 | dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern | next | |
| 3 | PAGE_FLIP + events + poll → animation, flip latency measured | | |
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

## Step 2 — next

**Scope.** Dumb buffers end to end: CREATE_DUMB/MAP_DUMB/DESTROY_DUMB
with a per-file handle table, `d_mmap` by offset cookie (cacheable RAM;
the WC mapping of the real fb stays kernel-only), ADDFB/ADDFB2/RMFB/
GETFB with format validation against the plane's formats, SETCRTC =
memcpy shadow → real fb, DPMS_OFF blanks (memset 0), DPMS_ON repaints.

**Done when.** `modetest -M efidrm -s 1@3:1024x768` (or the equivalent
 `-P` plane path) shows the SMPTE bars on the panel; step-0/1 tests
still pass; flip latency of a full-frame copy is measured and recorded
here.

**Watch.** Copy cost at 1024×768×4 B is trivial; at 2560×1440 it's
~590 MB/s per frame — measure now, decide about damage tracking with
numbers, not guesses.
