# GEM design: dumb buffers, per-open handles, mmap

The memory design. The constraint set: no drm2, no LinuxKPI, and the
buffer must be reachable three ways — userspace CPU (mmap), kernel CPU
(the SETCRTC copy), and the scanout copy's source (same kernel CPU) —
without any of them being able to outlive the pages.

## Backing: one VM object per buffer

Each dumb buffer is an anonymous swap-backed `vm_object`
(`vm_pager_allocate(OBJT_SWAP, ...)`). At creation the driver grabs every
page (`vm_page_grab` with `VM_ALLOC_WIRED`), zeroes it, and maps the lot
into kernel address space of its own (`kva_alloc` + `pmap_qenter`):

- `gem->obj` — the object; the driver holds one reference and every
  userspace mapping one of its own;
- `gem->pages` — the pages, each wired once by the driver;
- `gem->va` — the kernel address, the memcpy source for scanout. Wired
  pages never fault, so the copy is safe under `gem_lock`.

A new buffer never exposes stale kernel memory, and the pages need not be
physically contiguous, so large modes do not depend on finding 8–33 MB of
contiguous RAM.

**Why not a `kernel_map` entry.** The first version of this design mapped
the object with `vm_map_find` + `vm_map_wire` on `kernel_map`, as
`shm_map()` does. Removing such an entry unwires through
`vm_object_unwire`, which sleeps on a busy page **while holding the
kernel map's mutex**. Userspace maps the same object and can keep a page
busy (any fault in progress), so a free could sleep there; the next
thread wanting `kernel_map` then panicked in `propagate_priority` with
"sleeping thread holds vm map (system)". That check is unconditional,
so a stock kernel panicked too. Releasing now is `pmap_qremove`,
`kva_free`, one atomic `vm_page_unwire` per page and
`vm_object_deallocate`: nothing sleeps with a lock held.
`efidrm-faulttest` is the regression test.

Userspace maps the buffer cacheable (normal RAM — it is the *shadow*;
the WC mapping of the real firmware framebuffer is kernel-only, set up
in `efidrm.c` with `pmap_mapdev_attr`).

**Limit.** The pages are wired and no process is charged for them, so the
driver bounds their total: CREATE_DUMB fails with ENOMEM once
`hw.efidrm_buf_bytes` would pass `hw.efidrm_buf_max` (default a quarter
of RAM). Memory that only a userspace mapping still holds is no longer
wired and no longer counted.

**Lifetime.** `gem->refs` counts the driver's users: handles,
framebuffers, the current scanout and PRIME fds. At zero the driver
removes its kernel mapping, unwires the pages and drops its object
reference. A process
that still has the buffer mmap'd keeps the object — now ordinary
anonymous memory — through the mapping's own reference. DESTROY_DUMB,
close(2) and kldunload therefore cannot pull pages out from under a
mapping. (The first design used `contigmalloc` and a per-fault `d_mmap`
that returned physical addresses; nothing tied a mapping to the buffer,
so a client could keep writing pages after they were freed.)

## Per-open handles

Each open of the cdev has a `struct efidrm_file`, attached with
`devfs_set_cdevpriv`. It owns a private handle table: small increasing
integers starting at 1, never reused within that open. A handle is a
name for a buffer, with its own count:

```c
struct efidrm_handle {
	uint32_t	 handle;
	uint32_t	 refs;	/* CREATE_DUMB + imports into this open */
	struct efidrm_gem *gem;	/* holds one gem reference */
};
```

CREATE_DUMB makes a handle with `refs = 1`. PRIME import into an open
that already names the buffer returns the same handle and adds one;
into another open it creates a new handle there. DESTROY_DUMB and
GEM_CLOSE drop one, and the last removes the handle and releases its
single gem reference. Lookup and removal happen in one critical section.
A client can therefore only drop references it acquired: a second
DESTROY_DUMB is ENOENT and cannot eat a framebuffer's reference. (Linux
does not count imports — one GEM_CLOSE closes the handle — which is why
wlroots counts them itself; counting here is the lenient superset.)

A handle from one open means nothing in another: MAP_DUMB, mmap, ADDFB,
PRIME export and DESTROY_DUMB all resolve it in the caller's table.
Sharing a buffer between opens goes through a PRIME fd, as in DRM.

The cdevpriv destructor runs once per open, when the last reference to
the open file goes away. It removes the open's framebuffers and handles,
so a crashed compositor leaks nothing. It also carries the open count
that MOD_UNLOAD checks, replacing `d_close`/`D_TRACKCLOSE`.

## Offset cookies and the mmap path

`MAP_DUMB` returns `cookie = (uint64_t)handle << 32`. Userspace mmaps
with that offset, plus an optional page-aligned offset into the buffer.
`d_mmap_single` runs once per mmap(2) in the context of the open file,
so `devfs_get_cdevpriv` gives it the caller's handle table:

```
handle = offset >> 32;  off = offset & 0xffffffff;
gem = lookup(file, handle);
if (!gem || off + size > gem->size) return EINVAL;
vm_object_reference(gem->obj);  *object = gem->obj;  *offset = off;
```

The VM then maps the object itself: it enforces the bounds on every
fault and the mapping holds its reference until munmap or exit. The
driver keeps no per-mapping state and has no `d_mmap`.

## Framebuffers

`struct efidrm_fb_obj { uint32_t fb_id, width, height, pitch, format;
struct efidrm_gem *gem; struct efidrm_file *owner; }` — ids from a counter starting at 100 (clear
of the fixed object ids 1–4). ADDFB/ADDFB2 validate: the handle exists in the
caller's open, width/height ≤ the buffer's, pitch equals the buffer's,
format is XRGB8888, ARGB8888 or RGB565. A framebuffer id is global (any
open may scan it out or GETFB it) but the framebuffer belongs to the open
that created it: only that open may RMFB/CLOSEFB it, and it is removed
when that open closes. GETFB reports the caller's own handle for the
buffer, or 0. SETCRTC validates the
CRTC id and the mode (must equal the fixed mode), then copies:

- per-row `memcpy` from `gem->va` to the WC mapping when pitches
  differ, one `memcpy` of `size` when they match (the common case:
  CREATE_DUMB returns `pitch = width×bpp/8`, which equals the real
  stride for the native format);
- `fb_id == 0` blanks (memset 0) — that is also what DPMS_OFF does;
  DPMS_ON re-copies the current fb.

GETCRTC reports the current `fb_id` (0 when blank). The scanned-out
pixels live in the real framebuffer, so RMFB/DESTROY_DUMB of the
on-screen fb, or its owner closing, never disturbs the picture — only the next SETCRTC does.
