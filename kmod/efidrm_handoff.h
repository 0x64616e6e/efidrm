/* SPDX-License-Identifier: BSD-2-Clause */

#ifndef EFIDRM_HANDOFF_H
#define EFIDRM_HANDOFF_H

struct efidrm_handoff_fb {
	uint64_t	addr;
	uint64_t	size;
	uint32_t	width;
	uint32_t	height;
	uint32_t	stride;
};

struct efidrm_handoff_ops {
	int	(*attach)(void *arg, const struct efidrm_handoff_fb *fb,
	    bool *touched);
};

int	efidrm_handoff_request(const struct efidrm_handoff_ops *ops, void *arg);

#endif
