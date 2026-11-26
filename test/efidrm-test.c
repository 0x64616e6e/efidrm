/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-test — step-0 smoke test: talk to /dev/dri/card0 through
 * libdrm, the same library wlroots will use.  Expects the efidrm
 * module loaded (kldload efidrm).
 *
 * Build: cc -I/usr/local/include/libdrm -o efidrm-test efidrm-test.c -ldrm
 */

#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>

static const struct {
	int cap;
	const char *name;
	unsigned want;
} caps[] = {
	{ DRM_CAP_DUMB_BUFFER,		"DUMB_BUFFER",		1 },
	{ DRM_CAP_DUMB_PREFERRED_DEPTH,	"DUMB_PREFERRED_DEPTH",	24 },
	{ DRM_CAP_DUMB_PREFER_SHADOW,	"DUMB_PREFER_SHADOW",	1 },
	{ DRM_CAP_PRIME,		"PRIME",		0 },
	{ DRM_CAP_TIMESTAMP_MONOTONIC,	"TIMESTAMP_MONOTONIC",	1 },
	{ DRM_CAP_CURSOR_WIDTH,		"CURSOR_WIDTH",		0 },
	{ DRM_CAP_CURSOR_HEIGHT,	"CURSOR_HEIGHT",	0 },
	{ DRM_CAP_ADDFB2_MODIFIERS,	"ADDFB2_MODIFIERS",	0 },
	{ DRM_CAP_CRTC_IN_VBLANK_EVENT,	"CRTC_IN_VBLANK_EVENT",	1 },
};

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	int fd, fail = 0;
	unsigned i;
	uint64_t val;
	drmVersionPtr v;
	char *busid;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return (1);
	}

	v = drmGetVersion(fd);
	if (v == NULL) {
		perror("drmGetVersion");
		return (1);
	}
	printf("driver %s %d.%d.%d (%s)\n", v->name, v->version_major,
	    v->version_minor, v->version_patchlevel, v->desc);
	fail += v->version_major != 1;
	drmFreeVersion(v);

	busid = drmGetBusid(fd);
	printf("busid %s\n", busid != NULL ? busid : "(null)");
	drmFreeBusid(busid);

	for (i = 0; i < sizeof(caps) / sizeof(caps[0]); i++) {
		if (drmGetCap(fd, caps[i].cap, &val) < 0) {
			printf("cap %-22s query failed\n", caps[i].name);
			fail++;
			continue;
		}
		printf("cap %-22s %-3lu %s\n", caps[i].name, (unsigned long)val,
		    val == caps[i].want ? "ok" : "UNEXPECTED");
		fail += val != caps[i].want;
	}

	/* The two client-cap answers wlroots' startup depends on. */
	fail += drmSetClientCap(fd, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) != 0;
	printf("client cap UNIVERSAL_PLANES accepted\n");
	fail += drmSetClientCap(fd, DRM_CLIENT_CAP_ATOMIC, 1) == 0;
	printf("client cap ATOMIC rejected (wlroots will use legacy)\n");

	close(fd);
	printf(fail == 0 ? "PASS\n" : "FAIL (%d)\n", fail);
	return (fail != 0);
}
