/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/rman.h>
#include <sys/malloc.h>
#include <sys/lock.h>
#include <sys/mutex.h>
#include <sys/conf.h>
#include <sys/linker.h>
#include <sys/sysctl.h>
#include <machine/metadata.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>
#include <vm/vm.h>
#include <vm/pmap.h>

#include "efidrm.h"
#include "este_bootgpu.h"

#define BHYVEFB_VENDOR	0xfb5d
#define BHYVEFB_DEVICE	0x40fb

struct bhyvefb_softc {
	device_t	dev;
	struct resource	*fb;
	int		fb_rid;
	uint64_t	map_size;
	bool		handoff_active;
	struct efidrm_softc kms;
};

static driver_t bhyvefb_driver;
static struct sysctl_ctx_list bhyvefb_sysctl;
static int bhyvefb_enable;
static int bhyvefb_suppress_probe;
static int bhyvefb_fail_before;
static int bhyvefb_fail_reprobe;
static int bhyvefb_fail_after;
static int bhyvefb_touched;
static int bhyvefb_attaches;
static int bhyvefb_native_width;
static int bhyvefb_native_height;
static int bhyvefb_newbus_attempts;
static int bhyvefb_bar_index;
static char bhyvefb_status[64];

static void
bhyvefb_open_release(struct efidrm_softc *sc)
{

	mtx_lock(&sc->lock);
	sc->open_count--;
	mtx_unlock(&sc->lock);
}

static void
bhyvefb_file_dtor(void *data)
{
	struct efidrm_file *ef = data;
	struct efidrm_softc *sc = ef->sc;

	efidrm_auth_close(sc, ef);
	efidrm_event_file_close(sc, ef);
	efidrm_kms_file_close(sc, ef);
	efidrm_gem_file_close(sc, ef);
	free(ef, M_DEVBUF);
	bhyvefb_open_release(sc);
}

static int
bhyvefb_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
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
	error = devfs_set_cdevpriv(ef, bhyvefb_file_dtor);
	if (error != 0) {
		efidrm_auth_close(sc, ef);
		free(ef, M_DEVBUF);
		bhyvefb_open_release(sc);
	}
	return (error);
}

static struct cdevsw bhyvefb_cdevsw = {
	.d_version = D_VERSION_04,
	.d_open = bhyvefb_open,
	.d_read = efidrm_event_read,
	.d_ioctl = efidrm_ioctl,
	.d_poll = efidrm_event_poll,
	.d_mmap_single = efidrm_gem_mmap_single,
	.d_name = "bhyvefb",
};

static int
bhyvefb_probe(device_t dev)
{

	if (pci_get_vendor(dev) != BHYVEFB_VENDOR ||
	    pci_get_device(dev) != BHYVEFB_DEVICE || !bhyvefb_enable ||
	    bhyvefb_suppress_probe)
		return (ENXIO);
	device_set_desc(dev, "Este native bhyve PCI framebuffer");
	return (BUS_PROBE_DEFAULT);
}

static int
bhyvefb_attach(device_t dev)
{
	struct bhyvefb_softc *sc = device_get_softc(dev);

	sc->dev = dev;
	bhyvefb_newbus_attempts++;
	if (bhyvefb_fail_reprobe) {
		strlcpy(bhyvefb_status, "injected-reprobe-failure",
		    sizeof(bhyvefb_status));
		return (ENXIO);
	}
	sc->fb_rid = PCIR_BAR(bhyvefb_bar_index);
	sc->fb = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->fb_rid, RF_ACTIVE);
	if (sc->fb == NULL) {
		device_printf(dev, "cannot allocate framebuffer BAR\n");
		return (ENXIO);
	}
	device_printf(dev, "native PCI framebuffer BAR %d at %#jx (%ju bytes)\n",
	    bhyvefb_bar_index, (uintmax_t)rman_get_start(sc->fb),
	    (uintmax_t)rman_get_size(sc->fb));
	strlcpy(bhyvefb_status, "bar-allocated", sizeof(bhyvefb_status));
	return (0);
}

static int
bhyvefb_detach(device_t dev)
{
	struct bhyvefb_softc *sc = device_get_softc(dev);

	if (sc->handoff_active)
		return (EBUSY);
	if (sc->fb != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->fb_rid, sc->fb);
		sc->fb = NULL;
	}
	return (0);
}

static device_method_t bhyvefb_methods[] = {
	DEVMETHOD(device_probe, bhyvefb_probe),
	DEVMETHOD(device_attach, bhyvefb_attach),
	DEVMETHOD(device_detach, bhyvefb_detach),
	DEVMETHOD(device_shutdown, bus_generic_shutdown),
	DEVMETHOD_END
};

static driver_t bhyvefb_driver = {
	"bhyvefb",
	bhyvefb_methods,
	sizeof(struct bhyvefb_softc),
};

static device_t
bhyvefb_validate_boot(const struct efidrm_handoff_fb *fb, int *matched_bar)
{
	struct este_bootgpu_v1 *raw, metadata;
	enum este_bootgpu_parse_result result;
	device_t dev;
	u_long start, count;
	int bar;

	raw = (struct este_bootgpu_v1 *)preload_search_info(preload_kmdp,
	    MODINFO_METADATA | MODINFOMD_ESTE_BOOTGPU);
	if (raw == NULL) {
		strlcpy(bhyvefb_status, "metadata-absent", sizeof(bhyvefb_status));
		return (NULL);
	}
	result = este_bootgpu_parse(raw, ESTE_BOOTGPU_V1_SIZE, &metadata);
	if (result != ESTE_BOOTGPU_PARSE_OK) {
		strlcpy(bhyvefb_status, "metadata-parse-failed",
		    sizeof(bhyvefb_status));
		return (NULL);
	}
	if ((metadata.flags & ESTE_BOOTGPU_F_PCI_ID) == 0) {
		strlcpy(bhyvefb_status, "metadata-no-pci", sizeof(bhyvefb_status));
		return (NULL);
	}
	dev = pci_find_dbsf(metadata.pci_segment, metadata.pci_bus,
	    metadata.pci_device, metadata.pci_function);
	if (dev == NULL) {
		strlcpy(bhyvefb_status, "pci-device-missing", sizeof(bhyvefb_status));
		return (NULL);
	}
	if (pci_get_vendor(dev) != BHYVEFB_VENDOR ||
	    pci_get_device(dev) != BHYVEFB_DEVICE) {
		strlcpy(bhyvefb_status, "pci-id-mismatch", sizeof(bhyvefb_status));
		return (NULL);
	}
	if (pci_get_domain(dev) != metadata.pci_segment ||
	    pci_get_bus(dev) != metadata.pci_bus ||
	    pci_get_slot(dev) != metadata.pci_device ||
	    pci_get_function(dev) != metadata.pci_function) {
		strlcpy(bhyvefb_status, "bdf-mismatch", sizeof(bhyvefb_status));
		return (NULL);
	}
	for (bar = 0; bar <= PCIR_MAX_BAR_0; bar++) {
		if (bus_get_resource(dev, SYS_RES_MEMORY, PCIR_BAR(bar), &start,
		    &count) == 0 && este_bootgpu_range_contains(start, count,
		    fb->addr, fb->size)) {
			*matched_bar = bar;
			return (dev);
		}
	}
	strlcpy(bhyvefb_status, "bar-containment-failed",
	    sizeof(bhyvefb_status));
	return (NULL);
}

static void
bhyvefb_restore_generic(device_t dev)
{

	bhyvefb_suppress_probe = 1;
	if (device_get_driver(dev) == &bhyvefb_driver)
		(void)device_detach(dev);
	(void)device_probe_and_attach(dev);
	bhyvefb_suppress_probe = 0;
}

static int
bhyvefb_handoff_attach(void *arg, const struct efidrm_handoff_fb *fb,
    bool *touched)
{
	struct bhyvefb_softc *sc;
	struct efidrm_softc *kms;
	device_t dev;
	uint32_t width, height, x, y, *pixels;
	uint64_t row_bytes;
	int bar_index, error;

	(void)arg;
	bhyvefb_attaches++;
	strlcpy(bhyvefb_status, "handoff-attach", sizeof(bhyvefb_status));
	if (bhyvefb_fail_before) {
		strlcpy(bhyvefb_status, "injected-before-failure",
		    sizeof(bhyvefb_status));
		return (ENXIO);
	}
	if (fb == NULL || fb->addr == 0 || fb->size == 0 || fb->width == 0 ||
	    fb->height == 0 || fb->stride < fb->width)
		return (EINVAL);
	dev = bhyvefb_validate_boot(fb, &bar_index);
	if (dev == NULL)
		return (ENODEV);
	bhyvefb_bar_index = bar_index;
	width = fb->width;
	height = fb->height;
	if ((bhyvefb_native_width != 0) != (bhyvefb_native_height != 0))
		return (EINVAL);
	if (bhyvefb_native_width != 0) {
		width = bhyvefb_native_width;
		height = bhyvefb_native_height;
		if (width > fb->width || height > fb->height || width > fb->stride)
			return (EINVAL);
	}
	row_bytes = (uint64_t)fb->stride * sizeof(*pixels);
	if (row_bytes > fb->size || fb->height > fb->size / row_bytes)
		return (EINVAL);

	bus_topo_lock();
	error = device_detach(dev);
	if (error == 0)
		error = device_probe_and_attach(dev);
	if (error != 0 || device_get_driver(dev) != &bhyvefb_driver) {
		snprintf(bhyvefb_status, sizeof(bhyvefb_status),
		    "reprobe-failed-%d", error);
		bhyvefb_restore_generic(dev);
		bus_topo_unlock();
		return (ENXIO);
	}
	sc = device_get_softc(dev);
	if (sc->fb == NULL || !este_bootgpu_range_contains(rman_get_start(sc->fb),
	    rman_get_size(sc->fb), fb->addr, fb->size)) {
		strlcpy(bhyvefb_status, "resource-mismatch", sizeof(bhyvefb_status));
		bhyvefb_restore_generic(dev);
		bus_topo_unlock();
		return (ENODEV);
	}
	bus_topo_unlock();

	*touched = true;
	bhyvefb_touched = 1;
	sc->handoff_active = true;
	kms = &sc->kms;
	memset(kms, 0, sizeof(*kms));
	mtx_init(&kms->lock, "bhyvefb", NULL, MTX_DEF);
	mtx_init(&kms->gem_lock, "bhyvefb gem", NULL, MTX_DEF);
	kms->locks_initialized = true;
	LIST_INIT(&kms->fbs);
	LIST_INIT(&kms->files);
	kms->next_fb_id = 100;
	kms->gem_bytes_max = ptoa((uint64_t)physmem) / 4;
	kms->fb.addr = fb->addr;
	kms->fb.size = fb->size;
	kms->fb.width = width;
	kms->fb.height = height;
	kms->fb.stride = fb->stride;
	kms->fb.mask_red = 0x00ff0000;
	kms->fb.mask_green = 0x0000ff00;
	kms->fb.mask_blue = 0x000000ff;
	kms->fb.mask_reserved = 0xff000000;
	kms->fb_valid = true;
	sc->map_size = rman_get_size(sc->fb);
	kms->fb_va = pmap_mapdev_attr(rman_get_start(sc->fb), sc->map_size,
	    VM_MEMATTR_WRITE_COMBINING);
	if (kms->fb_va == NULL) {
		strlcpy(bhyvefb_status, "framebuffer-map-failed",
		    sizeof(bhyvefb_status));
		return (ENOMEM);
	}
	pixels = kms->fb_va;
	for (y = 0; y < kms->fb.height; y++) {
		for (x = 0; x < kms->fb.width; x++) {
			pixels[(uint64_t)y * kms->fb.stride + x] =
			    (((x / 64) + (y / 64)) & 1) ? 0x006040ff : 0x00ff8000;
		}
	}
	if (bhyvefb_fail_after) {
		strlcpy(bhyvefb_status, "injected-after-failure",
		    sizeof(bhyvefb_status));
		return (ENXIO);
	}
	efidrm_kms_init(kms);
	error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME, &kms->dev,
	    &bhyvefb_cdevsw, 0, UID_ROOT, GID_VIDEO, 0660, "dri/card0");
	if (error != 0) {
		snprintf(bhyvefb_status, sizeof(bhyvefb_status), "cdev-failed-%d",
		    error);
		return (error);
	}
	kms->dev->si_drv1 = kms;
	strlcpy(bhyvefb_status, "kms-ready", sizeof(bhyvefb_status));
	return (0);
}

static const struct efidrm_handoff_ops bhyvefb_handoff_ops = {
	.attach = bhyvefb_handoff_attach,
};

static int
bhyvefb_request_sysctl(SYSCTL_HANDLER_ARGS)
{
	int error, value = 0;

	error = sysctl_handle_int(oidp, &value, 0, req);
	if (error != 0 || req->newptr == NULL)
		return (error);
	if (value != 1)
		return (EINVAL);
	return (efidrm_handoff_request(&bhyvefb_handoff_ops, NULL));
}

static int
bhyvefb_load(void)
{

	TUNABLE_INT_FETCH("hw.bhyvefb.enable", &bhyvefb_enable);
	strlcpy(bhyvefb_status, "idle", sizeof(bhyvefb_status));
	sysctl_ctx_init(&bhyvefb_sysctl);
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_enable", CTLFLAG_RD, &bhyvefb_enable, 0,
	    "Allow controlled bhyvefb probe after vgapci detach");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_fail_before", CTLFLAG_RW, &bhyvefb_fail_before, 0,
	    "Fail before PCI touch");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_fail_reprobe", CTLFLAG_RW, &bhyvefb_fail_reprobe, 0,
	    "Fail after vgapci detach during bhyvefb reprobe");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_fail_after", CTLFLAG_RW, &bhyvefb_fail_after, 0,
	    "Fail after PCI touch");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_touched", CTLFLAG_RD, &bhyvefb_touched, 0,
	    "Native PCI ownership touched the framebuffer");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_attaches", CTLFLAG_RD, &bhyvefb_attaches, 0,
	    "Native PCI attach attempts");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_newbus_attempts", CTLFLAG_RD, &bhyvefb_newbus_attempts, 0,
	    "Actual newbus bhyvefb attach attempts");
	SYSCTL_ADD_STRING(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_status", CTLFLAG_RD, bhyvefb_status,
	    sizeof(bhyvefb_status), "Native PCI hand-off stage/result");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_native_width", CTLFLAG_RW, &bhyvefb_native_width, 0,
	    "Optional native test-mode width");
	SYSCTL_ADD_INT(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_native_height", CTLFLAG_RW, &bhyvefb_native_height, 0,
	    "Optional native test-mode height");
	SYSCTL_ADD_PROC(&bhyvefb_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "bhyvefb_request", CTLTYPE_INT | CTLFLAG_RW, NULL, 0,
	    bhyvefb_request_sysctl, "I", "Request native PCI display hand-off");
	return (0);
}

static int
bhyvefb_unload(void)
{

	sysctl_ctx_free(&bhyvefb_sysctl);
	return (0);
}

static int
bhyvefb_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		return (bhyvefb_load());
	case MOD_UNLOAD:
		return (bhyvefb_unload());
	default:
		return (EOPNOTSUPP);
	}
}

DRIVER_MODULE(bhyvefb, pci, bhyvefb_driver, bhyvefb_modevent, NULL);
MODULE_VERSION(bhyvefb, 1);
MODULE_DEPEND(bhyvefb, pci, 1, 1, 1);
MODULE_DEPEND(bhyvefb, efidrm, 1, 1, 1);
