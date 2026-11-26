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

struct efidrm_softc {
	struct cdev	*dev;
	struct mtx	 lock;
	struct efidrm_fb fb;		/* valid iff fb_valid */
	bool		 fb_valid;
	uint32_t	 open_count;
	bool		 universal_planes; /* per-fd later; one client now */

	/* The one fixed mode and its derived state (step 1). */
	struct drm_mode_modeinfo mode;
	uint32_t	 fourcc;	/* native format, from efi_fb masks */
	uint32_t	 mm_width;	/* physical size, 96-dpi estimate */
	uint32_t	 mm_height;
	uint32_t	 dpms;		/* DRM_MODE_DPMS_* */
};

/* Object ids: one of each, stable for the life of the module. */
#define	EFIDRM_CONNECTOR_ID	1
#define	EFIDRM_ENCODER_ID	2
#define	EFIDRM_CRTC_ID		3
#define	EFIDRM_PLANE_ID		4
#define	EFIDRM_PROP_DPMS	1

int	efidrm_ioctl(struct cdev *dev, u_long cmd, caddr_t data, int fflag,
	    struct thread *td);
int	efidrm_kms_ioctl(struct efidrm_softc *sc, u_long cmd, caddr_t data);
void	efidrm_kms_init(struct efidrm_softc *sc);

#endif /* EFIDRM_H */
