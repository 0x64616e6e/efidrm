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

#define BHYVEFB_VENDOR	0xfb5d
#define BHYVEFB_DEVICE	0x40fb

struct bhyvefb_softc {
	device_t	dev;
	struct resource	*fb;
	int		fb_rid;
};

static int
bhyvefb_enabled(void)
{
	int enabled = 0;

	TUNABLE_INT_FETCH("hw.bhyvefb.enable", &enabled);
	return (enabled);
}

static int
bhyvefb_probe(device_t dev)
{

	if (pci_get_vendor(dev) != BHYVEFB_VENDOR ||
	    pci_get_device(dev) != BHYVEFB_DEVICE || !bhyvefb_enabled())
		return (ENXIO);
	device_set_desc(dev, "Este native bhyve PCI framebuffer");
	return (BUS_PROBE_DEFAULT);
}

static int
bhyvefb_attach(device_t dev)
{
	struct bhyvefb_softc *sc = device_get_softc(dev);

	sc->dev = dev;
	sc->fb_rid = PCIR_BAR(0);
	sc->fb = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->fb_rid, RF_ACTIVE);
	if (sc->fb == NULL) {
		device_printf(dev, "cannot allocate framebuffer BAR\n");
		return (ENXIO);
	}
	device_printf(dev, "native PCI framebuffer BAR at %#jx (%ju bytes)\n",
	    (uintmax_t)rman_get_start(sc->fb),
	    (uintmax_t)rman_get_size(sc->fb));
	return (0);
}

static int
bhyvefb_detach(device_t dev)
{
	struct bhyvefb_softc *sc = device_get_softc(dev);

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

DRIVER_MODULE(bhyvefb, pci, bhyvefb_driver, 0, 0);
MODULE_DEPEND(bhyvefb, pci, 1, 1, 1);
