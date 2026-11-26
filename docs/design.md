# efidrm design

A native FreeBSD KMS driver for the EFI framebuffer: one fixed mode, dumb
buffers, legacy KMS ioctls. It exists so a Wayland compositor (πWM) can
drive any UEFI machine's display with no GPU vendor driver, no drm-kmod,
no LinuxKPI, no linuxulator, and no dependency on the deprecated drm2
core (`gone_in(16)` upstream).

## Decisions

- **Self-contained.** efidrm implements the DRM userspace ABI on its own
  cdev. The ABI structs are vendored in `kmod/efidrm_abi.h` (from
  FreeBSD's libdrm headers, MIT) — not included from drm2, so drm2's
  removal in FreeBSD 16 cannot touch this driver. The ABI is a contract
  with libdrm, and it is stable.
- **Legacy KMS only, deliberately.** wlroots 0.20 falls back to its
  legacy interface when `DRM_CLIENT_CAP_ATOMIC` is refused
  (`backend/drm/drm.c:107`). Legacy is the smallest surface that drives
  a fixed-mode device; atomic can be added later without breaking it.
- **Shadow framebuffer.** Userspace renders into dumb buffers (cacheable
  RAM); the driver copies to the real firmware framebuffer (write-combined
  kernel mapping) on SETCRTC/PAGE_FLIP. Same shape as Linux's simpledrm.
- **vt keeps the console.** efifb/vt owns splash, console and panic text
  on the same memory; efidrm only writes when userspace flips. With
  `boot_mute` and no gettys nothing fights; a panic still reveals itself.
- **Immediate flip completion.** No vblank interrupt exists; flips
  complete in the ioctl path, events are queued (see
  [flip-events.md](flip-events.md)).
- **FreeBSD ioctl convention.** For `_IOW`/`_IOWR` commands the kernel
  (`sys_ioctl`, sys_generic.c) copies the argument struct into a kernel
  buffer before `d_ioctl` and copies it back after; handlers receive a
  kernel pointer and must not `copyin`/`copyout` the struct (that is the
  Linux convention and fails EFAULT here). Only pointers *inside* the
  structs (drm_version.name & co) are still userspace addresses. Found
  the hard way in step 0; drm2's `drm_copy_field` is the same shape.
- **Empty GET_UNIQUE.** libdrm's `drmOpenByName` (what `modetest -M` and
  wlroots' device matching use) *skips* a device whose busid is
  non-empty, reading it as "claimed by an X server". Modern drivers
  report an empty unique until something claims them with SET_UNIQUE, so
  efidrm returns `unique_len=0`. Found in step 1: a made-up busid made
  the device unopenable by name.
- **GET_CAP coverage.** Reviewed against every `drmGetCap` in wlroots
  0.20.2 at startup (`backend/drm/drm.c`, `render/allocator/drm_dumb.c`):
  CURSOR_WIDTH/HEIGHT, PRIME, CRTC_IN_VBLANK_EVENT, TIMESTAMP_MONOTONIC,
  ASYNC_PAGE_FLIP, ATOMIC_ASYNC_PAGE_FLIP, SYNCOBJ_TIMELINE,
  ADDFB2_MODIFIERS, DUMB_BUFFER — the table answers all of them;
  DUMB_PREFERRED_DEPTH/DUMB_PREFER_SHADOW/SYNCOBJ are extras for other
  clients. Nothing missing.

## The userspace contract (wlroots 0.20.2, verified against source)

Capabilities reported by GET_CAP:

| cap | value | why |
|---|---|---|
| DUMB_BUFFER | 1 | dumb buffers exist |
| DUMB_PREFERRED_DEPTH | 24 | XRGB8888 |
| DUMB_PREFER_SHADOW | 1 | we are a shadow driver |
| PRIME | 0 | no dmabuf; pixman needs none |
| TIMESTAMP_MONOTONIC | 1 | required by wlroots (`drm.c:85`) |
| CURSOR_WIDTH/HEIGHT | 0 | software cursor |
| ADDFB2_MODIFIERS | 0 | no modifiers |
| CRTC_IN_VBLANK_EVENT | 1 | events carry CRTC index |
| SYNCOBJ, SYNCOBJ_TIMELINE, ASYNC_PAGE_FLIP, ATOMIC_ASYNC_PAGE_FLIP | 0 | |

Client caps: UNIVERSAL_PLANES accepted; ATOMIC refused (EOPNOTSUPP) —
that refusal is what selects wlroots' legacy path.

Ioctl surface: VERSION, GET_UNIQUE, GET_CAP, SET_CLIENT_CAP,
SET_MASTER, DROP_MASTER, WAIT_VBLANK; GETRESOURCES, GETCONNECTOR,
GETENCODER, GETCRTC, GETPLANERESOURCES, GETPLANE, SETCRTC, PAGE_FLIP,
ADDFB, ADDFB2, RMFB, GETFB, GETPROPERTY, SETPROPERTY (DPMS only);
CREATE_DUMB, MAP_DUMB, DESTROY_DUMB + fd mmap; read/poll for events.

Rejected (ENOTTY/EINVAL): ATOMIC, PRIME, leases, cursor, gamma
(`gamma_size=0` so it is never called), VRR (property absent), modifiers,
SETPLANE, DIRTYFB.

## Error conventions

ENOTTY = not implemented; EINVAL = implemented but argument unsupported;
EOPNOTSUPP = known and deliberately refused (ATOMIC client cap).

## Risks

- ABI exactness: struct drift changes ioctl numbers (size is encoded in
  the command). Pinned by _Static_asserts in efidrm_abi.h, measured
  against libdrm 2.4.134/amd64.
- Full-frame memcpy per flip (~590 MB/s at 1440p60): fine for a
  no-effects desktop; measured 1.08 ms per 3 MB frame at 1024×768
  (~2.9 GB/s) in step 2, so ~5 ms at 1440p — 60 fps without damage
  tracking at these sizes.
- Fake vblank: fine for wlroots; video players get a plausible counter,
  not real timing.
- 32-bit compat (COMPAT_FREEBSD32): not implemented; nothing 32-bit
  drives this.
- Step-2 simplification: one mutex (`gem_lock`) covers buffers, fbs and
  the current scanout, held across the SETCRTC copy. Correct for the
  single-client design; revisit if the copy ever gets long (4K) or
  clients multiply.

## Steps

Status is tracked in [docs/PLAN.md](docs/PLAN.md) (the living plan;
this file keeps the standing decisions).

0. cdev + VERSION/GET_CAP/GET_UNIQUE + client caps.
1. Mode objects + GET* ioctls + DPMS property → modetest lists the mode.
2. Dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern.
3. PAGE_FLIP + events + poll → animation; measure flip latency.
4. πWM: `WLR_RENDERER=pixman` under seatd → desktop.
5. Boot integration: splash hand-off, gettys off, greetd.
