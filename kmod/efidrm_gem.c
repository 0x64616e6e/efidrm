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
 * The design (backing, handle table, offset cookies, per-page fault
 * validation) is in docs/gem-design.md.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/capsicum.h>
#include <sys/uio.h>
#include <sys/mutex.h>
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

#include "efidrm.h"

struct efidrm_gem *
efidrm_gem_lookup(struct efidrm_softc *sc, uint32_t handle)
{
	struct efidrm_gem *g;

	LIST_FOREACH(g, &sc->gems, link) {
		if (g->handle == handle)
			return (g);
	}
	return (NULL);
}

void
efidrm_gem_ref(struct efidrm_gem *g)
{

	g->refs++;
}

void
efidrm_gem_unref(struct efidrm_softc *sc, struct efidrm_gem *g)
{

	mtx_lock(&sc->gem_lock);
	if (--g->refs == 0) {
		LIST_REMOVE(g, link);
		mtx_unlock(&sc->gem_lock);
		contigfree(g->va, g->size, M_DEVBUF);
		free(g, M_DEVBUF);
		return;
	}
	mtx_unlock(&sc->gem_lock);
}

static int
efidrm_gem_create(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_create_dumb *c = (struct drm_mode_create_dumb *)data;
	struct efidrm_gem *g;

	if (c->width == 0 || c->height == 0 || c->width > 16384 ||
	    c->height > 16384)
		return (EINVAL);
	if (c->bpp != 16 && c->bpp != 32)
		return (EINVAL);

	g = malloc(sizeof(*g), M_DEVBUF, M_WAITOK | M_ZERO);
	g->pitch = c->width * (c->bpp / 8);
	g->size = round_page((uint64_t)g->pitch * c->height);
	g->va = contigmalloc(g->size, M_DEVBUF, M_WAITOK, 0, VM_MAX_ADDRESS,
	    PAGE_SIZE, 0);
	if (g->va == NULL) {
		free(g, M_DEVBUF);
		return (ENOMEM);
	}
	g->pa = vtophys(g->va);
	g->width = c->width;
	g->height = c->height;
	g->bpp = c->bpp;
	g->refs = 1;

	mtx_lock(&sc->gem_lock);
	g->handle = sc->next_handle++;
	LIST_INSERT_HEAD(&sc->gems, g, link);
	mtx_unlock(&sc->gem_lock);

	c->handle = g->handle;
	c->pitch = g->pitch;
	c->size = g->size;
	return (0);
}

static int
efidrm_gem_map(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_map_dumb *m = (struct drm_mode_map_dumb *)data;
	struct efidrm_gem *g;
	int error = 0;

	mtx_lock(&sc->gem_lock);
	g = efidrm_gem_lookup(sc, m->handle);
	if (g != NULL)
		m->offset = (uint64_t)g->handle << 32;
	else
		error = ENOENT;
	mtx_unlock(&sc->gem_lock);
	return (error);
}

static int
efidrm_gem_destroy(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_destroy_dumb *d = (struct drm_mode_destroy_dumb *)data;
	struct efidrm_gem *g;

	mtx_lock(&sc->gem_lock);
	g = efidrm_gem_lookup(sc, d->handle);
	mtx_unlock(&sc->gem_lock);
	if (g == NULL)
		return (ENOENT);

	/* Drop the handle's reference; fbs keep theirs (gem-design.md). */
	efidrm_gem_unref(sc, g);
	return (0);
}

/*
 * d_mmap: called by the device pager once per page fault with the exact
 * page offset (docs/gem-design.md).  cookie = handle << 32.
 */
int
efidrm_gem_mmap(struct cdev *dev, vm_ooffset_t offset, vm_paddr_t *paddr,
    int prot, vm_memattr_t *memattr)
{
	struct efidrm_softc *sc = dev->si_drv1;
	struct efidrm_gem *g;
	uint64_t off;
	int error = 0;

	mtx_lock(&sc->gem_lock);
	g = efidrm_gem_lookup(sc, offset >> 32);
	off = offset & 0xffffffffULL;
	if (g == NULL || off >= g->size)
		error = EINVAL;
	else {
		*paddr = g->pa + off;
		*memattr = VM_MEMATTR_DEFAULT;	/* shadow is cacheable RAM */
	}
	mtx_unlock(&sc->gem_lock);
	return (error);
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
	    "efidrm PRIME handle %u", p->gem->handle);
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
efidrm_prime_handle_to_fd(struct efidrm_softc *sc,
    struct drm_prime_handle *args, struct thread *td)
{
	struct efidrm_prime *p;
	struct file *fp;
	int error;

	if ((args->flags & ~(O_CLOEXEC | O_RDWR)) != 0)
		return (EINVAL);
	p = malloc(sizeof(*p), M_DEVBUF, M_WAITOK);
	p->sc = sc;
	mtx_lock(&sc->gem_lock);
	p->gem = efidrm_gem_lookup(sc, args->handle);
	if (p->gem != NULL)
		efidrm_gem_ref(p->gem);
	mtx_unlock(&sc->gem_lock);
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
efidrm_prime_fd_to_handle(struct efidrm_softc *sc,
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
	mtx_lock(&sc->gem_lock);
	efidrm_gem_ref(p->gem);	/* paired by GEM_CLOSE */
	args->handle = p->gem->handle;
	mtx_unlock(&sc->gem_lock);
	fdrop(fp, td);
	return (0);
}

int
efidrm_gem_ioctl(struct efidrm_softc *sc, u_long cmd, caddr_t data,
    struct thread *td)
{

	switch (cmd) {
	case DRM_IOCTL_MODE_CREATE_DUMB:
		return (efidrm_gem_create(sc, data));
	case DRM_IOCTL_MODE_MAP_DUMB:
		return (efidrm_gem_map(sc, data));
	case DRM_IOCTL_MODE_DESTROY_DUMB:
		return (efidrm_gem_destroy(sc, data));
	case DRM_IOCTL_GEM_CLOSE: {
		struct drm_gem_close *c = (struct drm_gem_close *)data;
		struct drm_mode_destroy_dumb d = { .handle = c->handle };

		return (efidrm_gem_destroy(sc, (caddr_t)&d));
	}
	case DRM_IOCTL_PRIME_HANDLE_TO_FD:
		return (efidrm_prime_handle_to_fd(sc,
		    (struct drm_prime_handle *)data, td));
	case DRM_IOCTL_PRIME_FD_TO_HANDLE:
		return (efidrm_prime_fd_to_handle(sc,
		    (struct drm_prime_handle *)data, td));
	default:
		return (ENOTTY);
	}
}

void
efidrm_gem_unload(struct efidrm_softc *sc)
{
	struct efidrm_gem *g;

	/* The module is going away: free everything left, refs be damned
	 * (the cdev is already dead, so no new users can appear). */
	while ((g = LIST_FIRST(&sc->gems)) != NULL) {
		LIST_REMOVE(g, link);
		contigfree(g->va, g->size, M_DEVBUF);
		free(g, M_DEVBUF);
	}
}
