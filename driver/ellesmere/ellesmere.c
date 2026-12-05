/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/rman.h>
#include <sys/sysctl.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#define ELLESMERE_VENDOR	0x1002
#define ELLESMERE_DEVICE	0x6fdf
#define ELLESMERE_VRAM_BAR	0
#define ELLESMERE_MMIO_BAR	5

struct ellesmere_softc {
	device_t	dev;
	struct resource	*vram;
	struct resource	*mmio;
	int		vram_rid;
	int		mmio_rid;
};

static int ellesmere_enable;
static int ellesmere_attaches;
static int ellesmere_detaches;
static int ellesmere_failures;
static char ellesmere_status[64];
static struct sysctl_ctx_list ellesmere_sysctl;

static int
ellesmere_probe(device_t dev)
{

	if (pci_get_vendor(dev) != ELLESMERE_VENDOR ||
	    pci_get_device(dev) != ELLESMERE_DEVICE || !ellesmere_enable)
		return (ENXIO);
	device_set_desc(dev, "Este native AMD Ellesmere display engine");
	return (BUS_PROBE_DEFAULT);
}

static int
ellesmere_attach(device_t dev)
{
	struct ellesmere_softc *sc = device_get_softc(dev);

	sc->dev = dev;
	sc->vram_rid = PCIR_BAR(ELLESMERE_VRAM_BAR);
	sc->mmio_rid = PCIR_BAR(ELLESMERE_MMIO_BAR);
	sc->vram = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->vram_rid,
	    RF_ACTIVE);
	if (sc->vram == NULL) {
		ellesmere_failures++;
		strlcpy(ellesmere_status, "vram-bar-unavailable",
		    sizeof(ellesmere_status));
		return (ENXIO);
	}
	sc->mmio = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->mmio_rid,
	    RF_ACTIVE);
	if (sc->mmio == NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->vram_rid, sc->vram);
		sc->vram = NULL;
		ellesmere_failures++;
		strlcpy(ellesmere_status, "mmio-bar-unavailable",
		    sizeof(ellesmere_status));
		return (ENXIO);
	}
	ellesmere_attaches++;
	strlcpy(ellesmere_status, "resource-only", sizeof(ellesmere_status));
	device_printf(dev, "Ellesmere VRAM BAR at %#jx (%ju bytes), MMIO BAR at "
	    "%#jx (%ju bytes)\n", (uintmax_t)rman_get_start(sc->vram),
	    (uintmax_t)rman_get_size(sc->vram),
	    (uintmax_t)rman_get_start(sc->mmio),
	    (uintmax_t)rman_get_size(sc->mmio));
	return (0);
}

static int
ellesmere_detach(device_t dev)
{
	struct ellesmere_softc *sc = device_get_softc(dev);

	if (sc->mmio != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->mmio_rid, sc->mmio);
		sc->mmio = NULL;
	}
	if (sc->vram != NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->vram_rid, sc->vram);
		sc->vram = NULL;
	}
	ellesmere_detaches++;
	strlcpy(ellesmere_status, "detached", sizeof(ellesmere_status));
	return (0);
}

static device_method_t ellesmere_methods[] = {
	DEVMETHOD(device_probe, ellesmere_probe),
	DEVMETHOD(device_attach, ellesmere_attach),
	DEVMETHOD(device_detach, ellesmere_detach),
	DEVMETHOD(device_shutdown, bus_generic_shutdown),
	DEVMETHOD_END
};

static driver_t ellesmere_driver = {
	"ellesmere",
	ellesmere_methods,
	sizeof(struct ellesmere_softc),
};

static int
ellesmere_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		TUNABLE_INT_FETCH("hw.ellesmere.enable", &ellesmere_enable);
		ellesmere_attaches = 0;
		ellesmere_detaches = 0;
		ellesmere_failures = 0;
		strlcpy(ellesmere_status, "idle", sizeof(ellesmere_status));
		sysctl_ctx_init(&ellesmere_sysctl);
		SYSCTL_ADD_INT(&ellesmere_sysctl, SYSCTL_STATIC_CHILDREN(_hw),
		    OID_AUTO, "ellesmere_enable", CTLFLAG_RW, &ellesmere_enable, 0,
		    "Allow Ellesmere resource-only PCI probe");
		SYSCTL_ADD_INT(&ellesmere_sysctl, SYSCTL_STATIC_CHILDREN(_hw),
		    OID_AUTO, "ellesmere_attaches", CTLFLAG_RD, &ellesmere_attaches,
		    0, "Successful Ellesmere resource-only attaches");
		SYSCTL_ADD_INT(&ellesmere_sysctl, SYSCTL_STATIC_CHILDREN(_hw),
		    OID_AUTO, "ellesmere_detaches", CTLFLAG_RD, &ellesmere_detaches,
		    0, "Ellesmere resource-only detaches");
		SYSCTL_ADD_INT(&ellesmere_sysctl, SYSCTL_STATIC_CHILDREN(_hw),
		    OID_AUTO, "ellesmere_failures", CTLFLAG_RD, &ellesmere_failures,
		    0, "Ellesmere resource allocation failures");
		SYSCTL_ADD_STRING(&ellesmere_sysctl, SYSCTL_STATIC_CHILDREN(_hw),
		    OID_AUTO, "ellesmere_status", CTLFLAG_RD, ellesmere_status,
		    sizeof(ellesmere_status), "Ellesmere resource-only state");
		return (0);
	case MOD_UNLOAD:
		sysctl_ctx_free(&ellesmere_sysctl);
		return (0);
	default:
		return (EOPNOTSUPP);
	}
}

DRIVER_MODULE(ellesmere, pci, ellesmere_driver, ellesmere_modevent, NULL);
MODULE_VERSION(ellesmere, 1);
MODULE_DEPEND(ellesmere, pci, 1, 1, 1);
