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
 * efidrm.c — module glue and the /dev/dri/cardN character device.
 *
 * The EFI framebuffer comes from the same loader metadata used by vt's
 * efifb console.  Device creation and the GPU-ownership guard run before
 * that memory is mapped or accessed.
 */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/lock.h>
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

/* Undo one open. */
static void
efidrm_open_release(struct efidrm_softc *sc)
{

	mtx_lock(&sc->lock);
	sc->open_count--;
	mtx_unlock(&sc->lock);
}

/*
 * cdevpriv destructor: runs exactly once per open, when the last reference
 * to the open file goes away (not per close(2) of a dup'd descriptor).
 * Everything the client created is reclaimed here, so a crashed compositor
 * leaks nothing, and its unread events (whose cookies are its pointers)
 * die with it.  Buffers that are still mmap'd or held by a PRIME fd
 * survive through their own references.
 */
static void
efidrm_file_dtor(void *data)
{
	struct efidrm_file *ef = data;
	struct efidrm_softc *sc = ef->sc;

	efidrm_auth_close(sc, ef);
	efidrm_event_file_close(sc, ef);
	efidrm_kms_file_close(sc, ef);
	efidrm_gem_file_close(sc, ef);
	free(ef, M_DEVBUF);
	efidrm_open_release(sc);
}

static int
efidrm_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
{
	struct efidrm_softc *sc = dev->si_drv1;
	struct efidrm_file *ef;
	int error;

	ef = malloc(sizeof(*ef), M_DEVBUF, M_WAITOK | M_ZERO);
	ef->sc = sc;
	LIST_INIT(&ef->handles);
	ef->next_handle = 1;
	TAILQ_INIT(&ef->events);

	mtx_lock(&sc->lock);
	if (sc->unload_pending || sc->quiesce_pending) {
		mtx_unlock(&sc->lock);
		free(ef, M_DEVBUF);
		return (EBUSY);
	}
	sc->open_count++;
	mtx_unlock(&sc->lock);
	efidrm_auth_open(sc, ef, td);

	error = devfs_set_cdevpriv(ef, efidrm_file_dtor);
	if (error != 0) {
		efidrm_auth_close(sc, ef);
		free(ef, M_DEVBUF);
		efidrm_open_release(sc);
	}
	return (error);
}

static struct cdevsw efidrm_cdevsw = {
	.d_version = D_VERSION_04,
	.d_open = efidrm_open,
	.d_read = efidrm_event_read,
	.d_ioctl = efidrm_ioctl,
	.d_poll = efidrm_event_poll,
	.d_mmap_single = efidrm_gem_mmap_single,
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

static const char *
efidrm_handoff_state_name(enum efidrm_handoff_state state)
{
	static const char *const names[] = {
		"efi-active", "quiescing", "efi-quiesced", "gpu-attaching",
		"gpu-active", "recovery"
	};

	if ((unsigned int)state >= sizeof(names) / sizeof(names[0]))
		return ("unknown");
	return (names[state]);
}

static int
efidrm_handoff_state_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct efidrm_softc *sc = arg1;
	char name[24];

	mtx_lock(&sc->lock);
	strlcpy(name, efidrm_handoff_state_name(sc->handoff_state), sizeof(name));
	mtx_unlock(&sc->lock);
	return (sysctl_handle_string(oidp, name, sizeof(name), req));
}

static void
efidrm_handoff_set_state(struct efidrm_softc *sc,
    enum efidrm_handoff_state state)
{

	mtx_lock(&sc->lock);
	sc->handoff_state = state;
	mtx_unlock(&sc->lock);
}

static int
efidrm_handoff_restore(struct efidrm_softc *sc)
{
	int error;

	if (sc->fb_va == NULL)
		sc->fb_va = pmap_mapdev_attr(sc->fb.addr, sc->fb.size,
		    VM_MEMATTR_WRITE_COMBINING);
	if (sc->fb_va == NULL)
		goto recovery;
	error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME, &sc->dev,
	    &efidrm_cdevsw, 0, UID_ROOT, GID_VIDEO, 0660, "dri/card0");
	if (error != 0) {
		pmap_unmapdev(sc->fb_va, sc->fb.size);
		sc->fb_va = NULL;
		goto recovery;
	}
	sc->dev->si_drv1 = sc;
	mtx_lock(&sc->lock);
	sc->quiesce_pending = false;
	sc->handoff_state = EFIDRM_DISPLAY_EFI_ACTIVE;
	mtx_unlock(&sc->lock);
	return (0);

recovery:
	efidrm_handoff_set_state(sc, EFIDRM_DISPLAY_RECOVERY);
	return (ENODEV);
}

int
efidrm_handoff_request(const struct efidrm_handoff_ops *ops, void *arg)
{
	struct efidrm_softc *sc = &efidrm_softc;
	struct efidrm_handoff_fb fb;
	bool busy, touched = false;
	int error, restore_error;

	if (ops == NULL || ops->attach == NULL)
		return (EINVAL);
	sx_xlock(&sc->handoff_lock);
	sc->handoff_requests++;
	mtx_lock(&sc->lock);
	if (sc->handoff_state != EFIDRM_DISPLAY_EFI_ACTIVE) {
		error = sc->handoff_state == EFIDRM_DISPLAY_GPU_ACTIVE ? EALREADY :
		    sc->handoff_state == EFIDRM_DISPLAY_RECOVERY ? ENODEV : EBUSY;
		mtx_unlock(&sc->lock);
		goto out;
	}
	if (!sc->fb_valid) {
		mtx_unlock(&sc->lock);
		error = ENODEV;
		goto out;
	}
	sc->quiesce_pending = true;
	sc->handoff_state = EFIDRM_DISPLAY_QUIESCING;
	busy = sc->open_count != 0 || sc->prime_count != 0 ||
	    sc->master != NULL || !LIST_EMPTY(&sc->files);
	mtx_unlock(&sc->lock);
	if (!busy && sc->handoff_delay > 0)
		pause("efidrmho", sc->handoff_delay);
	if (busy)
		goto busy;
	mtx_lock(&sc->gem_lock);
	busy = !LIST_EMPTY(&sc->fbs) || sc->cur_fb != NULL || sc->gem_bytes != 0;
	mtx_unlock(&sc->gem_lock);
	if (busy)
		goto busy;

	if (sc->dev != NULL) {
		destroy_dev(sc->dev);
		sc->dev = NULL;
	}
	if (sc->fb_va != NULL) {
		pmap_unmapdev(sc->fb_va, sc->fb.size);
		sc->fb_va = NULL;
	}
	efidrm_handoff_set_state(sc, EFIDRM_DISPLAY_EFI_QUIESCED);
	sc->handoff_quiesces++;
	efidrm_probe_bootgpu(sc);
	if (!sc->bootgpu_bar_valid) {
		error = ENODEV;
		restore_error = efidrm_handoff_restore(sc);
		if (restore_error != 0)
			error = restore_error;
		goto out;
	}
	fb.addr = sc->fb.addr;
	fb.size = sc->fb.size;
	fb.width = sc->fb.width;
	fb.height = sc->fb.height;
	fb.stride = sc->fb.stride;
	efidrm_handoff_set_state(sc, EFIDRM_DISPLAY_GPU_ATTACHING);
	error = ops->attach(arg, &fb, &touched);
	if (error == 0 && touched) {
		efidrm_handoff_set_state(sc, EFIDRM_DISPLAY_GPU_ACTIVE);
		goto out;
	}
	if (error == 0)
		error = ENODEV;
	if (!touched) {
		restore_error = efidrm_handoff_restore(sc);
		if (restore_error != 0)
			error = restore_error;
	} else {
		efidrm_handoff_set_state(sc, EFIDRM_DISPLAY_RECOVERY);
	}
	goto out;

busy:
	mtx_lock(&sc->lock);
	sc->quiesce_pending = false;
	sc->handoff_state = EFIDRM_DISPLAY_EFI_ACTIVE;
	mtx_unlock(&sc->lock);
	error = EBUSY;
out:
	sc->handoff_error = error;
	sx_xunlock(&sc->handoff_lock);
	return (error);
}

static int
efidrm_load(void)
{
	struct efidrm_softc *sc = &efidrm_softc;
	int error, allow_gpu = 0, unit;

	memset(sc, 0, sizeof(*sc));
	TUNABLE_STR_FETCH("hw.efidrm.bootgpu_test", sc->bootgpu_test,
	    sizeof(sc->bootgpu_test));
	mtx_init(&sc->lock, "efidrm", NULL, MTX_DEF);
	mtx_init(&sc->gem_lock, "efidrm gem", NULL, MTX_DEF);
	sx_init(&sc->handoff_lock, "efidrm handoff");
	sc->handoff_state = EFIDRM_DISPLAY_EFI_ACTIVE;
	sc->locks_initialized = true;
	LIST_INIT(&sc->fbs);
	LIST_INIT(&sc->files);
	sc->next_fb_id = 100;
	/* Wired buffer memory: a quarter of RAM unless tuned. */
	sc->gem_bytes_max = ptoa((uint64_t)physmem) / 4;

	/*
	 * Safety guard (PLAN.md, step 3 incident): if card0 is already
	 * taken, another KMS driver owns the display — and on such a
	 * machine the "EFI framebuffer" is that GPU's live VRAM, not
	 * free firmware memory.  Writing to it corrupts the GPU (a
	 * Radeon ring timeout and reset, in the incident).  Refuse to
	 * load unless explicitly overridden.  This check deliberately
	 * precedes the framebuffer mapping as well as all writes.
	 */
	TUNABLE_INT_FETCH("hw.efidrm.allow_with_gpu", &allow_gpu);

	error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME, &sc->dev,
	    &efidrm_cdevsw, 0, UID_ROOT, GID_VIDEO, 0660, "dri/card0");
	if (error == EEXIST && !allow_gpu) {
		printf("efidrm: another DRM driver owns card0; the EFI "
		    "framebuffer is live GPU memory there.  Refusing to load "
		    "(hw.efidrm.allow_with_gpu=1 overrides).\n");
		return (EBUSY);
	}
	for (unit = 1; error == EEXIST && unit < 8; unit++)
		error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME,
		    &sc->dev, &efidrm_cdevsw, 0, UID_ROOT, GID_VIDEO, 0660,
		    "dri/card%d", unit);
	if (error != 0) {
		printf("efidrm: make_dev failed: %d\n", error);
		return (error);
	}
	sc->dev->si_drv1 = sc;

	efidrm_probe_fb(sc);
	efidrm_probe_bootgpu(sc);
	if (sc->fb_valid) {
		sc->fb_va = pmap_mapdev_attr(sc->fb.addr, sc->fb.size,
		    VM_MEMATTR_WRITE_COMBINING);
		if (sc->fb_va == NULL)
			printf("efidrm: cannot map the framebuffer WC; "
			    "SETCRTC will fail\n");
	}

	efidrm_kms_init(sc);

	sysctl_ctx_init(&sc->sysctl_ctx);
	sc->sysctl_initialized = true;
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_fb_addr", CTLFLAG_RD, &sc->fb.addr, 0,
	    "EFI framebuffer physical address");
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_fb_size", CTLFLAG_RD, &sc->fb.size, 0,
	    "EFI framebuffer size in bytes");
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_buf_bytes", CTLFLAG_RD, &sc->gem_bytes, 0,
	    "Wired dumb-buffer memory in use, bytes");
	SYSCTL_ADD_U64(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_buf_max", CTLFLAG_RWTUN, &sc->gem_bytes_max, 0,
	    "Limit on wired dumb-buffer memory, bytes");
	SYSCTL_ADD_PROC(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_status", CTLTYPE_STRING | CTLFLAG_RD, sc, 0,
	    efidrm_bootgpu_status_sysctl, "A",
	    "Boot GPU metadata/BAR validation status");
	SYSCTL_ADD_STRING(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_pci", CTLFLAG_RD, sc->bootgpu_pci,
	    sizeof(sc->bootgpu_pci), "Boot GPU PCI segment/bus/device/function");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_flags", CTLFLAG_RD, &sc->bootgpu.flags, 0,
	    "Boot GPU metadata flags");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_bar_valid", CTLFLAG_RD, &sc->bootgpu_bar_valid, 0,
	    "Framebuffer contained in the selected PCI function memory BAR");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_refresh", CTLFLAG_RD, &sc->bootgpu.refresh_millihz, 0,
	    "Inherited firmware refresh in milli-Hz, or zero");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_gop_mode", CTLFLAG_RD, &sc->bootgpu.gop_mode, 0,
	    "Firmware-local GOP mode, or zero when unflagged");
	SYSCTL_ADD_STRING(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_bootgpu_test", CTLFLAG_RD, sc->bootgpu_test,
	    sizeof(sc->bootgpu_test), "Guest-only validation fault injection");
	SYSCTL_ADD_PROC(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_handoff_state", CTLTYPE_STRING | CTLFLAG_RD, sc, 0,
	    efidrm_handoff_state_sysctl, "A", "Serialized display ownership state");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_handoff_requests", CTLFLAG_RD, &sc->handoff_requests, 0,
	    "Display hand-off requests, including refused requests");
	SYSCTL_ADD_UINT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_handoff_quiesces", CTLFLAG_RD, &sc->handoff_quiesces, 0,
	    "Completed efidrm quiescence transitions");
	SYSCTL_ADD_INT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_handoff_error", CTLFLAG_RD, &sc->handoff_error, 0,
	    "Most recent display hand-off result");
	SYSCTL_ADD_INT(&sc->sysctl_ctx, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "efidrm_handoff_delay", CTLFLAG_RW, &sc->handoff_delay, 0,
	    "Guest-only quiescing-window delay in ticks");

	printf("efidrm: /dev/%s ready (native EFI KMS)\n",
	    devtoname(sc->dev));
	return (0);
}

static int
efidrm_unload(void)
{
	struct efidrm_softc *sc = &efidrm_softc;

	if (!sc->locks_initialized)
		return (0);
	sx_xlock(&sc->handoff_lock);
	if (sc->handoff_state != EFIDRM_DISPLAY_EFI_ACTIVE) {
		sx_xunlock(&sc->handoff_lock);
		return (EBUSY);
	}
	mtx_lock(&sc->lock);
	if (sc->open_count != 0 || sc->prime_count != 0) {
		uint32_t opens = sc->open_count, primes = sc->prime_count;

		mtx_unlock(&sc->lock);
		printf("efidrm: unload refused: %u cdev open(s), %u PRIME fd(s)\n",
		    opens, primes);
		sx_xunlock(&sc->handoff_lock);
		return (EBUSY);
	}
	/* Reject an opener that races the actual teardown. */
	sc->unload_pending = true;
	mtx_unlock(&sc->lock);

	/* A failed MOD_LOAD also receives MOD_UNLOAD (kern_module.c), so
	 * every part of cleanup must work for partially initialized state. */
	if (sc->dev != NULL) {
		destroy_dev(sc->dev);
		sc->dev = NULL;
	}
	if (sc->sysctl_initialized) {
		sysctl_ctx_free(&sc->sysctl_ctx);
		sc->sysctl_initialized = false;
	}
	if (sc->locks_initialized) {
		/* Every open and PRIME fd is gone, and their destructors
		 * released all framebuffers and buffers. */
		KASSERT(LIST_EMPTY(&sc->fbs) && sc->cur_fb == NULL,
		    ("efidrm: framebuffers survive the last close"));
		KASSERT(sc->gem_bytes == 0,
		    ("efidrm: buffers survive the last close"));
	}
	if (sc->fb_va != NULL) {
		pmap_unmapdev(sc->fb_va, sc->fb.size);
		sc->fb_va = NULL;
	}
	if (sc->locks_initialized) {
		mtx_destroy(&sc->gem_lock);
		mtx_destroy(&sc->lock);
		sx_xunlock(&sc->handoff_lock);
		sx_destroy(&sc->handoff_lock);
		sc->locks_initialized = false;
	}
	return (0);
}

static int
efidrm_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		return (efidrm_load());
	case MOD_UNLOAD:
		return (efidrm_unload());
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t efidrm_mod = {
	"efidrm",
	efidrm_modevent,
	NULL
};

DECLARE_MODULE(efidrm, efidrm_mod, SI_SUB_DRIVERS, SI_ORDER_MIDDLE);
MODULE_VERSION(efidrm, 1);
MODULE_DEPEND(efidrm, pci, 1, 1, 1);
