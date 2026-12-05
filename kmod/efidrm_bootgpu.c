/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/linker.h>
#include <sys/rman.h>
#include <sys/systm.h>
#include <machine/metadata.h>
#include <machine/resource.h>
#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "efidrm.h"

void
efidrm_probe_bootgpu(struct efidrm_softc *sc)
{
	enum este_bootgpu_parse_result result;
	struct este_bootgpu_v1 *raw;
	device_t dev;
	int bar;

	memset(&sc->bootgpu, 0, sizeof(sc->bootgpu));
	sc->bootgpu_bar_valid = 0;
	sc->bootgpu_pci[0] = '\0';
	strlcpy(sc->bootgpu_status, "absent", sizeof(sc->bootgpu_status));
	raw = (struct este_bootgpu_v1 *)preload_search_info(preload_kmdp,
	    MODINFO_METADATA | MODINFOMD_ESTE_BOOTGPU);
	if (raw == NULL)
		return;
	result = este_bootgpu_parse(raw, ESTE_BOOTGPU_V1_SIZE, &sc->bootgpu);
	if (result != ESTE_BOOTGPU_PARSE_OK) {
		strlcpy(sc->bootgpu_status, este_bootgpu_parse_name(result),
		    sizeof(sc->bootgpu_status));
		return;
	}
	if ((sc->bootgpu.flags & ESTE_BOOTGPU_F_PCI_ID) == 0) {
		strlcpy(sc->bootgpu_status, "no-pci-id",
		    sizeof(sc->bootgpu_status));
		return;
	}
	snprintf(sc->bootgpu_pci, sizeof(sc->bootgpu_pci), "%04x:%02x:%02x.%u",
	    sc->bootgpu.pci_segment, sc->bootgpu.pci_bus, sc->bootgpu.pci_device,
	    sc->bootgpu.pci_function);
	if (!sc->fb_valid) {
		strlcpy(sc->bootgpu_status, "no-fb", sizeof(sc->bootgpu_status));
		return;
	}
	if (strcmp(sc->bootgpu_test, "outside-bar") == 0) {
		strlcpy(sc->bootgpu_status, "forced-outside-bar",
		    sizeof(sc->bootgpu_status));
		return;
	}
	dev = pci_find_dbsf(sc->bootgpu.pci_segment, sc->bootgpu.pci_bus,
	    sc->bootgpu.pci_device, sc->bootgpu.pci_function);
	if (dev == NULL) {
		strlcpy(sc->bootgpu_status, "no-device",
		    sizeof(sc->bootgpu_status));
		return;
	}
	for (bar = 0; bar <= PCIR_MAX_BAR_0; bar++) {
		u_long start, count;

		if (bus_get_resource(dev, SYS_RES_MEMORY, PCIR_BAR(bar), &start,
		    &count) != 0)
			continue;
		if (este_bootgpu_range_contains(start, count, sc->fb.addr,
		    sc->fb.size)) {
			sc->bootgpu_bar_valid = 1;
			strlcpy(sc->bootgpu_status, "valid",
			    sizeof(sc->bootgpu_status));
			break;
		}
	}
	if (!sc->bootgpu_bar_valid)
		strlcpy(sc->bootgpu_status, "outside-bar",
		    sizeof(sc->bootgpu_status));
}

int
efidrm_bootgpu_status_sysctl(SYSCTL_HANDLER_ARGS)
{
	struct efidrm_softc *sc = arg1;

	efidrm_probe_bootgpu(sc);
	return (sysctl_handle_string(oidp, sc->bootgpu_status,
	    sizeof(sc->bootgpu_status), req));
}
