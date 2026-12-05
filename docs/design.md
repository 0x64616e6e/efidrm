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
- **Native same-device PRIME references.** wlroots requires PRIME import at
  DRM startup and its dumb allocator exports every buffer, even with
  pixman. HANDLE_TO_FD returns a FreeBSD `DTYPE_DEV`/`DFLAG_PASSABLE` file
  holding a GEM reference; FD_TO_HANDLE returns the existing handle with a
  reference paired by GEM_CLOSE. This supports wlroots' buffer hand-off
  without Linux dma-buf, drm2, or LinuxKPI. Other devices' fds are refused.
  It is also the only way a buffer crosses opens: handles are per open.
- **Buffers are VM objects; handles and framebuffers belong to an open.**
  Userspace maps a buffer's `vm_object` through `d_mmap_single`, so a
  mapping holds its own reference and cannot outlive the pages. Per-open
  state hangs off devfs cdevpriv; its destructor reclaims everything the
  client created. See [gem-design.md](gem-design.md).
  PRIME fileops implement `fo_fill_kinfo` for procstat and process core dumps,
  and close saves the softc pointer before freeing the per-fd structure.
- **One master, DRM-style.** The first open of a device with no master
  becomes master; only the master may SETCRTC, PAGE_FLIP, set DPMS or
  the cursor, or AUTH_MAGIC (EACCES otherwise). Reading state, dumb
  buffers, ADDFB and events are open to every opener. Master can be
  dropped, and taken (when free) by the process that opened a file that
  has held it, or by a privileged caller such as seatd; a closing master
  leaves the device without one and the next open inherits. PRIME needs
  an authenticated open: the master and privileged openers are
  authenticated from the start, others through GET_MAGIC and the master's
  AUTH_MAGIC, which accepts each magic once. `DRM_CLIENT_CAP_UNIVERSAL_PLANES`
  is per open; without it GETPLANERESOURCES lists no planes, since the
  only plane is the primary.
- **Exclusive scanout ownership is a hard safety requirement.** The EFI
  framebuffer address can lie inside a GPU's VRAM BAR. Once a vendor DRM
  driver owns that GPU, the memory is live device state, not an inert
  firmware framebuffer; CPU writes can corrupt VRAM and reset the GPU.
  At load, efidrm therefore probes device creation before mapping the
  framebuffer and refuses an existing `dri/card0` with `EBUSY`.
  `hw.efidrm.allow_with_gpu=1` exists only for read-only discovery tests,
  never for SETCRTC/PAGE_FLIP/DPMS/fbtest/modetest scanout or πWM. Pixel
  tests require a target with no GPU vendor driver; the lab host qualifies
  only while amdgpu remains disabled. The current guard is a development-
  time load check, not protection against a vendor driver loaded later.
- **Initialize after devfs.** The module registers at `SI_SUB_DRIVERS`, not
  `SI_SUB_KLD`: `make_dev_p()` requires devfs, which is initialized at the
  later `SI_SUB_DEVFS` stage. The early order worked for late `kldload` but
  panicked during loader-driven boot on the lab host. Device nodes are
  `root:video 0660`; seatd's initial fd hand-off is not enough because
  wlroots' dumb allocator reopens `/dev/dri/card0` directly as `_greetd`.
- **vt keeps the recovery console; πWM takes the display.** efifb/vt owns
  console and panic text on the same memory until userspace flips. The lab
  boot keeps `boot_mute=NO` and gettys on ttyv1–ttyv7 for recovery, disables
  only ttyv0, and uses greetd `vt = "none"` because its VT-switching code is
  Linux-specific. There is no graphical boot splash yet; the graphical
  experience begins when greetd starts πWM. Do not disable the recovery
  gettys until the boot path has stabilized.
- **Native boot/session selection.** `/boot/loader.conf` loads efidrm;
  `/etc/rc.conf` starts seatd then greetd. The installed `piwm-session`
  detects `hw.efidrm_fb_addr` and only then defaults to pixman and card0;
  explicit environment settings still win, and other DRM sessions are
  unaffected. No Linux service, Linuxulator module or LinuxKPI is involved.
  `efi_max_resolution=5k` overrides the stock `1x1` limit so the loader picks
  the largest GOP mode up to 5K before `ExitBootServices`; efidrm inherits
  that mode and does not pretend to change real display timings afterward.
- **Native GPU hand-off (guest ownership core and GPU_ACTIVE boot implemented;
  production native-hardware hand-off pending).** A supported native
  driver takes over once before greetd, after efidrm clients, driver-owned
  allocations, console writers and the firmware-framebuffer mapping are
  quiescent. A surviving GEM mapping is detached system RAM, not a scanout
  mapping, and may remain after its isolation is proven. Exact GOP-handle PCI
  identity and native BAR containment are required before GPU touch. GOP's mode
  list limits only efidrm's inherited framebuffer; it does not cap native mode
  discovery. No live πWM driver swap is planned. The ownership state machine,
  optional boot-GPU loader metadata and fake-driver bhyve acceptance scenarios
  are in [gpu-handoff.md](gpu-handoff.md). The current implementation provides
  read-only PCI/BAR discovery, a serialized guest ownership core with pre/post-
  touch handling, and early-`rc` HRC1 `KEEP_EFI`/`RECOVERY`/`GPU_ACTIVE`
  integration through a native-KMS `test/gpufixture`; `driver/bhyvefb` also
  verifies controlled vgapci detach/reprobe, HMETA/BDF/BAR association, native
  BAR mapping and PCI GPU_ACTIVE into πWM. Full GH-16/GH-17 ownership rejection/
  restoration variants also pass. `driver/ellesmere` starts the physical AMD
  Polaris 20 path with exact identity and disabled BAR ownership. Its native
  register/initialization contract and resource-only recovery test are specified
  in [ellesmere.md](ellesmere.md). A one-shot resource-only BE is staged but has
  not booted; physical attach, registers, timing and production hand-off remain
  unverified. The running BE and ESP have not changed.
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
- **Failed loads clean up exactly once.** FreeBSD's
  `module_register_init()` sends `MOD_UNLOAD` after a failed `MOD_LOAD`
  (`kern_module.c:120-123`). The load handler returns on failure without
  doing a second local teardown; the unload handler accepts partially
  initialized state through explicit flags. Doing both caused the step-3
  guard test to double-destroy state and panic with a page fault.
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
| PRIME | 3 (IMPORT\|EXPORT) | required by wlroots startup + dumb allocator |
| TIMESTAMP_MONOTONIC | 1 | required by wlroots (`drm.c:85`) |
| CURSOR_WIDTH/HEIGHT | 0 | software cursor |
| ADDFB2_MODIFIERS | 0 | no modifiers |
| CRTC_IN_VBLANK_EVENT | 1 | events carry the CRTC object ID (3) |
| SYNCOBJ, SYNCOBJ_TIMELINE, ASYNC_PAGE_FLIP, ATOMIC_ASYNC_PAGE_FLIP | 0 | |

Client caps: UNIVERSAL_PLANES accepted and kept per open; ATOMIC refused
(EOPNOTSUPP) — that refusal is what selects wlroots' legacy path.

wlroots' startup against this: the backend's open (its own, or the one
seatd made as root and handed over) is the first and so the master. The
dumb allocator's lease attempt gets EOPNOTSUPP, so it reopens the node,
checks `drmIsMaster` on the backend fd — libdrm implements that as
AUTH_MAGIC of magic 0, which must fail with anything but EACCES for a
master, hence EINVAL — then GET_MAGIC on the new fd and AUTH_MAGIC on
the backend fd. Only after that may the allocator's open export its
buffers through PRIME.

Properties: connector DPMS plus the plane's immutable enum `type=PRIMARY`.
OBJ_GETPROPERTIES accepts the exact object type and DRM_MODE_OBJECT_ANY;
wlroots uses both when discovering planes.

Ioctl surface: VERSION, GET_UNIQUE, GET_CAP, SET_CLIENT_CAP,
SET_MASTER, DROP_MASTER, GET_MAGIC/AUTH_MAGIC, WAIT_VBLANK; GETRESOURCES, GETCONNECTOR, GETENCODER, GETCRTC,
GETPLANERESOURCES, GETPLANE, SETCRTC, PAGE_FLIP, ADDFB, ADDFB2, RMFB,
CLOSEFB, GETFB, GETPROPERTY, SETPROPERTY (DPMS only), SETCURSOR (hide
only); CREATE_DUMB, MAP_DUMB, DESTROY_DUMB, GEM_CLOSE, PRIME_HANDLE_TO_FD,
PRIME_FD_TO_HANDLE + fd mmap; read/poll for events.

Rejected (ENOTTY/EINVAL/EOPNOTSUPP): ATOMIC, leases (EOPNOTSUPP triggers
wlroots' plain-reopen fallback), visible hardware cursors, gamma
(`gamma_size=0`; modetest still probes SETGAMMA and tolerates ENOTTY),
VRR (property absent), modifiers, SETPLANE, DIRTYFB.

Event readiness returns `POLLIN|POLLRDNORM`: wlroots uses `poll(2)`, while
modetest uses `select(2)`, whose FreeBSD read-set mask excludes bare
`POLLIN`. Events carry monotonic timestamps, an increasing fake sequence,
the CRTC object ID, and the exact caller cookie. Queues are per open and capped
at 128 unread events (ENOMEM beyond that, before any side effect); an
open's unread events are freed when it closes, so a cookie never reaches
another client. See flip-events.md.

## Error conventions

ENOTTY = not implemented; EINVAL = implemented but argument unsupported;
EOPNOTSUPP = known and deliberately refused (ATOMIC client cap).

## Risks

- Scanout ownership: the step-2/early-step-3 host tests wrote the RX 580's
  live VRAM and caused two amdgpu resets. The load guard prevents the
  known collision but cannot prevent a later vendor-driver load; keeping
  amdgpu disabled and an eventual boot-time ownership policy are required.
- Module lifetime: cdev opens and PRIME fds are counted. The open count
  lives in the cdevpriv destructor, which runs once per open. MOD_UNLOAD
  returns EBUSY while either count is nonzero; after the counts reach zero,
  unload_pending rejects racing new opens before teardown. PRIME fds refer
  to GEM and the softc. Userspace mappings are not counted and need not
  be: they reference VM objects, not module memory, and survive unload.
  `fget` on FreeBSD 15.1 also requires a valid
  cap_rights_t pointer (NULL caused the PRIME-test page-fault panic).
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
- Step-2 simplification: one mutex (`gem_lock`) covers buffers, handle
  tables, fbs and the current scanout, held across the SETCRTC copy.
  Revisit if the copy ever gets long (4K).
- Session hand-over relies on the previous master closing (or dropping
  master) before the next compositor modesets. A second compositor that
  starts while the first still holds the device gets EACCES instead of
  drawing over it. greetd ends the greeter before starting the session;
  that path has not been re-run on the lab host since master was added.
- Buffer memory is wired and charged to no process. Its total is capped
  by `hw.efidrm_buf_max` (default a quarter of RAM; a loader tunable and
  a runtime sysctl); `hw.efidrm_buf_bytes` reports use. The cap is
  device-wide, not per client.

## Steps

Status is tracked in [docs/PLAN.md](docs/PLAN.md) (the living plan;
this file keeps the standing decisions).

0. cdev + VERSION/GET_CAP/GET_UNIQUE + client caps.
1. Mode objects + GET* ioctls + DPMS property → modetest lists the mode.
2. Dumb buffers + mmap + ADDFB2 + SETCRTC copy → test pattern.
3. PAGE_FLIP + events + poll → animation; measure flip latency.
4. πWM: `WLR_RENDERER=pixman` under seatd → desktop.
5. Boot integration: loader/devfs ordering, console hand-off, greetd.
