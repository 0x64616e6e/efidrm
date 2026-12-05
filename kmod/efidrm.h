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

#ifndef EFIDRM_H
#define EFIDRM_H

#include "efidrm_abi.h"
#include "efidrm_handoff.h"
#include "este_bootgpu.h"

#include <sys/sysctl.h>
#include <sys/selinfo.h>
#include <sys/sx.h>

/* The EFI framebuffer description handed over by the loader. */
struct efidrm_fb {
	uint64_t	addr;		/* physical address of the scanout */
	uint64_t	size;
	uint32_t	width;
	uint32_t	height;
	uint32_t	stride;		/* pixels per row */
	uint32_t	mask_red;
	uint32_t	mask_green;
	uint32_t	mask_blue;
	uint32_t	mask_reserved;
};

struct efidrm_softc;

enum efidrm_handoff_state {
	EFIDRM_DISPLAY_EFI_ACTIVE = 0,
	EFIDRM_DISPLAY_QUIESCING,
	EFIDRM_DISPLAY_EFI_QUIESCED,
	EFIDRM_DISPLAY_GPU_ATTACHING,
	EFIDRM_DISPLAY_GPU_ACTIVE,
	EFIDRM_DISPLAY_RECOVERY,
};

struct vm_object;
struct vm_page;

/*
 * A dumb buffer (docs/gem-design.md).  The pages belong to a VM object;
 * userspace maps that object (d_mmap_single), so a mapping keeps the pages
 * alive on its own and never outlives them.  refs counts the driver's own
 * users: handles, framebuffers, the current scanout and PRIME fds.
 */
struct efidrm_gem {
	uint32_t	 refs;		/* under gem_lock */
	uint32_t	 width, height, bpp, pitch;
	uint64_t	 size;		/* page-rounded */
	struct vm_object *obj;		/* backing pages; one reference is ours */
	struct vm_page	**pages;	/* each wired once by the driver */
	void		*va;		/* the driver's own KVA mapping of them */
};

/* A per-open name for a buffer.  refs counts CREATE_DUMB plus imports of
 * the same buffer into this open; GEM_CLOSE/DESTROY_DUMB drop one each. */
struct efidrm_handle {
	uint32_t	 handle;
	uint32_t	 refs;
	struct efidrm_gem *gem;		/* holds one gem reference */
	LIST_ENTRY(efidrm_handle) link;
};

struct efidrm_event;

/* At most this many events wait on one open: 4096 bytes of them, the
 * space Linux gives a DRM file.  Arming one more fails with ENOMEM. */
#define	EFIDRM_EVENT_MAX	128

/* Per-open state (devfs cdevpriv).  The handle list is under
 * sc->gem_lock; the event queue and its count are under sc->lock. */
struct efidrm_file {
	struct efidrm_softc *sc;
	LIST_HEAD(, efidrm_handle) handles;
	uint32_t	 next_handle;

	/* Master and authentication, under sc->lock (docs/design.md). */
	LIST_ENTRY(efidrm_file) link;	/* sc->files */
	pid_t		 pid;		/* the opening process */
	bool		 was_master;	/* may take master back unprivileged */
	bool		 authenticated;	/* may use PRIME */
	bool		 magic_live;	/* magic not yet used to authenticate */
	uint32_t	 magic;		/* 0 until GET_MAGIC */
	bool		 universal_planes; /* DRM_CLIENT_CAP_UNIVERSAL_PLANES */

	/* Events armed through this open (docs/flip-events.md). */
	TAILQ_HEAD(, efidrm_event) events;
	uint32_t	 event_count;	/* queued + reserved */
	struct selinfo	 selinfo;
};

/* A KMS framebuffer: a view of a gem buffer. */
struct efidrm_fb_obj {
	uint32_t	 fb_id;
	uint32_t	 width, height, pitch;
	uint32_t	 format;	/* DRM_FORMAT_* */
	uint32_t	 bpp, depth;	/* for GETFB */
	struct efidrm_gem *gem;
	struct efidrm_file *owner;	/* removed when this open closes */
	LIST_ENTRY(efidrm_fb_obj) link;
};

struct efidrm_softc {
	struct cdev	*dev;
	bool		 locks_initialized;
	bool		 sysctl_initialized;
	struct mtx	 lock;
	struct efidrm_fb fb;		/* valid iff fb_valid */
	bool		 fb_valid;
	uint32_t	 open_count;
	uint32_t	 prime_count;
	bool		 unload_pending;
	LIST_HEAD(, efidrm_file) files;	/* every open */
	struct efidrm_file *master;	/* the open that may modeset, or NULL */
	uint32_t	 next_magic;

	/* The one fixed mode and its derived state (step 1). */
	struct drm_mode_modeinfo mode;
	uint32_t	 fourcc;	/* native format, from efi_fb masks */
	uint32_t	 fb_bpp;	/* real fb bits per pixel */
	uint32_t	 mm_width;	/* physical size, 96-dpi estimate */
	uint32_t	 mm_height;
	uint32_t	 dpms;		/* DRM_MODE_DPMS_* */

	/* Scanout and buffers (step 2). */
	void		*fb_va;		/* WC mapping of the real fb */
	struct mtx	 gem_lock;
	uint64_t	 gem_bytes;	/* wired buffer memory in use */
	uint64_t	 gem_bytes_max;	/* cap on it (hw.efidrm_buf_max) */
	LIST_HEAD(, efidrm_fb_obj) fbs;
	uint32_t	 next_fb_id;
	struct efidrm_fb_obj *cur_fb;	/* on screen, holds a ref */
	struct sysctl_ctx_list sysctl_ctx;
	struct este_bootgpu_v1 bootgpu;
	uint32_t	 bootgpu_bar_valid;
	char		 bootgpu_status[32];
	char		 bootgpu_pci[32];
	char		 bootgpu_test[16];

	struct sx	 handoff_lock;
	enum efidrm_handoff_state handoff_state;
	bool		 quiesce_pending;
	uint32_t	 handoff_requests;
	uint32_t	 handoff_quiesces;
	int		 handoff_error;
	int		 handoff_delay;

	/* Events (step 3): the queues are per open, the counter is the
	 * CRTC's. */
	uint32_t	 vblank_seq;	/* fake counter, ++ per queued event */
};

/* Object ids: one of each, stable for the life of the module. */
#define	EFIDRM_CONNECTOR_ID	1
#define	EFIDRM_ENCODER_ID	2
#define	EFIDRM_CRTC_ID		3
#define	EFIDRM_PLANE_ID		4
#define	EFIDRM_PROP_DPMS	1
#define	EFIDRM_PROP_PLANE_TYPE	2

int	efidrm_ioctl(struct cdev *dev, u_long cmd, caddr_t data, int fflag,
	    struct thread *td);
void	efidrm_auth_open(struct efidrm_softc *sc, struct efidrm_file *ef,
	    struct thread *td);
void	efidrm_auth_close(struct efidrm_softc *sc, struct efidrm_file *ef);
int	efidrm_kms_ioctl(struct efidrm_softc *sc, struct efidrm_file *ef,
	    u_long cmd, caddr_t data);
void	efidrm_kms_init(struct efidrm_softc *sc);
void	efidrm_probe_bootgpu(struct efidrm_softc *sc);
int	efidrm_bootgpu_status_sysctl(SYSCTL_HANDLER_ARGS);
void	efidrm_kms_file_close(struct efidrm_softc *sc, struct efidrm_file *ef);
int	efidrm_gem_ioctl(struct efidrm_softc *sc, struct efidrm_file *ef,
	    u_long cmd, caddr_t data, struct thread *td);
int	efidrm_gem_mmap_single(struct cdev *dev, vm_ooffset_t *offset,
	    vm_size_t size, struct vm_object **object, int nprot);
void	efidrm_gem_file_close(struct efidrm_softc *sc, struct efidrm_file *ef);
struct efidrm_gem *efidrm_gem_get(struct efidrm_softc *sc,
	    struct efidrm_file *ef, uint32_t handle);
uint32_t efidrm_gem_handle_locked(struct efidrm_softc *sc,
	    struct efidrm_file *ef, struct efidrm_gem *g);
void	efidrm_gem_ref(struct efidrm_gem *g);
void	efidrm_gem_unref(struct efidrm_softc *sc, struct efidrm_gem *g);
void	efidrm_scanout(struct efidrm_softc *sc, struct efidrm_fb_obj *fb);
int	efidrm_event_read(struct cdev *dev, struct uio *uio, int ioflag);
int	efidrm_event_poll(struct cdev *dev, int events, struct thread *td);
int	efidrm_event_reserve(struct efidrm_softc *sc, struct efidrm_file *ef,
	    struct efidrm_event **ep);
void	efidrm_event_cancel(struct efidrm_softc *sc, struct efidrm_file *ef,
	    struct efidrm_event *e);
void	efidrm_event_send(struct efidrm_softc *sc, struct efidrm_file *ef,
	    struct efidrm_event *e, uint32_t type, uint64_t user_data);
void	efidrm_event_file_close(struct efidrm_softc *sc,
	    struct efidrm_file *ef);

#endif /* EFIDRM_H */
