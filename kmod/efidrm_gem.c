/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met:
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and/or other materials provided with the distribution.
 *
 * THIS SOFTWARE IS PROVIDED BY THE AUTHOR AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

/*
 * efidrm_gem.c — dumb buffers: create, map, destroy, and the mmap path.
 * The design (VM-object backing, per-open handles, offset cookies) is in
 * docs/gem-design.md.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/capsicum.h>
#include <sys/uio.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/rwlock.h>
#include <sys/malloc.h>
#include <sys/fcntl.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/proc.h>
#include <sys/stat.h>
#include <sys/user.h>
#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/pmap.h>
#include <vm/vm_extern.h>
#include <vm/vm_kern.h>
#include <vm/vm_map.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>

#include "efidrm.h"

/* ------------------------------------------------------------------ */
/* Buffer objects                                                      */
/* ------------------------------------------------------------------ */

static void
efidrm_gem_uncharge(struct efidrm_softc *sc, uint64_t size)
{

	mtx_lock(&sc->gem_lock);
	sc->gem_bytes -= size;
	mtx_unlock(&sc->gem_lock);
}

/* Undo efidrm_gem_alloc()'s hold on the first n pages and on the object.
 * Nothing here sleeps with a lock held: vm_page_unwire() is atomic, and
 * the kernel mapping is plain KVA the driver owns, not a kernel_map entry
 * over the object (see efidrm_gem_alloc). */
static void
efidrm_gem_release_pages(struct efidrm_gem *g, vm_pindex_t n)
{
	vm_pindex_t i;

	if (g->va != NULL) {
		pmap_qremove((vm_offset_t)g->va, atop(g->size));
		kva_free((vm_offset_t)g->va, g->size);
	}
	for (i = 0; i < n; i++)
		vm_page_unwire(g->pages[i], PQ_ACTIVE);
	free(g->pages, M_DEVBUF);
	vm_object_deallocate(g->obj);
}

/*
 * Allocate a buffer: an anonymous VM object whose pages the driver wires
 * one by one and maps into KVA of its own, so the scanout copy never
 * faults.  Pages are zeroed and need not be physically contiguous.
 * Returns with refs == 1.
 *
 * The kernel mapping is deliberately not a kernel_map entry over the
 * object (vm_map_find + vm_map_wire, as shm_map() does).  Removing such
 * an entry unwires through vm_object_unwire(), which sleeps on a busy
 * page while holding the kernel map's mutex — and userspace, which maps
 * the same object, can keep a page busy.  The next thread to want the
 * kernel map then panics ("sleeping thread holds vm map (system)").
 */
static int
efidrm_gem_alloc(struct efidrm_softc *sc, uint32_t width, uint32_t height,
    uint32_t bpp, struct efidrm_gem **gp)
{
	struct efidrm_gem *g;
	vm_pindex_t i, npages;
	vm_offset_t kva;
	vm_page_t m;

	g = malloc(sizeof(*g), M_DEVBUF, M_WAITOK | M_ZERO);
	g->width = width;
	g->height = height;
	g->bpp = bpp;
	g->pitch = width * (bpp / 8);
	g->size = round_page((uint64_t)g->pitch * height);
	g->refs = 1;
	npages = atop(g->size);

	/* Buffers are wired and charged to nobody, so the driver bounds
	 * their total: without this one client can starve the machine. */
	mtx_lock(&sc->gem_lock);
	if (g->size > sc->gem_bytes_max ||
	    sc->gem_bytes > sc->gem_bytes_max - g->size) {
		mtx_unlock(&sc->gem_lock);
		free(g, M_DEVBUF);
		return (ENOMEM);
	}
	sc->gem_bytes += g->size;
	mtx_unlock(&sc->gem_lock);

	g->obj = vm_pager_allocate(OBJT_SWAP, NULL, g->size, VM_PROT_DEFAULT,
	    0, NULL);
	if (g->obj == NULL) {
		efidrm_gem_uncharge(sc, g->size);
		free(g, M_DEVBUF);
		return (ENOMEM);
	}
	g->pages = malloc(npages * sizeof(*g->pages), M_DEVBUF, M_WAITOK);

	/* Nobody else can reach the object yet.  vm_page_grab() may sleep
	 * for memory (it drops the object lock to do so). */
	VM_OBJECT_WLOCK(g->obj);
	for (i = 0; i < npages; i++) {
		m = vm_page_grab(g->obj, i, VM_ALLOC_NORMAL | VM_ALLOC_WIRED |
		    VM_ALLOC_ZERO);
		if (!vm_page_all_valid(m)) {
			if ((m->flags & PG_ZERO) == 0)
				pmap_zero_page(m);
			vm_page_valid(m);
		}
		vm_page_xunbusy(m);
		g->pages[i] = m;
	}
	VM_OBJECT_WUNLOCK(g->obj);

	kva = kva_alloc(g->size);
	if (kva == 0) {
		efidrm_gem_release_pages(g, npages);
		efidrm_gem_uncharge(sc, g->size);
		free(g, M_DEVBUF);
		return (ENOMEM);
	}
	pmap_qenter(kva, g->pages, npages);
	g->va = (void *)kva;
	*gp = g;
	return (0);
}

/* Drop the driver's hold on the pages.  Userspace mappings hold their own
 * object references, so they stay valid (as plain anonymous memory, no
 * longer wired) and can never see freed kernel memory.  May sleep. */
static void
efidrm_gem_free(struct efidrm_softc *sc, struct efidrm_gem *g)
{

	efidrm_gem_release_pages(g, atop(g->size));
	efidrm_gem_uncharge(sc, g->size);
	free(g, M_DEVBUF);
}

/* Called with gem_lock held. */
void
efidrm_gem_ref(struct efidrm_gem *g)
{

	g->refs++;
}

/* Called without gem_lock: the final unref sleeps in the VM. */
void
efidrm_gem_unref(struct efidrm_softc *sc, struct efidrm_gem *g)
{
	bool last;

	mtx_lock(&sc->gem_lock);
	KASSERT(g->refs != 0, ("efidrm: gem refcount underflow"));
	last = --g->refs == 0;
	mtx_unlock(&sc->gem_lock);
	if (last)
		efidrm_gem_free(sc, g);
}

/* ------------------------------------------------------------------ */
/* Per-open handles                                                    */
/* ------------------------------------------------------------------ */

static struct efidrm_handle *
efidrm_handle_find(struct efidrm_file *ef, uint32_t handle)
{
	struct efidrm_handle *h;

	LIST_FOREACH(h, &ef->handles, link) {
		if (h->handle == handle)
			return (h);
	}
	return (NULL);
}

static struct efidrm_handle *
efidrm_handle_find_gem(struct efidrm_file *ef, struct efidrm_gem *g)
{
	struct efidrm_handle *h;

	LIST_FOREACH(h, &ef->handles, link) {
		if (h->gem == g)
			return (h);
	}
	return (NULL);
}

/* Give this open a name for g, or another reference to the name it
 * already has.  A new handle takes its own gem reference.  ENOSPC once
 * the open has used every handle number (they are never reused). */
static int
efidrm_handle_get(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct efidrm_gem *g, uint32_t *handlep)
{
	struct efidrm_handle *h, *new;
	int error = 0;

	new = malloc(sizeof(*new), M_DEVBUF, M_WAITOK | M_ZERO);
	mtx_lock(&sc->gem_lock);
	h = efidrm_handle_find_gem(ef, g);
	if (h != NULL) {
		h->refs++;
		*handlep = h->handle;
	} else if (ef->next_handle == 0) {
		error = ENOSPC;
	} else {
		h = new;
		new = NULL;
		h->handle = ef->next_handle++;
		h->refs = 1;
		h->gem = g;
		efidrm_gem_ref(g);
		LIST_INSERT_HEAD(&ef->handles, h, link);
		*handlep = h->handle;
	}
	mtx_unlock(&sc->gem_lock);
	free(new, M_DEVBUF);
	return (error);
}

/* Drop one reference to a handle; the last one releases its buffer
 * reference.  Lookup and removal are one critical section, so a client
 * can only ever drop references it took itself. */
static int
efidrm_handle_put(struct efidrm_softc *sc, struct efidrm_file *ef,
    uint32_t handle)
{
	struct efidrm_handle *h;
	struct efidrm_gem *g = NULL;

	mtx_lock(&sc->gem_lock);
	h = efidrm_handle_find(ef, handle);
	if (h == NULL) {
		mtx_unlock(&sc->gem_lock);
		return (ENOENT);
	}
	if (--h->refs == 0) {
		LIST_REMOVE(h, link);
		g = h->gem;
	}
	mtx_unlock(&sc->gem_lock);
	if (g != NULL) {
		free(h, M_DEVBUF);
		efidrm_gem_unref(sc, g);
	}
	return (0);
}

/* Resolve one of this open's handles to its buffer, with a new reference
 * the caller must drop (or keep, e.g. as a framebuffer's reference). */
struct efidrm_gem *
efidrm_gem_get(struct efidrm_softc *sc, struct efidrm_file *ef,
    uint32_t handle)
{
	struct efidrm_handle *h;
	struct efidrm_gem *g = NULL;

	mtx_lock(&sc->gem_lock);
	h = efidrm_handle_find(ef, handle);
	if (h != NULL) {
		g = h->gem;
		efidrm_gem_ref(g);
	}
	mtx_unlock(&sc->gem_lock);
	return (g);
}

/* This open's handle for g, or 0.  Called with gem_lock held. */
uint32_t
efidrm_gem_handle_locked(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct efidrm_gem *g)
{
	struct efidrm_handle *h;

	mtx_assert(&sc->gem_lock, MA_OWNED);
	h = efidrm_handle_find_gem(ef, g);
	return (h != NULL ? h->handle : 0);
}

/* The open is going away: release every handle it still holds. */
void
efidrm_gem_file_close(struct efidrm_softc *sc, struct efidrm_file *ef)
{
	struct efidrm_handle *h;

	for (;;) {
		mtx_lock(&sc->gem_lock);
		h = LIST_FIRST(&ef->handles);
		if (h != NULL)
			LIST_REMOVE(h, link);
		mtx_unlock(&sc->gem_lock);
		if (h == NULL)
			return;
		efidrm_gem_unref(sc, h->gem);
		free(h, M_DEVBUF);
	}
}

/* ------------------------------------------------------------------ */
/* Dumb-buffer ioctls and mmap                                         */
/* ------------------------------------------------------------------ */

static int
efidrm_gem_create(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_mode_create_dumb *c = (struct drm_mode_create_dumb *)data;
	struct efidrm_gem *g;
	int error;

	if (c->width == 0 || c->height == 0 || c->width > 16384 ||
	    c->height > 16384)
		return (EINVAL);
	if (c->bpp != 16 && c->bpp != 32)
		return (EINVAL);

	error = efidrm_gem_alloc(sc, c->width, c->height, c->bpp, &g);
	if (error != 0)
		return (error);
	error = efidrm_handle_get(sc, ef, g, &c->handle);
	if (error == 0) {
		c->pitch = g->pitch;
		c->size = g->size;
	}
	efidrm_gem_unref(sc, g);	/* the handle (if any) keeps its own */
	return (error);
}

static int
efidrm_gem_map(struct efidrm_softc *sc, struct efidrm_file *ef, caddr_t data)
{
	struct drm_mode_map_dumb *m = (struct drm_mode_map_dumb *)data;
	int error = 0;

	mtx_lock(&sc->gem_lock);
	if (efidrm_handle_find(ef, m->handle) != NULL)
		m->offset = (uint64_t)m->handle << 32;
	else
		error = ENOENT;
	mtx_unlock(&sc->gem_lock);
	return (error);
}

/*
 * d_mmap_single: called once per mmap(2), in the context of the open file,
 * with cookie = handle << 32 (+ a page-aligned offset into the buffer).
 * It hands the VM the buffer's own object, so the VM enforces the bounds
 * on every fault and the mapping holds an object reference of its own:
 * destroying the handle, closing the fd or unloading the module cannot
 * pull the pages out from under it.
 */
int
efidrm_gem_mmap_single(struct cdev *dev, vm_ooffset_t *offset, vm_size_t size,
    struct vm_object **object, int nprot)
{
	struct efidrm_softc *sc = dev->si_drv1;
	struct efidrm_file *ef;
	struct efidrm_gem *g;
	uint64_t off;
	int error;

	mtx_lock(&sc->lock);
	error = sc->quiesce_pending ? EBUSY : 0;
	mtx_unlock(&sc->lock);
	if (error != 0)
		return (error);
	error = devfs_get_cdevpriv((void **)&ef);
	if (error != 0)
		return (error);
	if (*offset < 0)
		return (EINVAL);
	off = (uint64_t)*offset & 0xffffffffULL;

	g = efidrm_gem_get(sc, ef, (uint64_t)*offset >> 32);
	if (g == NULL)
		return (EINVAL);
	if ((off & PAGE_MASK) != 0 || off > g->size || size > g->size - off) {
		efidrm_gem_unref(sc, g);
		return (EINVAL);
	}
	vm_object_reference(g->obj);	/* consumed by the new mapping */
	*object = g->obj;
	*offset = off;
	efidrm_gem_unref(sc, g);
	return (0);
}

/* A same-device PRIME fd is a passable file reference to a GEM object.
 * It is not a Linux dma-buf and needs no drm2/LinuxKPI support. */
struct efidrm_prime {
	struct efidrm_softc *sc;
	struct efidrm_gem *gem;
};

static int
efidrm_prime_stat(struct file *fp, struct stat *sb,
    struct ucred *active_cred)
{
	struct efidrm_prime *p = fp->f_data;

	memset(sb, 0, sizeof(*sb));
	sb->st_mode = S_IFCHR | 0600;
	sb->st_size = p->gem->size;
	sb->st_blksize = PAGE_SIZE;
	return (0);
}

static int
efidrm_prime_close(struct file *fp, struct thread *td)
{
	struct efidrm_prime *p = fp->f_data;
	struct efidrm_softc *sc = p->sc;

	fp->f_data = NULL;
	efidrm_gem_unref(sc, p->gem);
	free(p, M_DEVBUF);
	mtx_lock(&sc->lock);
	sc->prime_count--;
	mtx_unlock(&sc->lock);
	return (0);
}

static int
efidrm_prime_fill_kinfo(struct file *fp, struct kinfo_file *kif,
    struct filedesc *fdp)
{
	struct efidrm_prime *p = fp->f_data;

	kif->kf_type = KF_TYPE_DEV;
	snprintf(kif->kf_path, sizeof(kif->kf_path),
	    "efidrm PRIME %ux%u", p->gem->width, p->gem->height);
	return (0);
}

static const struct fileops efidrm_prime_fileops = {
	.fo_read = invfo_rdwr,
	.fo_write = invfo_rdwr,
	.fo_truncate = invfo_truncate,
	.fo_ioctl = invfo_ioctl,
	.fo_poll = invfo_poll,
	.fo_kqfilter = invfo_kqfilter,
	.fo_stat = efidrm_prime_stat,
	.fo_close = efidrm_prime_close,
	.fo_fill_kinfo = efidrm_prime_fill_kinfo,
	.fo_chmod = invfo_chmod,
	.fo_chown = invfo_chown,
	.fo_sendfile = invfo_sendfile,
	.fo_cmp = file_kcmp_generic,
	.fo_flags = DFLAG_PASSABLE,
};

static int
efidrm_prime_handle_to_fd(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct drm_prime_handle *args, struct thread *td)
{
	struct efidrm_prime *p;
	struct file *fp;
	int error;

	if ((args->flags & ~(O_CLOEXEC | O_RDWR)) != 0)
		return (EINVAL);
	p = malloc(sizeof(*p), M_DEVBUF, M_WAITOK);
	p->sc = sc;
	p->gem = efidrm_gem_get(sc, ef, args->handle);	/* the fd's reference */
	if (p->gem == NULL) {
		free(p, M_DEVBUF);
		return (ENOENT);
	}

	error = falloc(td, &fp, &args->fd, args->flags & O_CLOEXEC);
	if (error != 0) {
		efidrm_gem_unref(sc, p->gem);
		free(p, M_DEVBUF);
		return (error);
	}
	mtx_lock(&sc->lock);
	sc->prime_count++;
	mtx_unlock(&sc->lock);
	finit(fp, FREAD | FWRITE, DTYPE_DEV, p, &efidrm_prime_fileops);
	fdrop(fp, td);	/* the descriptor table keeps its own reference */
	return (0);
}

static int
efidrm_prime_fd_to_handle(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct drm_prime_handle *args, struct thread *td)
{
	struct efidrm_prime *p;
	struct file *fp;
	cap_rights_t rights;
	int error;

	cap_rights_init(&rights);
	error = fget(td, args->fd, &rights, &fp);
	if (error != 0)
		return (error);
	if (fp->f_ops != &efidrm_prime_fileops) {
		fdrop(fp, td);
		return (EINVAL);
	}
	p = fp->f_data;
	if (p->sc != sc) {
		fdrop(fp, td);
		return (EINVAL);
	}
	/* The held file keeps p->gem alive.  This open gets its existing
	 * handle (one more reference, paired by GEM_CLOSE) or a new one. */
	error = efidrm_handle_get(sc, ef, p->gem, &args->handle);
	fdrop(fp, td);
	return (error);
}

int
efidrm_gem_ioctl(struct efidrm_softc *sc, struct efidrm_file *ef, u_long cmd,
    caddr_t data, struct thread *td)
{

	switch (cmd) {
	case DRM_IOCTL_MODE_CREATE_DUMB:
		return (efidrm_gem_create(sc, ef, data));
	case DRM_IOCTL_MODE_MAP_DUMB:
		return (efidrm_gem_map(sc, ef, data));
	case DRM_IOCTL_MODE_DESTROY_DUMB:
		return (efidrm_handle_put(sc, ef,
		    ((struct drm_mode_destroy_dumb *)data)->handle));
	case DRM_IOCTL_GEM_CLOSE:
		return (efidrm_handle_put(sc, ef,
		    ((struct drm_gem_close *)data)->handle));
	case DRM_IOCTL_PRIME_HANDLE_TO_FD:
		return (efidrm_prime_handle_to_fd(sc, ef,
		    (struct drm_prime_handle *)data, td));
	case DRM_IOCTL_PRIME_FD_TO_HANDLE:
		return (efidrm_prime_fd_to_handle(sc, ef,
		    (struct drm_prime_handle *)data, td));
	default:
		return (ENOTTY);
	}
}
