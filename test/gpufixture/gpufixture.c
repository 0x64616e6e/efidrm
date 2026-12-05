/* SPDX-License-Identifier: BSD-2-Clause */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/sysctl.h>
#include <vm/vm.h>
#include <vm/pmap.h>

#include "../../kmod/efidrm_handoff.h"

static struct sysctl_ctx_list gpufixture_sysctl;
static void *gpufixture_fbva;
static uint64_t gpufixture_fbsize;
static int gpufixture_fail_before;
static int gpufixture_fail_after;
static int gpufixture_touched;
static int gpufixture_attaches;

static int
gpufixture_attach(void *arg, const struct efidrm_handoff_fb *fb, bool *touched)
{
	uint32_t *pixels;
	uint64_t row_bytes;
	uint32_t x, y;

	(void)arg;
	gpufixture_attaches++;
	if (gpufixture_fail_before)
		return (ENXIO);
	if (fb == NULL || fb->addr == 0 || fb->size == 0 || fb->width == 0 ||
	    fb->height == 0 || fb->stride < fb->width)
		return (EINVAL);
	row_bytes = (uint64_t)fb->stride * sizeof(*pixels);
	if (row_bytes > fb->size || fb->height > fb->size / row_bytes)
		return (EINVAL);
	*touched = true;
	gpufixture_touched = 1;
	gpufixture_fbva = pmap_mapdev_attr(fb->addr, fb->size,
	    VM_MEMATTR_WRITE_COMBINING);
	if (gpufixture_fbva == NULL)
		return (ENOMEM);
	gpufixture_fbsize = fb->size;
	pixels = gpufixture_fbva;
	for (y = 0; y < fb->height; y++) {
		for (x = 0; x < fb->width; x++) {
			pixels[(uint64_t)y * fb->stride + x] =
			    (((x / 64) + (y / 64)) & 1) ? 0x006040ff : 0x00ff8000;
		}
	}
	if (gpufixture_fail_after)
		return (ENXIO);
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
	SYSCTL_ADD_PROC(&gpufixture_sysctl, SYSCTL_STATIC_CHILDREN(_hw), OID_AUTO,
	    "gpufixture_request", CTLTYPE_INT | CTLFLAG_RW, NULL, 0,
	    gpufixture_request_sysctl, "I", "Request one display hand-off");
	return (0);
}

static int
gpufixture_unload(void)
{

	if (gpufixture_fbva != NULL)
		return (EBUSY);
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
