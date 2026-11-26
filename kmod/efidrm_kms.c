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
 * mode built from the EFI framebuffer's geometry.  The only property is
 * the connector's legacy DPMS (stored, not yet acted on: there is no
 * scanout control before step 2).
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
#include <sys/mutex.h>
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

	res->count_fbs = 0;	/* framebuffers arrive with step 2 */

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
	c->fb_id = 0;		/* nothing scanned out before step 2 */
	c->x = 0;
	c->y = 0;
	c->gamma_size = 0;	/* SETGAMMA is never called */
	c->mode_valid = 1;
	c->mode = sc->mode;
	return (0);
}

static int
efidrm_kms_getplaneresources(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_plane_res *r = (struct drm_mode_get_plane_res *)data;
	uint32_t id = EFIDRM_PLANE_ID;

	return (copy_u32s(r->plane_id_ptr, &r->count_planes, &id, 1));
}

static int
efidrm_kms_getplane(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_plane *p = (struct drm_mode_get_plane *)data;

	if (p->plane_id != EFIDRM_PLANE_ID)
		return (ENOENT);

	p->crtc_id = EFIDRM_CRTC_ID;
	p->fb_id = 0;
	p->possible_crtcs = 1;
	p->gamma_size = 0;
	return (copy_u32s(p->format_type_ptr, &p->count_format_types,
	    efidrm_plane_formats, nitems(efidrm_plane_formats)));
}

static int
efidrm_kms_getproperty(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_mode_get_property *p = (struct drm_mode_get_property *)data;
	uint32_t ncopy;
	int error;

	if (p->prop_id != EFIDRM_PROP_DPMS)
		return (ENOENT);

	p->flags = DRM_MODE_PROP_ENUM;
	strlcpy(p->name, "DPMS", sizeof(p->name));
	p->count_values = 0;

	ncopy = MIN(p->count_enum_blobs, nitems(efidrm_dpms_enums));
	if (ncopy != 0 && p->enum_blob_ptr != 0) {
		error = copyout(efidrm_dpms_enums,
		    (void *)(uintptr_t)p->enum_blob_ptr,
		    ncopy * sizeof(efidrm_dpms_enums[0]));
		if (error != 0)
			return (error);
	}
	p->count_enum_blobs = nitems(efidrm_dpms_enums);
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

	mtx_lock(&sc->lock);
	sc->dpms = value;
	mtx_unlock(&sc->lock);
	/* Stored only: blanking the picture is a step-2 concern. */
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
	uint32_t id;
	uint64_t val;
	int error;

	switch (o->obj_type) {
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
		o->count_props = 0;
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

int
efidrm_kms_ioctl(struct efidrm_softc *sc, u_long cmd, caddr_t data)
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
		return (efidrm_kms_getplaneresources(sc, data));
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
	default:
		return (ENOTTY);
	}
}
