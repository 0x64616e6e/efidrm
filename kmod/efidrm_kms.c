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
 * efidrm_kms.c — step 1: the mode objects and the read-only KMS ioctls.
 *
 * One connector, one encoder, one CRTC, one primary plane, one fixed
 * mode built from the EFI framebuffer's geometry.  The connector has a
 * mutable legacy DPMS property; the primary plane has an immutable type
 * property.  Scanout, dumb buffers and page flips are implemented below.
 *
 * Array returns follow the DRM two-call convention: the caller sets the
 * count to its array's capacity and the kernel copies min(count, n)
 * entries and sets count to n; a first call with count 0 and a NULL
 * pointer learns n.  The id arrays live at userspace addresses inside
 * the (kernel) argument struct, so they are copyout'd like the strings
 * in efidrm_ioctl.c; a bad pointer fails the ioctl with EFAULT.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/malloc.h>
#include <sys/libkern.h>

#include "efidrm.h"

/* The plane's formats: what ADDFB2 will accept in step 2. */
static const uint32_t efidrm_plane_formats[] = {
	DRM_FORMAT_XRGB8888,
	DRM_FORMAT_ARGB8888,
};

/* The DPMS property's enum entries. */
static const struct drm_mode_property_enum efidrm_dpms_enums[] = {
	{ DRM_MODE_DPMS_ON,	 "On" },
	{ DRM_MODE_DPMS_STANDBY, "Standby" },
	{ DRM_MODE_DPMS_SUSPEND, "Suspend" },
	{ DRM_MODE_DPMS_OFF,	 "Off" },
};

static const struct drm_mode_property_enum efidrm_plane_type_enums[] = {
	{ DRM_PLANE_TYPE_OVERLAY,	"Overlay" },
	{ DRM_PLANE_TYPE_PRIMARY,	"Primary" },
	{ DRM_PLANE_TYPE_CURSOR,	"Cursor" },
};

/* Build the one fixed mode and its derived state from the EFI fb. */
void
efidrm_kms_init(struct efidrm_softc *sc)
{
	struct drm_mode_modeinfo *m = &sc->mode;
	uint32_t w = sc->fb.width, h = sc->fb.height;
	uint32_t depth, bpp;

	/* Nominal timings: nothing here is real hardware, but the fields
	 * must be plausible (wlroots computes refresh from them). */
	m->hdisplay = w;
	m->hsync_start = w + 8;
	m->hsync_end = w + 16;
	m->htotal = w + 24;
	m->hskew = 0;
	m->vdisplay = h;
	m->vsync_start = h + 2;
	m->vsync_end = h + 5;
	m->vtotal = h + 8;
	m->vscan = 0;
	m->vrefresh = 60;
	m->clock = m->htotal * m->vtotal * 60 / 1000;	/* kHz */
	m->flags = 0;
	m->type = DRM_MODE_TYPE_DRIVER | DRM_MODE_TYPE_PREFERRED;
	snprintf(m->name, sizeof(m->name), "%ux%u", w, h);

	depth = fls(sc->fb.mask_red | sc->fb.mask_green | sc->fb.mask_blue |
	    sc->fb.mask_reserved);
	bpp = roundup2(depth, 8);
	sc->fb_bpp = bpp;
	if (bpp == 32 && sc->fb.mask_red == 0xff0000)
		sc->fourcc = DRM_FORMAT_XRGB8888;
	else if (bpp == 32 && sc->fb.mask_red == 0x0000ff)
		sc->fourcc = DRM_FORMAT_XBGR8888;
	else if (bpp == 16 && sc->fb.mask_red == 0xf800)
		sc->fourcc = DRM_FORMAT_RGB565;
	else {
		printf("efidrm: unusual masks r=%#x g=%#x b=%#x, assuming XRGB8888\n",
		    sc->fb.mask_red, sc->fb.mask_green, sc->fb.mask_blue);
		sc->fourcc = DRM_FORMAT_XRGB8888;
	}

	/* No physical size in the hand-over: assume 96 dpi (simpledrm's
	 * rule), so Scale auto has something sane to read. */
	sc->mm_width = w * 254 / 960;
	sc->mm_height = h * 254 / 960;

	sc->dpms = DRM_MODE_DPMS_ON;
}

static int
copy_u32s(uint64_t uptr, uint32_t *count, const uint32_t *vals, uint32_t n)
{
	uint32_t ncopy = MIN(*count, n);
	int error = 0;

	if (ncopy != 0 && uptr != 0)
		error = copyout(vals, (void *)(uintptr_t)uptr,
		    ncopy * sizeof(uint32_t));
	*count = n;
	return (error);
}

static int
copy_u64s(uint64_t uptr, uint32_t *count, const uint64_t *vals, uint32_t n)
{
	uint32_t ncopy = MIN(*count, n);
	int error = 0;

	if (ncopy != 0 && uptr != 0)
		error = copyout(vals, (void *)(uintptr_t)uptr,
		    ncopy * sizeof(uint64_t));
	*count = n;
	return (error);
}

static int
efidrm_kms_getresources(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_card_res *res = (struct drm_mode_card_res *)data;
	uint32_t id;
	int error;

	res->count_fbs = 0;	/* no boot framebuffer object */

	id = EFIDRM_CRTC_ID;
	if ((error = copy_u32s(res->crtc_id_ptr, &res->count_crtcs, &id, 1)) != 0)
		return (error);
	id = EFIDRM_CONNECTOR_ID;
	if ((error = copy_u32s(res->connector_id_ptr, &res->count_connectors,
	    &id, 1)) != 0)
		return (error);
	id = EFIDRM_ENCODER_ID;
	if ((error = copy_u32s(res->encoder_id_ptr, &res->count_encoders,
	    &id, 1)) != 0)
		return (error);

	res->min_width = sc->fb.width;
	res->max_width = sc->fb.width;
	res->min_height = sc->fb.height;
	res->max_height = sc->fb.height;
	return (0);
}

static int
efidrm_kms_getconnector(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_connector *c = (struct drm_mode_get_connector *)data;
	uint32_t id, ncopy;
	uint64_t val64;
	int error;

	if (c->connector_id != EFIDRM_CONNECTOR_ID)
		return (ENOENT);

	ncopy = MIN(c->count_modes, 1);
	if (ncopy != 0 && c->modes_ptr != 0) {
		error = copyout(&sc->mode, (void *)(uintptr_t)c->modes_ptr,
		    sizeof(sc->mode));
		if (error != 0)
			return (error);
	}
	c->count_modes = 1;

	id = EFIDRM_PROP_DPMS;
	if ((error = copy_u32s(c->props_ptr, &c->count_props, &id, 1)) != 0)
		return (error);
	val64 = sc->dpms;
	if ((error = copy_u64s(c->prop_values_ptr, &c->count_props, &val64,
	    1)) != 0)
		return (error);

	id = EFIDRM_ENCODER_ID;
	if ((error = copy_u32s(c->encoders_ptr, &c->count_encoders, &id, 1)) != 0)
		return (error);

	c->encoder_id = EFIDRM_ENCODER_ID;
	c->connector_type = DRM_MODE_CONNECTOR_Unknown;
	c->connector_type_id = 1;
	c->connection = DRM_MODE_CONNECTED;
	c->mm_width = sc->mm_width;
	c->mm_height = sc->mm_height;
	c->subpixel = DRM_MODE_SUBPIXEL_UNKNOWN;
	c->pad = 0;
	return (0);
}

static int
efidrm_kms_getencoder(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_encoder *e = (struct drm_mode_get_encoder *)data;

	if (e->encoder_id != EFIDRM_ENCODER_ID)
		return (ENOENT);

	e->encoder_type = DRM_MODE_ENCODER_NONE;
	e->crtc_id = EFIDRM_CRTC_ID;
	e->possible_crtcs = 1;
	e->possible_clones = 0;
	return (0);
}

static int
efidrm_kms_getcrtc(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_crtc *c = (struct drm_mode_crtc *)data;

	if (c->crtc_id != EFIDRM_CRTC_ID)
		return (ENOENT);

	c->count_connectors = 1;
	mtx_lock(&sc->gem_lock);
	c->fb_id = sc->cur_fb != NULL ? sc->cur_fb->fb_id : 0;
	mtx_unlock(&sc->gem_lock);
	c->x = 0;
	c->y = 0;
	c->gamma_size = 0;	/* no gamma hardware; SETGAMMA is unsupported */
	c->mode_valid = 1;
	c->mode = sc->mode;
	return (0);
}

static int
efidrm_kms_getplaneresources(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_mode_get_plane_res *r = (struct drm_mode_get_plane_res *)data;
	uint32_t id = EFIDRM_PLANE_ID;
	bool universal;

	/* Without UNIVERSAL_PLANES a client is shown overlay planes only,
	 * and there are none: the one plane is the primary. */
	mtx_lock(&sc->lock);
	universal = ef->universal_planes;
	mtx_unlock(&sc->lock);
	return (copy_u32s(r->plane_id_ptr, &r->count_planes, &id,
	    universal ? 1 : 0));
}

static int
efidrm_kms_getplane(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_plane *p = (struct drm_mode_get_plane *)data;

	if (p->plane_id != EFIDRM_PLANE_ID)
		return (ENOENT);

	p->crtc_id = EFIDRM_CRTC_ID;
	mtx_lock(&sc->gem_lock);
	p->fb_id = sc->cur_fb != NULL ? sc->cur_fb->fb_id : 0;
	mtx_unlock(&sc->gem_lock);
	p->possible_crtcs = 1;
	p->gamma_size = 0;
	return (copy_u32s(p->format_type_ptr, &p->count_format_types,
	    efidrm_plane_formats, nitems(efidrm_plane_formats)));
}

static int
efidrm_kms_getproperty(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_property *p = (struct drm_mode_get_property *)data;
	const struct drm_mode_property_enum *enums;
	uint32_t ncopy, nenums;
	int error;

	switch (p->prop_id) {
	case EFIDRM_PROP_DPMS:
		p->flags = DRM_MODE_PROP_ENUM;
		strlcpy(p->name, "DPMS", sizeof(p->name));
		enums = efidrm_dpms_enums;
		nenums = nitems(efidrm_dpms_enums);
		break;
	case EFIDRM_PROP_PLANE_TYPE:
		p->flags = DRM_MODE_PROP_ENUM | DRM_MODE_PROP_IMMUTABLE;
		strlcpy(p->name, "type", sizeof(p->name));
		enums = efidrm_plane_type_enums;
		nenums = nitems(efidrm_plane_type_enums);
		break;
	default:
		return (ENOENT);
	}
	p->count_values = 0;

	ncopy = MIN(p->count_enum_blobs, nenums);
	if (ncopy != 0 && p->enum_blob_ptr != 0) {
		error = copyout(enums, (void *)(uintptr_t)p->enum_blob_ptr,
		    ncopy * sizeof(*enums));
		if (error != 0)
			return (error);
	}
	p->count_enum_blobs = nenums;
	return (0);
}

static int
efidrm_kms_set_dpms(struct efidrm_softc *sc, uint32_t connector_id,
    uint32_t prop_id, uint64_t value)
{

	if (connector_id != EFIDRM_CONNECTOR_ID || prop_id != EFIDRM_PROP_DPMS)
		return (ENOENT);
	if (value > DRM_MODE_DPMS_OFF)
		return (EINVAL);

	mtx_lock(&sc->gem_lock);
	sc->dpms = value;
	/* OFF blanks the scanout; ON repaints the current fb. */
	efidrm_scanout(sc, sc->cur_fb);
	mtx_unlock(&sc->gem_lock);
	return (0);
}

static int
efidrm_kms_setproperty(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_connector_set_property *s =
	    (struct drm_mode_connector_set_property *)data;

	return (efidrm_kms_set_dpms(sc, s->connector_id, s->prop_id, s->value));
}

static int
efidrm_kms_obj_getproperties(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_obj_get_properties *o =
	    (struct drm_mode_obj_get_properties *)data;
	uint32_t id, type;
	uint64_t val;
	int error;

	type = o->obj_type;
	if (type == DRM_MODE_OBJECT_ANY) {
		switch (o->obj_id) {
		case EFIDRM_CONNECTOR_ID:
			type = DRM_MODE_OBJECT_CONNECTOR;
			break;
		case EFIDRM_ENCODER_ID:
			type = DRM_MODE_OBJECT_ENCODER;
			break;
		case EFIDRM_CRTC_ID:
			type = DRM_MODE_OBJECT_CRTC;
			break;
		case EFIDRM_PLANE_ID:
			type = DRM_MODE_OBJECT_PLANE;
			break;
		default:
			return (ENOENT);
		}
	}

	switch (type) {
	case DRM_MODE_OBJECT_CONNECTOR:
		if (o->obj_id != EFIDRM_CONNECTOR_ID)
			return (ENOENT);
		id = EFIDRM_PROP_DPMS;
		if ((error = copy_u32s(o->props_ptr, &o->count_props, &id,
		    1)) != 0)
			return (error);
		val = sc->dpms;
		if ((error = copy_u64s(o->prop_values_ptr, &o->count_props,
		    &val, 1)) != 0)
			return (error);
		return (0);
	case DRM_MODE_OBJECT_CRTC:
		if (o->obj_id != EFIDRM_CRTC_ID)
			return (ENOENT);
		o->count_props = 0;
		return (0);
	case DRM_MODE_OBJECT_PLANE:
		if (o->obj_id != EFIDRM_PLANE_ID)
			return (ENOENT);
		id = EFIDRM_PROP_PLANE_TYPE;
		if ((error = copy_u32s(o->props_ptr, &o->count_props, &id,
		    1)) != 0)
			return (error);
		val = DRM_PLANE_TYPE_PRIMARY;
		if ((error = copy_u64s(o->prop_values_ptr, &o->count_props,
		    &val, 1)) != 0)
			return (error);
		return (0);
	case DRM_MODE_OBJECT_ENCODER:
		if (o->obj_id != EFIDRM_ENCODER_ID)
			return (ENOENT);
		o->count_props = 0;
		return (0);
	default:
		return (ENOENT);
	}
}

static int
efidrm_kms_obj_setproperty(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_obj_set_property *s =
	    (struct drm_mode_obj_set_property *)data;

	if (s->obj_type != DRM_MODE_OBJECT_CONNECTOR)
		return (ENOENT);
	return (efidrm_kms_set_dpms(sc, s->obj_id, s->prop_id, s->value));
}

/* ------------------------------------------------------------------ */
/* Framebuffers and scanout (step 2; design: docs/gem-design.md)       */
/* ------------------------------------------------------------------ */

static struct efidrm_fb_obj *
efidrm_fb_lookup(struct efidrm_softc *sc, uint32_t fb_id)
{
	struct efidrm_fb_obj *f;

	LIST_FOREACH(f, &sc->fbs, link) {
		if (f->fb_id == fb_id)
			return (f);
	}
	return (NULL);
}

/* Copy a framebuffer to the real display (or blank it).  Called with
 * gem_lock held (step-2 simplification: one lock for buffers, fbs and
 * the current scanout; the copy is short at these sizes). */
void
efidrm_scanout(struct efidrm_softc *sc, struct efidrm_fb_obj *fb)
{
	uint8_t *dst = sc->fb_va;
	uint32_t real_row, rows, n, y;

	if (dst == NULL)
		return;
	if (fb == NULL || sc->dpms != DRM_MODE_DPMS_ON) {
		memset(dst, 0, sc->fb.size);
		return;
	}

	real_row = sc->fb.stride * (sc->fb_bpp / 8);
	rows = MIN(fb->height, sc->fb.height);
	if (fb->pitch == real_row && rows == sc->fb.height) {
		memcpy(dst, fb->gem->va, (uint64_t)real_row * rows);
		return;
	}
	n = MIN(fb->pitch, real_row);
	for (y = 0; y < rows; y++)
		memcpy(dst + (uint64_t)y * real_row,
		    (uint8_t *)fb->gem->va + (uint64_t)y * fb->pitch, n);
}

static int
efidrm_fb_create(struct efidrm_softc *sc, struct efidrm_file *ef,
    uint32_t handle, uint32_t width, uint32_t height, uint32_t pitch,
    uint32_t format, uint32_t bpp, uint32_t depth, uint32_t *fb_id_out)
{
	struct efidrm_gem *g;
	struct efidrm_fb_obj *f;

	g = efidrm_gem_get(sc, ef, handle);	/* the fb's reference */
	if (g == NULL)
		return (ENOENT);

	if (width == 0 || height == 0 || width > g->width ||
	    height > g->height || pitch != g->pitch || bpp != g->bpp) {
		efidrm_gem_unref(sc, g);
		return (EINVAL);
	}

	f = malloc(sizeof(*f), M_DEVBUF, M_WAITOK | M_ZERO);
	f->width = width;
	f->height = height;
	f->pitch = pitch;
	f->format = format;
	f->bpp = bpp;
	f->depth = depth;
	f->gem = g;
	f->owner = ef;

	mtx_lock(&sc->gem_lock);
	f->fb_id = sc->next_fb_id++;
	LIST_INSERT_HEAD(&sc->fbs, f, link);
	mtx_unlock(&sc->gem_lock);

	*fb_id_out = f->fb_id;
	return (0);
}

static int
efidrm_kms_addfb(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_mode_fb_cmd *c = (struct drm_mode_fb_cmd *)data;
	uint32_t format;

	/* Legacy ADDFB has no fourcc: derive it from bpp/depth. */
	if (c->bpp == 32 && (c->depth == 24 || c->depth == 32))
		format = DRM_FORMAT_XRGB8888;
	else if (c->bpp == 16 && c->depth == 16)
		format = DRM_FORMAT_RGB565;
	else
		return (EINVAL);

	return (efidrm_fb_create(sc, ef, c->handle, c->width, c->height,
	    c->pitch, format, c->bpp, c->depth, &c->fb_id));
}

static int
efidrm_kms_addfb2(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_mode_fb_cmd2 *c = (struct drm_mode_fb_cmd2 *)data;
	uint32_t format = c->pixel_format;
	uint32_t bpp, depth;
	uint32_t i;

	if (c->flags != 0)	/* no INTERLACED, no MODIFIERS */
		return (EINVAL);
	for (i = 1; i < 4; i++) {
		if (c->handles[i] != 0 || c->offsets[i] != 0)
			return (EINVAL);
	}
	if (c->offsets[0] != 0)
		return (EINVAL);

	switch (format) {
	case DRM_FORMAT_XRGB8888:
		bpp = 32;
		depth = 24;
		break;
	case DRM_FORMAT_ARGB8888:
		bpp = 32;
		depth = 32;
		break;
	case DRM_FORMAT_RGB565:
		bpp = 16;
		depth = 16;
		break;
	default:
		return (EINVAL);
	}

	return (efidrm_fb_create(sc, ef, c->handles[0], c->width, c->height,
	    c->pitches[0], format, bpp, depth, &c->fb_id));
}

/* Unlink a framebuffer and drop its references.  Called with gem_lock
 * held; returns with it released (freeing a buffer may sleep). */
static void
efidrm_fb_destroy_unlock(struct efidrm_softc *sc, struct efidrm_fb_obj *f)
{
	bool was_cur = false;

	mtx_assert(&sc->gem_lock, MA_OWNED);
	LIST_REMOVE(f, link);
	if (sc->cur_fb == f) {
		sc->cur_fb = NULL;	/* the picture stays */
		was_cur = true;
	}
	mtx_unlock(&sc->gem_lock);

	efidrm_gem_unref(sc, f->gem);		/* the fb's reference */
	if (was_cur)
		efidrm_gem_unref(sc, f->gem);	/* cur_fb's reference */
	free(f, M_DEVBUF);
}

static int
efidrm_kms_rmfb(struct efidrm_softc *sc, struct efidrm_file *ef, caddr_t data)
{
	uint32_t fb_id = *(uint32_t *)data;
	struct efidrm_fb_obj *f;

	mtx_lock(&sc->gem_lock);
	f = efidrm_fb_lookup(sc, fb_id);
	/* Only the open that created a framebuffer may remove it. */
	if (f == NULL || f->owner != ef) {
		mtx_unlock(&sc->gem_lock);
		return (ENOENT);
	}
	efidrm_fb_destroy_unlock(sc, f);
	return (0);
}

/* The open is going away: remove every framebuffer it created. */
void
efidrm_kms_file_close(struct efidrm_softc *sc, struct efidrm_file *ef)
{
	struct efidrm_fb_obj *f;

	for (;;) {
		mtx_lock(&sc->gem_lock);
		LIST_FOREACH(f, &sc->fbs, link) {
			if (f->owner == ef)
				break;
		}
		if (f == NULL) {
			mtx_unlock(&sc->gem_lock);
			return;
		}
		efidrm_fb_destroy_unlock(sc, f);
	}
}

static int
efidrm_kms_getfb(struct efidrm_softc *sc, struct efidrm_file *ef, caddr_t data)
{
	struct drm_mode_fb_cmd *c = (struct drm_mode_fb_cmd *)data;
	struct efidrm_fb_obj *f;
	int error = 0;

	mtx_lock(&sc->gem_lock);
	f = efidrm_fb_lookup(sc, c->fb_id);
	if (f == NULL)
		error = ENOENT;
	else {
		c->width = f->width;
		c->height = f->height;
		c->pitch = f->pitch;
		c->bpp = f->bpp;
		c->depth = f->depth;
		/* The caller's own name for the buffer, or 0 if it has
		 * none: handles are per open and are not minted here. */
		c->handle = efidrm_gem_handle_locked(sc, ef, f->gem);
	}
	mtx_unlock(&sc->gem_lock);
	return (error);
}

static int
efidrm_kms_setcrtc(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_crtc *c = (struct drm_mode_crtc *)data;
	struct efidrm_fb_obj *f = NULL, *old;

	if (c->crtc_id != EFIDRM_CRTC_ID)
		return (ENOENT);
	if (c->mode_valid &&
	    (c->mode.hdisplay != sc->mode.hdisplay ||
	    c->mode.vdisplay != sc->mode.vdisplay))
		return (EINVAL);

	mtx_lock(&sc->gem_lock);
	if (c->fb_id != 0) {
		f = efidrm_fb_lookup(sc, c->fb_id);
		if (f == NULL) {
			mtx_unlock(&sc->gem_lock);
			return (ENOENT);
		}
		if (f->width < sc->mode.hdisplay ||
		    f->height < sc->mode.vdisplay) {
			mtx_unlock(&sc->gem_lock);
			return (EINVAL);
		}
		efidrm_gem_ref(f->gem);
	}
	old = sc->cur_fb;
	sc->cur_fb = f;
	efidrm_scanout(sc, f);
	mtx_unlock(&sc->gem_lock);

	/* Drop the previous cur_fb's gem reference.  The old fb object
	 * itself stays in the table (until RMFB); only its extra
	 * scanout reference goes away. */
	if (old != NULL)
		efidrm_gem_unref(sc, old->gem);
	return (0);
}

static int
efidrm_kms_setcursor(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_cursor *c = (struct drm_mode_cursor *)data;

	if (c->crtc_id != EFIDRM_CRTC_ID)
		return (ENOENT);
	if (c->handle == 0)
		return (0);	/* hiding an already software cursor is a no-op */
	return (EOPNOTSUPP);
}

/* ------------------------------------------------------------------ */
/* Page flips and vblank (step 3; semantics: docs/flip-events.md)      */
/* ------------------------------------------------------------------ */

static int
efidrm_kms_page_flip(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_mode_crtc_page_flip *f =
	    (struct drm_mode_crtc_page_flip *)data;
	struct efidrm_fb_obj *fb, *old;
	struct efidrm_event *ev = NULL;
	int error;

	if (f->crtc_id != EFIDRM_CRTC_ID)
		return (ENOENT);
	if (f->reserved != 0)
		return (EINVAL);
	if (f->flags & DRM_MODE_PAGE_FLIP_ASYNC)
		return (EINVAL);	/* cap ASYNC_PAGE_FLIP is 0 */
	if (f->flags & ~DRM_MODE_PAGE_FLIP_EVENT)
		return (EINVAL);

	/* Room for the completion event first: a client that does not read
	 * its events gets ENOMEM and the screen is left alone. */
	if (f->flags & DRM_MODE_PAGE_FLIP_EVENT) {
		error = efidrm_event_reserve(sc, ef, &ev);
		if (error != 0)
			return (error);
	}

	/*
	 * Completion is synchronous (the copy below), so a flip is never
	 * pending when the next one arrives and EBUSY cannot trigger —
	 * the same shape as simpledrm/vkms.  The event is queued before
	 * the ioctl returns; userspace reads it on its next poll.
	 */
	mtx_lock(&sc->gem_lock);
	fb = efidrm_fb_lookup(sc, f->fb_id);
	if (fb == NULL)
		error = ENOENT;
	else if (fb->width < sc->mode.hdisplay ||
	    fb->height < sc->mode.vdisplay)
		error = EINVAL;
	else
		error = 0;
	if (error != 0) {
		mtx_unlock(&sc->gem_lock);
		if (ev != NULL)
			efidrm_event_cancel(sc, ef, ev);
		return (error);
	}
	efidrm_gem_ref(fb->gem);
	old = sc->cur_fb;
	sc->cur_fb = fb;
	efidrm_scanout(sc, fb);
	mtx_unlock(&sc->gem_lock);

	if (old != NULL)
		efidrm_gem_unref(sc, old->gem);

	if (ev != NULL)
		efidrm_event_send(sc, ef, ev, DRM_EVENT_FLIP_COMPLETE,
		    f->user_data);
	return (0);
}

static int
efidrm_kms_wait_vblank(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	union drm_wait_vblank *v = (union drm_wait_vblank *)data;
	struct efidrm_event *ev;
	struct timespec ts;
	int error;

	if (v->request.type & _DRM_VBLANK_SIGNAL)
		return (EOPNOTSUPP);

	if (v->request.type & _DRM_VBLANK_EVENT) {
		error = efidrm_event_reserve(sc, ef, &ev);
		if (error != 0)
			return (error);
		efidrm_event_send(sc, ef, ev, DRM_EVENT_VBLANK,
		    v->request.signal);
		return (0);
	}

	/* No real vblank to wait for: reply at once with the current
	 * fake counter and a monotonic timestamp (flip-events.md). */
	nanouptime(&ts);
	mtx_lock(&sc->lock);
	v->reply.sequence = sc->vblank_seq;
	mtx_unlock(&sc->lock);
	v->reply.type = v->request.type;
	v->reply.tval_sec = ts.tv_sec;
	v->reply.tval_usec = ts.tv_nsec / 1000;
	return (0);
}

/* ------------------------------------------------------------------ */
/* Dispatch (at the end, after all definitions)                        */
/* ------------------------------------------------------------------ */

int
efidrm_kms_ioctl(struct efidrm_softc *sc, struct efidrm_file *ef, u_long cmd,
    caddr_t data)
{

	if (!sc->fb_valid)
		return (ENODEV);

	switch (cmd) {
	case DRM_IOCTL_MODE_GETRESOURCES:
		return (efidrm_kms_getresources(sc, data));
	case DRM_IOCTL_MODE_GETCONNECTOR:
		return (efidrm_kms_getconnector(sc, data));
	case DRM_IOCTL_MODE_GETENCODER:
		return (efidrm_kms_getencoder(sc, data));
	case DRM_IOCTL_MODE_GETCRTC:
		return (efidrm_kms_getcrtc(sc, data));
	case DRM_IOCTL_MODE_GETPLANERESOURCES:
		return (efidrm_kms_getplaneresources(sc, ef, data));
	case DRM_IOCTL_MODE_GETPLANE:
		return (efidrm_kms_getplane(sc, data));
	case DRM_IOCTL_MODE_GETPROPERTY:
		return (efidrm_kms_getproperty(sc, data));
	case DRM_IOCTL_MODE_SETPROPERTY:
		return (efidrm_kms_setproperty(sc, data));
	case DRM_IOCTL_MODE_OBJ_GETPROPERTIES:
		return (efidrm_kms_obj_getproperties(sc, data));
	case DRM_IOCTL_MODE_OBJ_SETPROPERTY:
		return (efidrm_kms_obj_setproperty(sc, data));
	case DRM_IOCTL_MODE_ADDFB:
		return (efidrm_kms_addfb(sc, ef, data));
	case DRM_IOCTL_MODE_ADDFB2:
		return (efidrm_kms_addfb2(sc, ef, data));
	case DRM_IOCTL_MODE_RMFB:
		return (efidrm_kms_rmfb(sc, ef, data));
	case DRM_IOCTL_MODE_GETFB:
		return (efidrm_kms_getfb(sc, ef, data));
	case DRM_IOCTL_MODE_SETCRTC:
		return (efidrm_kms_setcrtc(sc, data));
	case DRM_IOCTL_MODE_SETCURSOR:
		return (efidrm_kms_setcursor(sc, data));
	case DRM_IOCTL_MODE_CLOSEFB:
		return (efidrm_kms_rmfb(sc, ef, data));
	case DRM_IOCTL_MODE_PAGE_FLIP:
		return (efidrm_kms_page_flip(sc, ef, data));
	case DRM_IOCTL_WAIT_VBLANK:
		return (efidrm_kms_wait_vblank(sc, ef, data));
	default:
		return (ENOTTY);
	}
}
