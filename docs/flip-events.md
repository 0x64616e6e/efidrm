# Flip-complete and vblank events: what wlroots expects, field by field

Source: wlroots 0.20.2 (`backend/drm/legacy.c`, `drm.c`, `util.c`) and
libdrm 2.4.134 (`xf86drmMode.c`, `drm.h`). This is the contract efidrm's
event queue (step 3) must satisfy.

## The flow

1. wlroots arms a flip: `drmModePageFlip(fd, crtc_id, fb_id,
   DRM_MODE_PAGE_FLIP_EVENT, user_data)` (`legacy.c`). `user_data` is
   wlroots' `struct wlr_drm_page_flip *`; it means nothing to the kernel
   and must come back **verbatim**.
2. The kernel switches scanout to `fb_id` and queues one
   `struct drm_event_vblank` on the fd's event queue.
3. wlroots' event loop: `poll(fd)` says readable, `drmHandleEvent(fd,
   &event)` (`drm.c:2097`) does `read(fd, buf, len)`, parses each event,
   and calls the registered page-flip handler with
   `(sequence, tv_sec, tv_usec, crtc_id, user_data)`.
4. `user_data` identifies the pending flip; wlroots then matches `crtc_id`
   against the connector's **CRTC object ID** (`drm.c:528-548,2009-2016`)
   and clears `pending_page_flip`. A wrong `user_data` strands the flip;
   a wrong `crtc_id` leaves the connector pending and can free the shared
   page-flip state while the connector still references it.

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
- `crtc_id` = the CRTC **object ID**, *not* its index in GETRESOURCES.
  `DRM_CAP_CRTC_IN_VBLANK_EVENT=1` specifically promises this field;
  wlroots requires that cap and compares the value with `conn->crtc->id`.
  efidrm's one CRTC has object ID `EFIDRM_CRTC_ID` (3), so the field is 3.
  The earlier index-0 interpretation was wrong for wlroots 0.20.2.

## Delivery rules

- Events are **queued**, never delivered synchronously. Queueing during
  the PAGE_FLIP ioctl is fine: wlroots only reads after the ioctl
  returns, and its pending state is already set by then.
- A queued event belongs to the open that armed it. Each open has its
  own queue (in its devfs cdevpriv state): PAGE_FLIP and WAIT_VBLANK
  queue on the calling open, `read`/`poll` see only that open's events,
  and closing the open frees what it left unread. The first design had
  one device queue, and the next process could receive an old pointer
  and crash in libdrm's callback; draining on last close fixed that for
  one client only.
- A queue holds at most 128 events (`EFIDRM_EVENT_MAX`: 4096 bytes, the
  event space Linux gives a DRM file). The slot is reserved before the
  flip is performed, so arming one more event fails with `ENOMEM` and
  leaves the screen unchanged; a flip without the event flag is not
  affected, and reading makes room again. wlroots reads each event
  before arming the next flip and never comes near the limit.
- `poll()` reports `POLLIN` exactly when the queue is non-empty; `read()`
  drains one or more whole events (libdrm's buffer walk tolerates several
  per read). Empty queue: block, or `EAGAIN` under `O_NONBLOCK`.
- FreeBSD `select()` needs `POLLRDNORM`, not bare `POLLIN`: its read-set
  mask is `POLLRDNORM|POLLHUP|POLLERR` (`sys_generic.c:select_flags`).
  Return `POLLIN|POLLRDNORM` for queued events so both wlroots' `poll()`
  and modetest's `select()` wake up. This was the initial step-3 bug:
  PAGE_FLIP succeeded and queued events, but modetest slept in select.
- A second `PAGE_FLIP` while one is pending fails `EBUSY`. efidrm copies
  and completes within each ioctl, so no flip remains pending and no
  separate pending flag is needed.
- Immediate completion is legal: the ABI promises no real vblank wait
  (vkms and simpledrm complete in the commit path too). The flip is
  "done" when the shadow buffer has been copied to the scanout.

## `WAIT_VBLANK` without the event flag

`drmWaitVBlank(fd, &_DRM_VBLANK_RELATIVE, 1)` blocks until the counter
advances. With a fake counter there is nothing to wait for: reply
immediately with the current `sequence` and the same monotonic timestamp
in `reply.tval_sec`/`tval_usec`. With `_DRM_VBLANK_EVENT`, queue a
`DRM_EVENT_VBLANK` (type 0x01, same payload layout) instead of blocking.
For this event, `user_data` comes from the request's `signal` field (DRM
uses that storage as an opaque cookie when `_DRM_VBLANK_EVENT` is set),
not from `request.sequence`. wlroots' legacy path uses neither form;
video players such as mpv may use the blocking form.
