/* SPDX-License-Identifier: BSD-2-Clause */

#ifndef ESTE_BOOTGPU_H
#define ESTE_BOOTGPU_H

#ifdef _KERNEL
#include <sys/param.h>
#include <sys/systm.h>
#else
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#endif

#define MODINFOMD_ESTE_BOOTGPU	0x4553
#define ESTE_BOOTGPU_MAGIC	0x45534750u
#define ESTE_BOOTGPU_VERSION	1u
#define ESTE_BOOTGPU_V1_SIZE	32u

#define ESTE_BOOTGPU_F_PCI_ID	0x00000001u
#define ESTE_BOOTGPU_F_REFRESH	0x00000002u
#define ESTE_BOOTGPU_F_GOP_MODE	0x00000004u
#define ESTE_BOOTGPU_F_KNOWN	0x00000007u

struct este_bootgpu_v1 {
	uint32_t	magic;
	uint16_t	version;
	uint16_t	size;
	uint32_t	flags;
	uint16_t	pci_segment;
	uint8_t		pci_bus;
	uint8_t		pci_device;
	uint8_t		pci_function;
	uint8_t		reserved0;
	uint16_t	reserved1;
	uint32_t	refresh_millihz;
	uint32_t	gop_mode;
	uint32_t	reserved2;
};

_Static_assert(sizeof(struct este_bootgpu_v1) == ESTE_BOOTGPU_V1_SIZE,
    "este_bootgpu_v1 size");
_Static_assert(offsetof(struct este_bootgpu_v1, magic) == 0, "magic offset");
_Static_assert(offsetof(struct este_bootgpu_v1, version) == 4, "version offset");
_Static_assert(offsetof(struct este_bootgpu_v1, size) == 6, "size offset");
_Static_assert(offsetof(struct este_bootgpu_v1, flags) == 8, "flags offset");
_Static_assert(offsetof(struct este_bootgpu_v1, pci_segment) == 12,
    "segment offset");
_Static_assert(offsetof(struct este_bootgpu_v1, pci_bus) == 14, "bus offset");
_Static_assert(offsetof(struct este_bootgpu_v1, pci_device) == 15,
    "device offset");
_Static_assert(offsetof(struct este_bootgpu_v1, pci_function) == 16,
    "function offset");
_Static_assert(offsetof(struct este_bootgpu_v1, reserved0) == 17,
    "reserved0 offset");
_Static_assert(offsetof(struct este_bootgpu_v1, reserved1) == 18,
    "reserved1 offset");
_Static_assert(offsetof(struct este_bootgpu_v1, refresh_millihz) == 20,
    "refresh offset");
_Static_assert(offsetof(struct este_bootgpu_v1, gop_mode) == 24,
    "GOP mode offset");
_Static_assert(offsetof(struct este_bootgpu_v1, reserved2) == 28,
    "reserved2 offset");

enum este_bootgpu_parse_result {
	ESTE_BOOTGPU_PARSE_OK = 0,
	ESTE_BOOTGPU_PARSE_SHORT,
	ESTE_BOOTGPU_PARSE_MAGIC,
	ESTE_BOOTGPU_PARSE_VERSION,
	ESTE_BOOTGPU_PARSE_SIZE,
	ESTE_BOOTGPU_PARSE_FLAGS,
	ESTE_BOOTGPU_PARSE_RESERVED,
	ESTE_BOOTGPU_PARSE_PCI_ID,
	ESTE_BOOTGPU_PARSE_REFRESH,
	ESTE_BOOTGPU_PARSE_GOP_MODE,
};

static inline enum este_bootgpu_parse_result
este_bootgpu_parse(const void *data, size_t length, struct este_bootgpu_v1 *out)
{
	struct este_bootgpu_v1 m;

	if (data == NULL || out == NULL || length < ESTE_BOOTGPU_V1_SIZE)
		return (ESTE_BOOTGPU_PARSE_SHORT);
	memcpy(&m, data, sizeof(m));
	if (m.magic != ESTE_BOOTGPU_MAGIC)
		return (ESTE_BOOTGPU_PARSE_MAGIC);
	if (m.version != ESTE_BOOTGPU_VERSION)
		return (ESTE_BOOTGPU_PARSE_VERSION);
	if (m.size < ESTE_BOOTGPU_V1_SIZE)
		return (ESTE_BOOTGPU_PARSE_SIZE);
	if ((m.flags & ~ESTE_BOOTGPU_F_KNOWN) != 0)
		return (ESTE_BOOTGPU_PARSE_FLAGS);
	if (m.reserved0 != 0 || m.reserved1 != 0 || m.reserved2 != 0)
		return (ESTE_BOOTGPU_PARSE_RESERVED);
	if ((m.flags & ESTE_BOOTGPU_F_PCI_ID) != 0) {
		if (m.pci_device > 31 || m.pci_function > 7)
			return (ESTE_BOOTGPU_PARSE_PCI_ID);
	} else if (m.pci_segment != 0 || m.pci_bus != 0 || m.pci_device != 0 ||
	    m.pci_function != 0) {
		return (ESTE_BOOTGPU_PARSE_PCI_ID);
	}
	if (((m.flags & ESTE_BOOTGPU_F_REFRESH) != 0) ==
	    (m.refresh_millihz == 0))
		return (ESTE_BOOTGPU_PARSE_REFRESH);
	if ((m.flags & ESTE_BOOTGPU_F_GOP_MODE) == 0 && m.gop_mode != 0)
		return (ESTE_BOOTGPU_PARSE_GOP_MODE);
	*out = m;
	return (ESTE_BOOTGPU_PARSE_OK);
}

static inline bool
este_bootgpu_range_contains(uint64_t bar_addr, uint64_t bar_size,
    uint64_t fb_addr, uint64_t fb_size)
{
	uint64_t bar_end, fb_end;

	if (bar_addr == 0 || bar_size == 0 || fb_addr == 0 || fb_size == 0)
		return (false);
	if (bar_addr > UINT64_MAX - bar_size || fb_addr > UINT64_MAX - fb_size)
		return (false);
	bar_end = bar_addr + bar_size;
	fb_end = fb_addr + fb_size;
	return (fb_addr >= bar_addr && fb_end <= bar_end);
}

static inline const char *
este_bootgpu_parse_name(enum este_bootgpu_parse_result result)
{
	static const char *const names[] = {
		"valid", "short", "magic", "version", "size", "flags",
		"reserved", "pci-id", "refresh", "gop-mode"
	};

	if ((unsigned int)result >= sizeof(names) / sizeof(names[0]))
		return ("unknown");
	return (names[result]);
}

#endif
