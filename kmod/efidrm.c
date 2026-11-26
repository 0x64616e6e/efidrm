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
 * efidrm.c — module glue and the /dev/dri/card0 character device.
 *
 * Step 0: the device exists, answers VERSION/GET_CAP/GET_UNIQUE and the
 * master/client-cap ioctls, and nothing else.  The EFI framebuffer is
 * read from the loader's metadata here (the same hand-over vt's efifb
 * console uses) but not yet mapped: scanout arrives with the KMS ioctls.
 */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/conf.h>
#include <sys/uio.h>
#include <sys/linker.h>
#include <sys/sysctl.h>
#include <vm/vm.h>
#include <vm/pmap.h>
#include <machine/metadata.h>

#include "efidrm.h"

static struct efidrm_softc efidrm_softc;

static int
efidrm_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
{
	struct efidrm_softc *sc = dev->si_drv1;

	mtx_lock(&sc->lock);
	sc->open_count++;
	mtx_unlock(&sc->lock);
	return (0);
}

static int
efidrm_close(struct cdev *dev, int fflag, int devtype, struct thread *td)
{
	struct efidrm_softc *sc = dev->si_drv1;

	mtx_lock(&sc->lock);
	sc->open_count--;
	mtx_unlock(&sc->lock);
	return (0);
}

static int
efidrm_read(struct cdev *dev, struct uio *uio, int ioflag)
{

	/* No events before step 3 (page flips); never block. */
	return (EAGAIN);
}

static int
efidrm_poll(struct cdev *dev, int events, struct thread *td)
{

	/* Nothing to report until events exist. */
	return (0);
}

static struct cdevsw efidrm_cdevsw = {
	.d_version = D_VERSION_04,
	.d_open = efidrm_open,
	.d_close = efidrm_close,
	.d_read = efidrm_read,
	.d_ioctl = efidrm_ioctl,
	.d_poll = efidrm_poll,
	.d_mmap = efidrm_gem_mmap,
	.d_name = "efidrm",
};

/* Pick up the framebuffer the loader left behind (vt efifb's source). */
static void
efidrm_probe_fb(struct efidrm_softc *sc)
{
	struct efi_fb *efifb;

	efifb = (struct efi_fb *)preload_search_info(preload_kmdp,
	    MODINFO_METADATA | MODINFOMD_EFI_FB);
	if (efifb == NULL || efifb->fb_addr == 0) {
		printf("efidrm: no EFI framebuffer in loader metadata "
		    "(BIOS boot?); KMS ioctls will fail\n");
		return;
	}

	sc->fb.addr = efifb->fb_addr;
	sc->fb.size = efifb->fb_size;
	sc->fb.width = efifb->fb_width;
	sc->fb.height = efifb->fb_height;
	sc->fb.stride = efifb->fb_stride;
	sc->fb.mask_red = efifb->fb_mask_red;
	sc->fb.mask_green = efifb->fb_mask_green;
	sc->fb.mask_blue = efifb->fb_mask_blue;
	sc->fb.mask_reserved = efifb->fb_mask_reserved;
	sc->fb_valid = true;

	printf("efidrm: EFI framebuffer %ux%u stride %u, %#jx (%#jx bytes)\n",
	    sc->fb.width, sc->fb.height, sc->fb.stride,
	    (uintmax_t)sc->fb.addr, (uintmax_t)sc->fb.size);
}

static int
efidrm_load(void)
{
	struct efidrm_softc *sc = &efidrm_softc;
	int error;

	mtx_init(&sc->lock, "efidrm", NULL, MTX_DEF);
	mtx_init(&sc->gem_lock, "efidrm gem", NULL, MTX_DEF);
	LIST_INIT(&sc->gems);
	LIST_INIT(&sc->fbs);
	sc->next_handle = 1;
	sc->next_fb_id = 100;

	efidrm_probe_fb(sc);
	if (sc->fb_valid) {
		sc->fb_va = pmap_mapdev_attr(sc->fb.addr, sc->fb.size,
		    VM_MEMATTR_WRITE_COMBINING);
		if (sc->fb_va == NULL)
			printf("efidrm: cannot map the framebuffer WC; "
			    "SETCRTC will fail\n");
	}

	error = EEXIST;
	for (int unit = 0; unit < 8 && error == EEXIST; unit++) {
		error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME,
		    &sc->dev, &efidrm_cdevsw, 0, UID_ROOT, GID_WHEEL, 0660,
		    "dri/card%d", unit);
	}
	if (error != 0) {
		printf("efidrm: make_dev failed: %d\n", error);
		if (sc->fb_va != NULL)
			pmap_unmapdev(sc->fb_va, sc->fb.size);
		mtx_destroy(&sc->gem_lock);
		mtx_destroy(&sc->lock);
		return (error);
	}
	sc->dev->si_drv1 = sc;

	efidrm_kms_init(sc);

	sysctl_ctx_init(&sc->sysctl_ctx);
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_fb_addr", CTLFLAG_RD, &sc->fb.addr, 0,
	    "EFI framebuffer physical address");
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_fb_size", CTLFLAG_RD, &sc->fb.size, 0,
	    "EFI framebuffer size in bytes");

	printf("efidrm: /dev/%s ready (step 2: dumb buffers + scanout)\n",
	    devtoname(sc->dev));
	return (0);
}

static void
efidrm_unload(void)
{
	struct efidrm_softc *sc = &efidrm_softc;

	destroy_dev(sc->dev);
	sysctl_ctx_free(&sc->sysctl_ctx);
	efidrm_gem_unload(sc);
	if (sc->fb_va != NULL)
		pmap_unmapdev(sc->fb_va, sc->fb.size);
	mtx_destroy(&sc->gem_lock);
	mtx_destroy(&sc->lock);
}

static int
efidrm_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		return (efidrm_load());
	case MOD_UNLOAD:
		efidrm_unload();
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t efidrm_mod = {
	"efidrm",
	efidrm_modevent,
	NULL
};

DECLARE_MODULE(efidrm, efidrm_mod, SI_SUB_KLD, SI_ORDER_MIDDLE);
MODULE_VERSION(efidrm, 1);
