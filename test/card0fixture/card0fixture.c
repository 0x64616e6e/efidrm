/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * Reserve /dev/dri/card0 without a display, framebuffer, ioctl, or mmap.
 * This is the safe collision fixture for efidrm's load-refusal path.
 */

#include <sys/param.h>
#include <sys/module.h>
#include <sys/kernel.h>
#include <sys/systm.h>
#include <sys/conf.h>

static struct cdev *card0fixture_dev;

static int
card0fixture_open(struct cdev *dev, int oflags, int devtype, struct thread *td)
{

	return (EBUSY);
}

static struct cdevsw card0fixture_cdevsw = {
	.d_version = D_VERSION_04,
	.d_open = card0fixture_open,
	.d_name = "card0fixture",
};

static int
card0fixture_load(void)
{
	int error;

	error = make_dev_p(MAKEDEV_WAITOK | MAKEDEV_CHECKNAME,
	    &card0fixture_dev, &card0fixture_cdevsw, 0, UID_ROOT, GID_WHEEL,
	    0600, "dri/card0");
	if (error != 0)
		return (error);
	printf("card0fixture: /dev/dri/card0 reserved; no display backing\n");
	return (0);
}

static int
card0fixture_unload(void)
{

	if (card0fixture_dev != NULL) {
		destroy_dev(card0fixture_dev);
		card0fixture_dev = NULL;
	}
	return (0);
}

static int
card0fixture_modevent(module_t mod, int type, void *arg)
{

	switch (type) {
	case MOD_LOAD:
		return (card0fixture_load());
	case MOD_UNLOAD:
		return (card0fixture_unload());
	default:
		return (EOPNOTSUPP);
	}
}

static moduledata_t card0fixture_mod = {
	"card0fixture",
	card0fixture_modevent,
	NULL
};

DECLARE_MODULE(card0fixture, card0fixture_mod, SI_SUB_KLD, SI_ORDER_MIDDLE);
MODULE_VERSION(card0fixture, 1);
