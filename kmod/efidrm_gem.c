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
#include <sys/uio.h>
#include <sys/mutex.h>
#include <sys/malloc.h>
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

int
efidrm_gem_ioctl(struct efidrm_softc *sc, u_long cmd, caddr_t data)
{

	switch (cmd) {
	case DRM_IOCTL_MODE_CREATE_DUMB:
		return (efidrm_gem_create(sc, data));
	case DRM_IOCTL_MODE_MAP_DUMB:
		return (efidrm_gem_map(sc, data));
	case DRM_IOCTL_MODE_DESTROY_DUMB:
		return (efidrm_gem_destroy(sc, data));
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
