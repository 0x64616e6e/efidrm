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
 * efidrm_ioctl.c — the ioctl dispatch.
 *
 * Step 0 implements the identity surface: VERSION, GET_UNIQUE, GET_CAP,
 * SET_CLIENT_CAP, SET_MASTER/DROP_MASTER.  Everything else returns
 * ENOTTY (the DRM convention for "not implemented"; libdrm maps it to
 * "unsupported" cleanly) and is logged once per command, so a probing
 * userspace (wlroots) tells us what to build next.
 *
 * Error conventions, matching the DRM core's:
 *   ENOTTY  ioctl not implemented (or unknown command number)
 *   EINVAL  implemented, but the argument/capability is not supported
 *   EOPNOTSUPP  the feature is known and deliberately refused (ATOMIC)
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/mutex.h>

#include "efidrm.h"

#define	EFIDRM_NAME	"efidrm"
#define	EFIDRM_DATE	"20261126"
#define	EFIDRM_DESC	"EFI framebuffer KMS driver"
#define	EFIDRM_UNIQUE	"platform:efidrm0"

/* Copy a string to a userspace buffer, DRM-style (see drm_copy_field):
 * at most *len bytes, no NUL added unless it fits; *len is always set
 * to the string's real length so the caller can retry bigger. */
static int
efidrm_copy_field(char *ubuf, size_t *ulen, const char *value)
{
	size_t len = strlen(value);

	if (len > *ulen)
		len = *ulen;
	*ulen = strlen(value);
	if (len != 0 && ubuf != NULL)
		return (copyout(value, ubuf, len));
	return (0);
}

static int
efidrm_ioctl_version(caddr_t data)
{
	struct drm_version v;
	int error;

	error = copyin(data, &v, sizeof(v));
	if (error != 0)
		return (error);

	v.version_major = 1;
	v.version_minor = 0;
	v.version_patchlevel = 0;

	error = efidrm_copy_field(v.name, &v.name_len, EFIDRM_NAME);
	if (error == 0)
		error = efidrm_copy_field(v.date, &v.date_len, EFIDRM_DATE);
	if (error == 0)
		error = efidrm_copy_field(v.desc, &v.desc_len, EFIDRM_DESC);
	if (error != 0)
		return (error);

	return (copyout(&v, data, sizeof(v)));
}

static int
efidrm_ioctl_get_unique(caddr_t data)
{
	struct drm_unique u;
	int error;

	error = copyin(data, &u, sizeof(u));
	if (error != 0)
		return (error);

	error = efidrm_copy_field(u.unique, &u.unique_len, EFIDRM_UNIQUE);
	if (error != 0)
		return (error);

	return (copyout(&u, data, sizeof(u)));
}

static int
efidrm_ioctl_get_cap(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_get_cap cap;
	int error;

	error = copyin(data, &cap, sizeof(cap));
	if (error != 0)
		return (error);

	switch (cap.capability) {
	case DRM_CAP_DUMB_BUFFER:
		cap.value = 1;
		break;
	case DRM_CAP_DUMB_PREFERRED_DEPTH:
		cap.value = 24;
		break;
	case DRM_CAP_DUMB_PREFER_SHADOW:
		cap.value = 1;
		break;
	case DRM_CAP_TIMESTAMP_MONOTONIC:
		cap.value = 1;	/* events carry nanouptime() timestamps */
		break;
	case DRM_CAP_CRTC_IN_VBLANK_EVENT:
		cap.value = 1;	/* events carry the CRTC index */
		break;
	case DRM_CAP_PRIME:
	case DRM_CAP_ASYNC_PAGE_FLIP:
	case DRM_CAP_CURSOR_WIDTH:
	case DRM_CAP_CURSOR_HEIGHT:
	case DRM_CAP_ADDFB2_MODIFIERS:
	case DRM_CAP_SYNCOBJ:
	case DRM_CAP_SYNCOBJ_TIMELINE:
	case DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP:
		cap.value = 0;
		break;
	default:
		return (EINVAL);
	}

	return (copyout(&cap, data, sizeof(cap)));
}

static int
efidrm_ioctl_set_client_cap(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_set_client_cap cap;
	int error;

	error = copyin(data, &cap, sizeof(cap));
	if (error != 0)
		return (error);

	switch (cap.capability) {
	case DRM_CLIENT_CAP_UNIVERSAL_PLANES:
		if (cap.value > 1)
			return (EINVAL);
		mtx_lock(&sc->lock);
		sc->universal_planes = cap.value == 1;
		mtx_unlock(&sc->lock);
		return (0);
	case DRM_CLIENT_CAP_ATOMIC:
		/* Known and refused: this is what sends wlroots down its
		 * legacy interface, which is all efidrm will ever speak. */
		return (EOPNOTSUPP);
	default:
		return (EINVAL);
	}
}

int
efidrm_ioctl(struct cdev *dev, u_long cmd, caddr_t data, int fflag,
    struct thread *td)
{
	struct efidrm_softc *sc = dev->si_drv1;

	switch (cmd) {
	case DRM_IOCTL_VERSION:
		return (efidrm_ioctl_version(data));
	case DRM_IOCTL_GET_UNIQUE:
		return (efidrm_ioctl_get_unique(data));
	case DRM_IOCTL_GET_CAP:
		return (efidrm_ioctl_get_cap(sc, data));
	case DRM_IOCTL_SET_CLIENT_CAP:
		return (efidrm_ioctl_set_client_cap(sc, data));
	case DRM_IOCTL_SET_MASTER:
	case DRM_IOCTL_DROP_MASTER:
		/* Step 0: a single-client world; real master tracking
		 * arrives with the KMS ioctls in step 1. */
		return (0);
	default:
		break;
	}

	/* Log each unimplemented command once: a probing userspace tells
	 * us what to build next. */
	{
		static u_long seen[4];	/* 256 bits of command numbers */
		u_long nr = cmd & 0xff;

		if ((seen[nr / 64] & (1UL << (nr % 64))) == 0) {
			seen[nr / 64] |= 1UL << (nr % 64);
			printf("efidrm: unimplemented ioctl %#lx (nr %#lx)\n",
			    cmd, nr);
		}
	}
	return (ENOTTY);
}
