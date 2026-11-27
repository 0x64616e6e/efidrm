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
 * efidrm_event.c — the event queues: flip-complete and vblank events,
 * read(2) and poll(2).  Semantics (what wlroots expects, field by
 * field) are in docs/flip-events.md.
 *
 * One queue per open: an event goes to the open that armed it and is
 * discarded when that open closes, so a cookie never reaches another
 * client.  Events are queued (never delivered synchronously into the
 * ioctl's caller).  A queue holds at most EFIDRM_EVENT_MAX events; the
 * slot is reserved before the flip, so arming one more fails with ENOMEM
 * and no side effect.  Poll reports readable exactly when the queue is
 * non-empty; read drains whole 32-byte events, blocking unless O_NONBLOCK.
 */

#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/malloc.h>
#include <sys/selinfo.h>
#include <sys/poll.h>

#include "efidrm.h"

/* IO_NDELAY lives in sys/vnode.h, which out-of-tree modules cannot
 * include (it needs the generated vnode_if.h).  The ioflag bits are
 * part of the d_read contract and have been stable for decades. */
#ifndef IO_NDELAY
#define	IO_NDELAY	0x0004	/* sys/vnode.h */
#endif

struct efidrm_event {
	struct drm_event_vblank	 ev;
	TAILQ_ENTRY(efidrm_event) link;
};

/*
 * Reserve room for one event on this open, before the operation that
 * will produce it.  The event is allocated here so that sending it later
 * cannot fail or sleep.
 */
int
efidrm_event_reserve(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct efidrm_event **ep)
{
	struct efidrm_event *e;

	e = malloc(sizeof(*e), M_DEVBUF, M_WAITOK | M_ZERO);
	mtx_lock(&sc->lock);
	if (ef->event_count >= EFIDRM_EVENT_MAX) {
		mtx_unlock(&sc->lock);
		free(e, M_DEVBUF);
		return (ENOMEM);	/* the client is not reading its events */
	}
	ef->event_count++;
	mtx_unlock(&sc->lock);
	*ep = e;
	return (0);
}

/* Give a reservation back: the operation failed. */
void
efidrm_event_cancel(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct efidrm_event *e)
{

	mtx_lock(&sc->lock);
	ef->event_count--;
	mtx_unlock(&sc->lock);
	free(e, M_DEVBUF);
}

/* Queue a reserved event on its open and wake its readers. */
void
efidrm_event_send(struct efidrm_softc *sc, struct efidrm_file *ef,
    struct efidrm_event *e, uint32_t type, uint64_t user_data)
{
	struct timespec ts;

	nanouptime(&ts);

	mtx_lock(&sc->lock);
	e->ev.base.type = type;
	e->ev.base.length = sizeof(e->ev);
	e->ev.user_data = user_data;
	e->ev.tv_sec = ts.tv_sec;
	e->ev.tv_usec = ts.tv_nsec / 1000;
	e->ev.sequence = ++sc->vblank_seq;
	e->ev.crtc_id = EFIDRM_CRTC_ID;	/* object id, matched by wlroots */
	TAILQ_INSERT_TAIL(&ef->events, e, link);
	wakeup(ef);
	selwakeup(&ef->selinfo);
	mtx_unlock(&sc->lock);
}

int
efidrm_event_read(struct cdev *dev, struct uio *uio, int ioflag)
{
	struct efidrm_softc *sc = dev->si_drv1;
	struct efidrm_file *ef;
	struct efidrm_event *e;
	int error;

	error = devfs_get_cdevpriv((void **)&ef);
	if (error != 0)
		return (error);

	for (;;) {
		mtx_lock(&sc->lock);
		if (!TAILQ_EMPTY(&ef->events))
			break;
		if (ioflag & IO_NDELAY) {
			mtx_unlock(&sc->lock);
			return (EAGAIN);
		}
		error = msleep(ef, &sc->lock, PCATCH, "efidrm-ev", 0);
		if (error != 0) {
			mtx_unlock(&sc->lock);
			return (error);
		}
		mtx_unlock(&sc->lock);
	}

	if (uio->uio_resid < (int)sizeof(struct drm_event_vblank)) {
		mtx_unlock(&sc->lock);
		return (EINVAL);	/* events are read whole */
	}

	/* Drain as many whole events as fit. */
	error = 0;
	while (uio->uio_resid >= (int)sizeof(struct drm_event_vblank) &&
	    (e = TAILQ_FIRST(&ef->events)) != NULL) {
		TAILQ_REMOVE(&ef->events, e, link);
		ef->event_count--;
		mtx_unlock(&sc->lock);
		error = uiomove(&e->ev, sizeof(e->ev), uio);
		free(e, M_DEVBUF);
		if (error != 0)
			return (error);
		mtx_lock(&sc->lock);
	}
	mtx_unlock(&sc->lock);
	return (0);
}

int
efidrm_event_poll(struct cdev *dev, int events, struct thread *td)
{
	struct efidrm_softc *sc = dev->si_drv1;
	struct efidrm_file *ef;
	int revents = 0;

	if (devfs_get_cdevpriv((void **)&ef) != 0)
		return (POLLNVAL);

	mtx_lock(&sc->lock);
	if (!TAILQ_EMPTY(&ef->events))
		/* POLLIN for poll(2) clients (wlroots), POLLRDNORM for
		 * select(2): FreeBSD's select read set is
		 * POLLRDNORM|POLLHUP|POLLERR (sys_generic.c select_flags),
		 * and a bare POLLIN is discarded there. */
		revents = POLLIN | POLLRDNORM;
	else
		selrecord(td, &ef->selinfo);
	mtx_unlock(&sc->lock);
	return (revents);
}

/* The open is going away: nobody can be in read or poll on it any more
 * (they hold the file), so drop its waiters' records and its events. */
void
efidrm_event_file_close(struct efidrm_softc *sc, struct efidrm_file *ef)
{
	struct efidrm_event *e;

	seldrain(&ef->selinfo);
	mtx_lock(&sc->lock);
	while ((e = TAILQ_FIRST(&ef->events)) != NULL) {
		TAILQ_REMOVE(&ef->events, e, link);
		ef->event_count--;
		free(e, M_DEVBUF);
	}
	KASSERT(ef->event_count == 0, ("efidrm: event reservation leaked"));
	mtx_unlock(&sc->lock);
}
