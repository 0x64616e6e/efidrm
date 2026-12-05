/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/conf.h>
#include <sys/sysctl.h>
#include <vm/vm.h>
#include <vm/pmap.h>

#include "efidrm.h"

static struct sysctl_ctx_list gpufixture_sysctl;
static struct efidrm_softc fixture;
static int gpufixture_fail_before;
static int gpufixture_fail_after;
static int gpufixture_touched;
static int gpufixture_attaches;
static int gpufixture_native_width;
static int gpufixture_native_height;

static void
gpufixture_open_release(struct efidrm_softc *sc)
{

	mtx_lock(&sc->lock);
	sc->open_count--;
	mtx_unlock(&sc->lock);
}

static void
gpufixture_file_dtor(void *data)
{
	struct efidrm_file *ef = data;
	struct efidrm_softc *sc = ef->sc;

	efidrm_auth_close(sc, ef);
	efidrm_event_file_close(sc, ef);
	efidrm_kms_file_close(sc, ef);
	efidrm_gem_file_close(sc, ef);
	free(ef, M_DEVBUF);
	gpufixture_open_release(sc);
}

static int
gpufixture_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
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
	if (sc->unload_pending) {
		mtx_unlock(&sc->lock);
		free(ef, M_DEVBUF);
		return (EBUSY);
	}
	sc->open_count++;
	mtx_unlock(&sc->lock);
	efidrm_auth_open(sc, ef, td);
	error = devfs_set_cdevpriv(ef, gpufixture_file_dtor);
	if (error != 0) {
		efidrm_auth_close(sc, ef);
		free(ef, M_DEVBUF);
		gpufixture_open_release(sc);
	}
	return (error);
}

static struct cdevsw gpufixture_cdevsw = {
	.d_version = D_VERSION_04,
	.d_open = gpufixture_open,
	.d_read = efidrm_event_read,
	.d_ioctl = efidrm_ioctl,
	.d_poll = efidrm_event_poll,
	.d_mmap_single = efidrm_gem_mmap_single,
	.d_name = "gpufixture",
};

static int
gpufixture_attach(void *arg, const struct efidrm_handoff_fb *fb, bool *touched)
{
	struct efidrm_softc *sc = &fixture;
	uint32_t *pixels;
	uint64_t row_bytes;
	uint32_t x, y, width, height;
	int error;

	(void)arg;
	gpufixture_attaches++;
	if (gpufixture_fail_before)
		return (ENXIO);
	if (fb == NULL || fb->addr == 0 || fb->size == 0 || fb->width == 0 ||
	    fb->height == 0 || fb->stride < fb->width)
		return (EINVAL);
	width = fb->width;
	height = fb->height;
	if ((gpufixture_native_width != 0) != (gpufixture_native_height != 0))
		return (EINVAL);
	if (gpufixture_native_width != 0) {
		width = gpufixture_native_width;
		height = gpufixture_native_height;
		if (width > fb->width || height > fb->height || width > fb->stride)
			return (EINVAL);
	}
	row_bytes = (uint64_t)fb->stride * sizeof(*pixels);
	if (row_bytes > fb->size || fb->height > fb->size / row_bytes)
		return (EINVAL);
	memset(sc, 0, sizeof(*sc));
	mtx_init(&sc->lock, "gpufixture", NULL, MTX_DEF);
	mtx_init(&sc->gem_lock, "gpufixture gem", NULL, MTX_DEF);
	sc->locks_initialized = true;
	LIST_INIT(&sc->fbs);
	LIST_INIT(&sc->files);
	sc->next_fb_id = 100;
	sc->gem_bytes_max = ptoa((uint64_t)physmem) / 4;
	sc->fb.addr = fb->addr;
	sc->fb.size = fb->size;
	sc->fb.width = width;
	sc->fb.height = height;
	sc->fb.stride = fb->stride;
	sc->fb.mask_red = 0x00ff0000;
	sc->fb.mask_green = 0x0000ff00;
	sc->fb.mask_blue = 0x000000ff;
	sc->fb.mask_reserved = 0xff000000;
	sc->fb_valid = true;
	*touched = true;
	gpufixture_touched = 1;
	sc->fb_va = pmap_mapdev_attr(sc->fb.addr, sc->fb.size,
	    VM_MEMATTR_WRITE_COMBINING);
	if (sc->fb_va == NULL)
		return (ENOMEM);
	pixels = sc->fb_va;
	for (y = 0; y < sc->fb.height; y++) {
		for (x = 0; x < sc->fb.width; x++) {
			pixels[(uint64_t)y * sc->fb.stride + x] =
			    (((x / 64) + (y / 64)) & 1) ? 0x006040ff : 0x00ff8000;
		}
	}
	if (gpufixture_fail_after)
		return (ENXIO);
	efidrm_kms_init(sc);
	error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME, &sc->dev,
	    &gpufixture_cdevsw, 0, UID_ROOT, GID_VIDEO, 0660, "dri/card0");
	if (error != 0)
		return (error);
	sc->dev->si_drv1 = sc;
	return (0);
}

static const struct efidrm_handoff_ops gpufixture_ops = {
	.attach = gpufixture_attach,
};

static int
gpufixture_request_sysctl(SYSCTL_HANDLER_ARGS)
{
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	return (efidrm_handoff_request(&gpufixture_ops, NULL));
}

static int
gpufixture_load(void)
{

	sysctl_ctx_init(&gpufixture_sysctl);
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_fail_before", CTLFLAG_RW, &gpufixture_fail_before, 0,
	    "Fail before the simulated point of no return");
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_fail_after", CTLFLAG_RW, &gpufixture_fail_after, 0,
	    "Fail after the simulated point of no return");
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_touched", CTLFLAG_RD, &gpufixture_touched, 0,
	    "Simulated native ownership touched the framebuffer");
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_attaches", CTLFLAG_RD, &gpufixture_attaches, 0,
	    "Native fixture attach attempts");
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_native_width", CTLFLAG_RW, &gpufixture_native_width, 0,
	    "Optional native test-mode width");
	SYSCTL_ADD_INT(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_native_height", CTLFLAG_RW, &gpufixture_native_height, 0,
	    "Optional native test-mode height");
	SYSCTL_ADD_PROC(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_request", CTLTYPE_INT | CTLFLAG_RW, NULL, 0,
	    gpufixture_request_sysctl, "I", "Request one display hand-off");
	return (0);
}

static int
gpufixture_unload(void)
{
	struct efidrm_softc *sc = &fixture;

	if (sc->dev == NULL && sc->fb_va != NULL)
		return (EBUSY);
	if (sc->locks_initialized &&
	    (sc->open_count != 0 || sc->prime_count != 0 || sc->gem_bytes != 0))
		return (EBUSY);
	if (sc->dev != NULL) {
		destroy_dev(sc->dev);
		sc->dev = NULL;
	}
	if (sc->fb_va != NULL) {
		pmap_unmapdev(sc->fb_va, sc->fb.size);
		sc->fb_va = NULL;
	}
	if (sc->locks_initialized) {
		mtx_destroy(&sc->gem_lock);
		mtx_destroy(&sc->lock);
		sc->locks_initialized = false;
	}
	sysctl_ctx_free(&gpufixture_sysctl);
	return (0);
}

static int
gpufixture_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		return (gpufixture_load());
	case MOD_UNLOAD:
		return (gpufixture_unload());
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t gpufixture_mod = {
	"gpufixture",
	gpufixture_modevent,
	NULL
};

DECLARE_MODULE(gpufixture, gpufixture_mod, SI_SUB_KLD, SI_ORDER_MIDDLE);
MODULE_VERSION(gpufixture, 1);
MODULE_DEPEND(gpufixture, efidrm, 1, 1, 1);
