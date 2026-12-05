/* SPDX-License-Identifier: BSD-2-Clause */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "este_bootgpu.h"

static int checks, failures;

#define CHECK(cond, name) do {						\
	checks++;							\
	if (cond)							\
		printf("ok    %s\n", name);				\
	else {								\
		printf("FAIL  %s\n", name);				\
		failures++;						\
	}								\
} while (0)

static struct este_bootgpu_v1
valid(void)
{
	struct este_bootgpu_v1 m;

	memset(&m, 0, sizeof(m));
	m.magic = ESTE_BOOTGPU_MAGIC;
	m.version = ESTE_BOOTGPU_VERSION;
	m.size = sizeof(m);
	m.flags = ESTE_BOOTGPU_F_KNOWN;
	m.pci_segment = 2;
	m.pci_bus = 3;
	m.pci_device = 4;
	m.pci_function = 5;
	m.refresh_millihz = 120000;
	m.gop_mode = 0;
	return (m);
}

static void
reject(struct este_bootgpu_v1 m, enum este_bootgpu_parse_result expected,
    const char *name)
{
	struct este_bootgpu_v1 out;
	unsigned char untouched[sizeof(out)];

	memset(&out, 0xa5, sizeof(out));
	memset(untouched, 0xa5, sizeof(untouched));
	CHECK(este_bootgpu_parse(&m, sizeof(m), &out) == expected &&
	    memcmp(&out, untouched, sizeof(out)) == 0, name);
}

int
main(void)
{
	struct este_bootgpu_v1 m, out;
	unsigned char extended[48];

	m = valid();
	memset(&out, 0, sizeof(out));
	CHECK(este_bootgpu_parse(&m, sizeof(m), &out) == ESTE_BOOTGPU_PARSE_OK,
	    "valid metadata");
	CHECK(out.pci_segment == 2 && out.pci_bus == 3 && out.pci_device == 4 &&
	    out.pci_function == 5, "PCI identity survives parsing");
	CHECK(out.refresh_millihz == 120000 && out.gop_mode == 0,
	    "refresh and mode zero survive parsing");

	memset(extended, 0xa5, sizeof(extended));
	memcpy(extended, &m, sizeof(m));
	((struct este_bootgpu_v1 *)extended)->size = sizeof(extended);
	CHECK(este_bootgpu_parse(extended, sizeof(extended), &out) ==
	    ESTE_BOOTGPU_PARSE_OK, "trailing version-1 bytes are ignored");
	CHECK(este_bootgpu_parse(&m, sizeof(m) - 1, &out) ==
	    ESTE_BOOTGPU_PARSE_SHORT, "short prefix");

	m = valid(); m.magic++;
	reject(m, ESTE_BOOTGPU_PARSE_MAGIC, "bad magic");
	m = valid(); m.version++;
	reject(m, ESTE_BOOTGPU_PARSE_VERSION, "bad version");
	m = valid(); m.size = 31;
	reject(m, ESTE_BOOTGPU_PARSE_SIZE, "short declared size");
	m = valid(); m.flags |= 0x80;
	reject(m, ESTE_BOOTGPU_PARSE_FLAGS, "unknown flags");
	m = valid(); m.reserved0 = 1;
	reject(m, ESTE_BOOTGPU_PARSE_RESERVED, "reserved0");
	m = valid(); m.reserved1 = 1;
	reject(m, ESTE_BOOTGPU_PARSE_RESERVED, "reserved1");
	m = valid(); m.reserved2 = 1;
	reject(m, ESTE_BOOTGPU_PARSE_RESERVED, "reserved2");
	m = valid(); m.pci_device = 32;
	reject(m, ESTE_BOOTGPU_PARSE_PCI_ID, "device 32");
	m = valid(); m.pci_function = 8;
	reject(m, ESTE_BOOTGPU_PARSE_PCI_ID, "function 8");
	m = valid(); m.flags &= ~ESTE_BOOTGPU_F_PCI_ID;
	reject(m, ESTE_BOOTGPU_PARSE_PCI_ID, "identity without PCI flag");
	m = valid(); m.refresh_millihz = 0;
	reject(m, ESTE_BOOTGPU_PARSE_REFRESH, "refresh flag with zero");
	m = valid(); m.flags &= ~ESTE_BOOTGPU_F_REFRESH;
	reject(m, ESTE_BOOTGPU_PARSE_REFRESH, "refresh without flag");
	m = valid(); m.flags &= ~ESTE_BOOTGPU_F_GOP_MODE; m.gop_mode = 1;
	reject(m, ESTE_BOOTGPU_PARSE_GOP_MODE, "mode without flag");

	m = valid();
	m.flags = 0;
	m.pci_segment = m.pci_bus = m.pci_device = m.pci_function = 0;
	m.refresh_millihz = 0;
	m.gop_mode = 0;
	CHECK(este_bootgpu_parse(&m, sizeof(m), &out) == ESTE_BOOTGPU_PARSE_OK,
	    "valid metadata without optional flags");

	CHECK(este_bootgpu_range_contains(0x1000, 0x1000, 0x1000, 0x1000),
	    "complete BAR containment");
	CHECK(este_bootgpu_range_contains(0x1000, 0x1000, 0x1800, 0x800),
	    "contained subrange at BAR end");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0x1800, 0x801),
	    "straddling BAR end");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0xfff, 1),
	    "below BAR");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0xfff, 2),
	    "straddling BAR start");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0x2000, 1),
	    "above BAR");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0, 1),
	    "zero framebuffer address");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, 0x1000, 0),
	    "zero framebuffer size");
	CHECK(!este_bootgpu_range_contains(0, 0x1000, 0x1000, 1),
	    "zero BAR address");
	CHECK(!este_bootgpu_range_contains(0x1000, 0, 0x1000, 1),
	    "zero BAR size");
	CHECK(!este_bootgpu_range_contains(0x1000, 0x1000, UINT64_MAX, 2),
	    "framebuffer range overflow");
	CHECK(!este_bootgpu_range_contains(UINT64_MAX - 1, 4, UINT64_MAX - 1, 1),
	    "BAR range overflow");

	printf("efidrm-bootgpu-test: %d checks, %d failures\n", checks, failures);
	return (failures != 0);
}
