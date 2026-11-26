# Flip-complete and vblank events: what wlroots expects, field by field

Source: wlroots 0.20.2 (`backend/drm/legacy.c`, `drm.c`, `util.c`) and
libdrm 2.4.134 (`xf86drmMode.c`, `drm.h`). This is the contract efidrm's
event queue (step 3) must satisfy.

## The flow

1. wlroots arms a flip: `drmModePageFlip(fd, crtc_id, fb_id,
   DRM_MODE_PAGE_FLIP_EVENT, user_data)` (`legacy.c`). `user_data` is
   wlroots' own pointer (the `wlr_drm_crtc *`); it means nothing to the
   kernel and must come back **verbatim**.
2. The kernel switches scanout to `fb_id` and queues one
   `struct drm_event_vblank` on the fd's event queue.
3. wlroots' event loop: `poll(fd)` says readable, `drmHandleEvent(fd,
   &event)` (`drm.c:2097`) does `read(fd, buf, len)`, parses each event,
   and calls the registered page-flip handler with
   `(sequence, tv_sec, tv_usec, user_data)`.
4. wlroots matches the event to the pending flip **by `user_data` alone**
   and clears its `flip_pending` state. A wrong `user_data` strands the
   flip forever (the output never updates again).

## `struct drm_event_vblank`, field by field

```c
struct drm_event_vblank {
	struct drm_event base;      /* type, length */
	uint64_t         user_data;
	uint32_t         tv_sec;
	uint32_t         tv_usec;
	uint32_t         sequence;
	uint32_t         crtc_id;
};                              /* 32 bytes total */
```

- `base.type` = `DRM_EVENT_FLIP_COMPLETE` (0x02) for a page flip,
  `DRM_EVENT_VBLANK` (0x01) for a `WAIT_VBLANK` with the `_DRM_VBLANK_EVENT`
  flag. wlroots' legacy path only ever sees FLIP_COMPLETE.
- `base.length` = `sizeof(struct drm_event_vblank)` = 32. libdrm walks a
  read buffer by `length`; a wrong value desynchronizes every later event.
- `user_data` = the exact `uint64_t` from the arming call. Opaque, verbatim,
  no interpretation.
- `tv_sec`, `tv_usec` = the time the flip took effect, split into seconds
  and microseconds. Because efidrm reports `DRM_CAP_TIMESTAMP_MONOTONIC=1`
  (and wlroots *requires* that cap — `drm.c:85` fails startup without it),
  this must be `CLOCK_MONOTONIC`: in-kernel `nanouptime()`, which shares
  the userspace monotonic timecounter. Not `nanotime()` (that's realtime).
- `sequence` = the vblank counter at flip time. There is no real vblank on
  a firmware framebuffer, so efidrm fakes a monotonically increasing
  counter (start at 1, increment per completed flip). wlroots mostly
  ignores it in the legacy path, but it must be present and must not go
  backwards; `WAIT_VBLANK` replies use the same counter.
- `crtc_id` = the CRTC **index** (0 … n-1), *not* the object id — the
  field is only present because efidrm claims
  `DRM_CAP_CRTC_IN_VBLANK_EVENT=1`. With one CRTC: 0.

## Delivery rules

- Events are **queued**, never delivered synchronously. Queueing during
  the PAGE_FLIP ioctl is fine: wlroots only reads after the ioctl
  returns, and its `flip_pending` flag is already set by then.
- `poll()`/`kevent()` must report `POLLIN` exactly when the queue is
  non-empty; `read()` drains one or more whole events (libdrm's buffer
  walk tolerates several per read). Empty queue: block, or `EAGAIN`
  under `O_NONBLOCK`.
- A second `PAGE_FLIP` while one is pending fails `EBUSY`. efidrm
  completes flips immediately, so it never pends — but honor the rule
  anyway; it costs one flag.
- Immediate completion is legal: the ABI promises no real vblank wait
  (vkms and simpledrm complete in the commit path too). The flip is
  "done" when the shadow buffer has been copied to the scanout.

## `WAIT_VBLANK` without the event flag

`drmWaitVBlank(fd, &_DRM_VBLANK_RELATIVE, 1)` blocks until the counter
advances. With a fake counter there is nothing to wait for: reply
immediately with the current `sequence` and the same monotonic timestamp
in `reply.tval_sec`/`tval_usec`. With `_DRM_VBLANK_EVENT`, queue a
`DRM_EVENT_VBLANK` (type 0x01, same payload layout) instead of blocking.
wlroots' legacy path uses neither; video players (mpv) use the first.
