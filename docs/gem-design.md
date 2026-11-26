# GEM design: dumb buffers, handle table, mmap

Step 2's memory design. The constraint set: no drm2, no LinuxKPI, and
the buffer must be reachable three ways — userspace CPU (mmap), kernel
CPU (the SETCRTC copy), and the scanout copy's source (same kernel CPU).

## Backing: contigmalloc, one kernel address, one physical address

Each dumb buffer is `contigmalloc`'d: wired, physically contiguous RAM.
That gives both addresses the driver needs with no further mapping:

- `buf->va` — kernel virtual address, used directly as the memcpy
  source in SETCRTC and as the fill target for DPMS blanking;
- `buf->pa` — physical address, handed to userspace page faults (below).

Userspace maps the buffer cacheable (normal RAM — it is the *shadow*;
the WC mapping of the real firmware framebuffer is kernel-only, set up
in `efidrm.c` with `pmap_mapdev_attr`). This is deliberate: WC in
userspace is slow to write and buys nothing for a shadow.

Known limit: `contigmalloc` can fail for large buffers under
fragmentation (a 2560×1440×4 shadow is 14 MB). Fine at the 1024×768
test size and usually fine at 1440p on a fresh boot. The documented
upgrade if it ever bites: one `vm_object` per buffer, returned from
`d_mmap_single` (the VM then enforces `obj->size` itself and pages need
not be contiguous), with a `vmap` for the kernel-side copy. Not built;
the handle table and cookie scheme below are unchanged by it.

## Handle table

A single global table (mutex-protected), handles are small increasing
integers starting at 1, never reused within a module load. DRM handles
are properly per-file; efidrm is single-client by design (one
compositor, via seatd), so a global table is sufficient and is what
`d_mmap` can reach (it gets the cdev, not the fd). The per-fd upgrade,
if multi-client ever matters: handles become per-open references to
globally-registered buffer objects — the table below already separates
the object (`struct efidrm_gem`) from its handle.

```c
struct efidrm_gem {
	uint32_t	 handle;
	uint32_t	 refs;		/* handle + fb + PRIME/import references */
	uint32_t	 width, height, bpp, pitch;
	uint64_t	 size;		/* page-rounded */
	void		*va;		/* contigmalloc */
	vm_paddr_t	 pa;
	LIST_ENTRY(...)	 link;
};
```

`refs` starts at 1 (the handle). Each ADDFB takes a reference;
RMFB/CLOSEFB drops it; DESTROY_DUMB drops the original handle's reference.
PRIME export takes one reference for its passable fd; import takes another
paired by GEM_CLOSE, even when it returns the same numeric handle. The
buffer is freed when refs reach 0 — so a framebuffer stays valid after its
creator's handle is destroyed, matching DRM semantics. These are native
same-device PRIME references, not Linux dma-buf objects.

## Offset cookies and the mmap path

`MAP_DUMB` returns `cookie = (uint64_t)handle << 32`. Userspace mmaps
with that offset. FreeBSD's device pager calls the driver's `d_mmap`
**per page fault** with the exact page offset
(`old_dev_pager_fault`, device_pager.c:414 → `csw->d_mmap(dev, offset,
&paddr, prot, &memattr)` at line 439), so every fault is validated
individually:

```
handle = offset >> 32;  off = offset & 0xffffffff;
buf = lookup(handle);   if (!buf || off >= buf->size) return EINVAL;
*paddr = buf->pa + off;  return 0;
```

An mmap that runs past the buffer faults with an error (SIGBUS to the
process) instead of mapping whatever physical memory follows — the
bounds check the classic once-per-mmap `d_mmap` cannot do.

Why not `d_mmap_single`: it returns a `vm_object` and the VM enforces
the object size, which is cleaner, but it needs a per-buffer
`vm_object` and a `vmap` for kernel access — more machinery than
contigmalloc + per-page validation for the same guarantee. It is the
documented upgrade path (above), not the step-2 choice.

## Framebuffers

`struct efidrm_fb_obj { uint32_t fb_id, width, height, pitch, format;
struct efidrm_gem *gem; }` — ids from a counter starting at 100 (clear
of the fixed object ids 1–4). ADDFB/ADDFB2 validate: handle exists,
width/height ≤ the mode's, pitch ≥ width×bpp/8 and ≤ the buffer's,
format ∈ the plane's list (XRGB8888, ARGB8888). SETCRTC validates the
CRTC id and the mode (must equal the fixed mode), then copies:

- per-row `memcpy` from `gem->va` to the WC mapping when pitches
  differ, one `memcpy` of `size` when they match (the common case:
  CREATE_DUMB returns `pitch = width×bpp/8`, which equals the real
  stride for the native format);
- `fb_id == 0` blanks (memset 0) — that is also what DPMS_OFF does;
  DPMS_ON re-copies the current fb.

GETCRTC reports the current `fb_id` (0 when blank). The scanned-out
pixels live in the real framebuffer, so RMFB/DESTROY_DUMB of the
on-screen fb never disturbs the picture — only the next SETCRTC does.
