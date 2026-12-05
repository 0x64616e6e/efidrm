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
 * The identity surface is handled here; KMS and dumb-buffer commands are
 * routed to their implementations. Unknown commands return ENOTTY (the
 * DRM convention for "not implemented") and are logged once per command,
 * so a probing userspace (wlroots) tells us what to build next.
 *
 * IMPORTANT — FreeBSD ioctl convention (sys_generic.c:sys_ioctl):
 * for commands with IOC_IN/IOC_OUT (all _IOW/_IOWR), the kernel has
 * already copied the argument struct into a kernel buffer and `data`
 * points at it; writes to it are copied back to userspace on return.
 * So handlers must NOT copyin/copyout the struct itself (that is the
 * Linux convention, and copyin on a kernel address fails EFAULT).
 * Only pointers *inside* the structs (drm_version.name & co) are still
 * userspace addresses and need explicit copyout — see
 * efidrm_copy_field, the same shape as drm2's drm_copy_field.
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
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/priv.h>
#include <sys/proc.h>

#include "efidrm.h"

#ifndef EFIDRM_NAME
#define	EFIDRM_NAME	"efidrm"
#endif
#ifndef EFIDRM_DATE
#define	EFIDRM_DATE	"20261126"
#endif
#ifndef EFIDRM_DESC
#define	EFIDRM_DESC	"EFI framebuffer KMS driver"
#endif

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
	struct drm_version *v = (struct drm_version *)data;
	int error;

	v->version_major = 1;
	v->version_minor = 0;
	v->version_patchlevel = 0;

	error = efidrm_copy_field(v->name, &v->name_len, EFIDRM_NAME);
	if (error == 0)
		error = efidrm_copy_field(v->date, &v->date_len, EFIDRM_DATE);
	if (error == 0)
		error = efidrm_copy_field(v->desc, &v->desc_len, EFIDRM_DESC);
	return (error);
}

static int
efidrm_ioctl_get_unique(caddr_t data)
{
	struct drm_unique *u = (struct drm_unique *)data;

	/* Empty unique = "not claimed".  libdrm's drmOpenByName skips
	 * devices with a non-empty busid (it reads one as "in use by an
	 * X server"); modern drivers all report empty until something
	 * claims the device with SET_UNIQUE. */
	u->unique_len = 0;
	return (0);
}

static int
efidrm_ioctl_get_cap(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_get_cap *cap = (struct drm_get_cap *)data;

	switch (cap->capability) {
	case DRM_CAP_DUMB_BUFFER:
		cap->value = 1;
		break;
	case DRM_CAP_DUMB_PREFERRED_DEPTH:
		cap->value = 24;
		break;
	case DRM_CAP_DUMB_PREFER_SHADOW:
		cap->value = 1;
		break;
	case DRM_CAP_TIMESTAMP_MONOTONIC:
		cap->value = 1;	/* events carry nanouptime() timestamps */
		break;
	case DRM_CAP_CRTC_IN_VBLANK_EVENT:
		cap->value = 1;	/* events carry the CRTC object id */
		break;
	case DRM_CAP_PRIME:
		cap->value = DRM_PRIME_CAP_IMPORT | DRM_PRIME_CAP_EXPORT;
		break;
	case DRM_CAP_ASYNC_PAGE_FLIP:
	case DRM_CAP_CURSOR_WIDTH:
	case DRM_CAP_CURSOR_HEIGHT:
	case DRM_CAP_ADDFB2_MODIFIERS:
	case DRM_CAP_SYNCOBJ:
	case DRM_CAP_SYNCOBJ_TIMELINE:
	case DRM_CAP_ATOMIC_ASYNC_PAGE_FLIP:
		cap->value = 0;
		break;
	default:
		return (EINVAL);
	}

	return (0);
}

/* ------------------------------------------------------------------ */
/* Master and authentication (DRM semantics; docs/design.md)           */
/* ------------------------------------------------------------------ */

/*
 * A new open.  It becomes master if the device has none, so a lone
 * compositor needs no ceremony and the next one takes over once the
 * previous master has closed.  The master and privileged openers are
 * authenticated from the start; anyone else must be vouched for by the
 * master (GET_MAGIC, then the master's AUTH_MAGIC).
 */
void
efidrm_auth_open(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct thread *td)
{
	bool privileged = priv_check(td, PRIV_DRIVER) == 0;

	ef->pid = td->td_proc->p_pid;
	mtx_lock(&sc->lock);
	LIST_INSERT_HEAD(&sc->files, ef, link);
	if (sc->master == NULL) {
		sc->master = ef;
		ef->was_master = true;
	}
	ef->authenticated = privileged || sc->master == ef;
	mtx_unlock(&sc->lock);
}

/* The open is going away; a closing master leaves the device without
 * one.  The picture stays, as it does when its framebuffer goes. */
void
efidrm_auth_close(struct efidrm_softc *sc, struct efidrm_file *ef)
{

	mtx_lock(&sc->lock);
	LIST_REMOVE(ef, link);
	if (sc->master == ef)
		sc->master = NULL;
	mtx_unlock(&sc->lock);
}

static bool
efidrm_is_master(struct efidrm_softc *sc, struct efidrm_file *ef)
{
	bool master;

	mtx_lock(&sc->lock);
	master = sc->master == ef;
	mtx_unlock(&sc->lock);
	return (master);
}

static bool
efidrm_is_authenticated(struct efidrm_softc *sc, struct efidrm_file *ef)
{
	bool auth;

	mtx_lock(&sc->lock);
	auth = ef->authenticated;
	mtx_unlock(&sc->lock);
	return (auth);
}

/* Who may take or drop master: the process that opened this file if the
 * file has been master before, or a privileged caller (seatd). */
static int
efidrm_master_perm(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct thread *td)
{
	bool own;

	mtx_lock(&sc->lock);
	own = ef->was_master && ef->pid == td->td_proc->p_pid;
	mtx_unlock(&sc->lock);
	if (own || priv_check(td, PRIV_DRIVER) == 0)
		return (0);
	return (EACCES);
}

static int
efidrm_ioctl_set_master(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct thread *td)
{
	int error;

	error = efidrm_master_perm(sc, ef, td);
	if (error != 0)
		return (error);
	mtx_lock(&sc->lock);
	if (sc->master == NULL) {
		sc->master = ef;
		ef->was_master = true;
		ef->authenticated = true;
	} else if (sc->master != ef)
		error = EBUSY;
	mtx_unlock(&sc->lock);
	return (error);
}

static int
efidrm_ioctl_drop_master(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct thread *td)
{
	int error;

	error = efidrm_master_perm(sc, ef, td);
	if (error != 0)
		return (error);
	mtx_lock(&sc->lock);
	if (sc->master == ef)
		sc->master = NULL;
	else
		error = EINVAL;
	mtx_unlock(&sc->lock);
	return (error);
}

static int
efidrm_ioctl_get_magic(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_auth *a = (struct drm_auth *)data;

	mtx_lock(&sc->lock);
	if (ef->magic == 0) {
		if (++sc->next_magic == 0)
			sc->next_magic = 1;
		ef->magic = sc->next_magic;
		ef->magic_live = true;
	}
	a->magic = ef->magic;
	mtx_unlock(&sc->lock);
	return (0);
}

/* Master only (checked by the caller).  A magic authenticates once;
 * magic 0 is never valid, which is how libdrm's drmIsMaster() probes:
 * it expects anything but EACCES from a master. */
static int
efidrm_ioctl_auth_magic(struct efidrm_softc *sc, caddr_t data)
{
	struct drm_auth *a = (struct drm_auth *)data;
	struct efidrm_file *f;
	int error = EINVAL;

	mtx_lock(&sc->lock);
	LIST_FOREACH(f, &sc->files, link) {
		if (a->magic != 0 && f->magic_live && f->magic == a->magic) {
			f->authenticated = true;
			f->magic_live = false;
			error = 0;
			break;
		}
	}
	mtx_unlock(&sc->lock);
	return (error);
}

static int
efidrm_ioctl_set_client_cap(struct efidrm_softc *sc, struct efidrm_file *ef,
    caddr_t data)
{
	struct drm_set_client_cap *cap = (struct drm_set_client_cap *)data;

	switch (cap->capability) {
	case DRM_CLIENT_CAP_UNIVERSAL_PLANES:
		if (cap->value > 1)
			return (EINVAL);
		mtx_lock(&sc->lock);
		ef->universal_planes = cap->value == 1;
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
	struct efidrm_file *ef;
	int error;

	/* The per-open state: handles and framebuffers belong to it. */
	error = devfs_get_cdevpriv((void **)&ef);
	if (error != 0)
		return (error);

	switch (cmd) {
	case DRM_IOCTL_VERSION:
		return (efidrm_ioctl_version(data));
	case DRM_IOCTL_GET_UNIQUE:
		return (efidrm_ioctl_get_unique(data));
	case DRM_IOCTL_GET_MAGIC:
		return (efidrm_ioctl_get_magic(sc, ef, data));
	case DRM_IOCTL_AUTH_MAGIC:
		if (!efidrm_is_master(sc, ef))
			return (EACCES);
		return (efidrm_ioctl_auth_magic(sc, data));
	case DRM_IOCTL_MODE_CREATE_LEASE:
		return (EOPNOTSUPP);	/* wlroots falls back to plain reopen */
	case DRM_IOCTL_GET_CAP:
		return (efidrm_ioctl_get_cap(sc, data));
	case DRM_IOCTL_SET_CLIENT_CAP:
		return (efidrm_ioctl_set_client_cap(sc, ef, data));
	case DRM_IOCTL_SET_MASTER:
		return (efidrm_ioctl_set_master(sc, ef, td));
	case DRM_IOCTL_DROP_MASTER:
		return (efidrm_ioctl_drop_master(sc, ef, td));
	/* What changes the display is the master's alone. */
	case DRM_IOCTL_MODE_SETCRTC:
	case DRM_IOCTL_MODE_PAGE_FLIP:
	case DRM_IOCTL_MODE_SETCURSOR:
	case DRM_IOCTL_MODE_SETPROPERTY:
	case DRM_IOCTL_MODE_OBJ_SETPROPERTY:
		if (!efidrm_is_master(sc, ef))
			return (EACCES);
		return (efidrm_kms_ioctl(sc, ef, cmd, data));
	/* Sharing buffers needs the master's say-so. */
	case DRM_IOCTL_PRIME_HANDLE_TO_FD:
	case DRM_IOCTL_PRIME_FD_TO_HANDLE:
		if (!efidrm_is_authenticated(sc, ef))
			return (EACCES);
		return (efidrm_gem_ioctl(sc, ef, cmd, data, td));
	case DRM_IOCTL_MODE_GETRESOURCES:
	case DRM_IOCTL_MODE_GETCONNECTOR:
	case DRM_IOCTL_MODE_GETENCODER:
	case DRM_IOCTL_MODE_GETCRTC:
	case DRM_IOCTL_MODE_GETPLANERESOURCES:
	case DRM_IOCTL_MODE_GETPLANE:
	case DRM_IOCTL_MODE_GETPROPERTY:
	case DRM_IOCTL_MODE_OBJ_GETPROPERTIES:
	case DRM_IOCTL_MODE_ADDFB:
	case DRM_IOCTL_MODE_ADDFB2:
	case DRM_IOCTL_MODE_RMFB:
	case DRM_IOCTL_MODE_GETFB:
	case DRM_IOCTL_MODE_CLOSEFB:
	case DRM_IOCTL_WAIT_VBLANK:
		return (efidrm_kms_ioctl(sc, ef, cmd, data));
	case DRM_IOCTL_MODE_CREATE_DUMB:
	case DRM_IOCTL_MODE_MAP_DUMB:
	case DRM_IOCTL_MODE_DESTROY_DUMB:
	case DRM_IOCTL_GEM_CLOSE:
		return (efidrm_gem_ioctl(sc, ef, cmd, data, td));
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
