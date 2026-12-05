/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/rman.h>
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

static int
ellesmere_enabled(void)
{
	int enabled = 0;

	TUNABLE_INT_FETCH("hw.ellesmere.enable", &enabled);
	return (enabled);
}

static int
ellesmere_probe(device_t dev)
{

	if (pci_get_vendor(dev) != ELLESMERE_VENDOR ||
	    pci_get_device(dev) != ELLESMERE_DEVICE || !ellesmere_enabled())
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
	if (sc->vram == NULL)
		return (ENXIO);
	sc->mmio = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->mmio_rid,
	    RF_ACTIVE);
	if (sc->mmio == NULL) {
		bus_release_resource(dev, SYS_RES_MEMORY, sc->vram_rid, sc->vram);
		sc->vram = NULL;
		return (ENXIO);
	}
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

DRIVER_MODULE(ellesmere, pci, ellesmere_driver, 0, 0);
MODULE_DEPEND(ellesmere, pci, 1, 1, 1);
