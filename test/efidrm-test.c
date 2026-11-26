/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-test — read-only startup/ABI smoke test through libdrm, the
 * same library wlroots uses.  Covers identity, capabilities, allocator
 * reopen, mode objects, plane type and cursor hiding.  Expects efidrm
 * loaded (kldload efidrm).
 *
 * Build: cc -I/usr/local/include/libdrm -o efidrm-test efidrm-test.c -ldrm
 */

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static const struct {
	int cap;
	const char *name;
	unsigned want;
} caps[] = {
	{ DRM_CAP_DUMB_BUFFER,		"DUMB_BUFFER",		1 },
	{ DRM_CAP_DUMB_PREFERRED_DEPTH,	"DUMB_PREFERRED_DEPTH",	24 },
	{ DRM_CAP_DUMB_PREFER_SHADOW,	"DUMB_PREFER_SHADOW",	1 },
	{ DRM_CAP_PRIME,		"PRIME",		3 },
	{ DRM_CAP_TIMESTAMP_MONOTONIC,	"TIMESTAMP_MONOTONIC",	1 },
	{ DRM_CAP_CURSOR_WIDTH,		"CURSOR_WIDTH",		0 },
	{ DRM_CAP_CURSOR_HEIGHT,	"CURSOR_HEIGHT",	0 },
	{ DRM_CAP_ADDFB2_MODIFIERS,	"ADDFB2_MODIFIERS",	0 },
	{ DRM_CAP_CRTC_IN_VBLANK_EVENT,	"CRTC_IN_VBLANK_EVENT",	1 },
};

static int
check_plane(int fd)
{
	drmModePlaneResPtr res;
	drmModePlanePtr plane;
	drmModeObjectProperties *props, *any;
	drmModePropertyPtr type = NULL;
	uint32_t i;
	int fail = 0;

	res = drmModeGetPlaneResources(fd);
	if (res == NULL || res->count_planes != 1)
		return (1);
	plane = drmModeGetPlane(fd, res->planes[0]);
	props = drmModeObjectGetProperties(fd, res->planes[0],
	    DRM_MODE_OBJECT_PLANE);
	any = drmModeObjectGetProperties(fd, res->planes[0],
	    DRM_MODE_OBJECT_ANY);
	if (plane == NULL || props == NULL || any == NULL ||
	    props->count_props != 1 || any->count_props != 1) {
		fail = 1;
		goto out;
	}
	for (i = 0; i < props->count_props; i++) {
		drmModePropertyPtr p = drmModeGetProperty(fd, props->props[i]);

		if (p != NULL && strcmp(p->name, "type") == 0) {
			type = p;
			break;
		}
		if (p != NULL)
			drmModeFreeProperty(p);
	}
	if (type == NULL || props->props[0] != any->props[0] ||
	    props->prop_values[0] != DRM_PLANE_TYPE_PRIMARY ||
	    any->prop_values[0] != DRM_PLANE_TYPE_PRIMARY ||
	    (type->flags & DRM_MODE_PROP_IMMUTABLE) == 0)
		fail = 1;
out:
	printf("plane type PRIMARY immutable via PLANE/ANY: %s\n",
	    fail ? "FAIL" : "ok");
	if (type != NULL)
		drmModeFreeProperty(type);
	if (any != NULL)
		drmModeFreeObjectProperties(any);
	if (props != NULL)
		drmModeFreeObjectProperties(props);
	if (plane != NULL)
		drmModeFreePlane(plane);
	drmModeFreePlaneResources(res);
	return (fail);
}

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

	{
		drm_magic_t magic;
		uint32_t lessee_id;
		int lease_fd, fd2;

		lease_fd = drmModeCreateLease(fd, NULL, 0, O_CLOEXEC, &lessee_id);
		fail += lease_fd != -EOPNOTSUPP;
		if (lease_fd >= 0)
			close(lease_fd);
		fd2 = open(path, O_RDWR | O_CLOEXEC);
		fail += fd2 < 0 || drmGetMagic(fd2, &magic) != 0 ||
		    drmAuthMagic(fd, magic) != 0;
		printf("allocator reopen: lease refused, magic auth %s\n",
		    fd2 >= 0 ? "ok" : "open failed");
		if (fd2 >= 0)
			close(fd2);
	}

	/* Step 1: the mode-object model, no modetest needed. */
	drmModeResPtr res = drmModeGetResources(fd);
	if (res == NULL) {
		printf("GETRESOURCES failed\n");
		fail++;
	} else {
		printf("resources: %d crtc %d conn %d enc %d fb\n",
		    res->count_crtcs, res->count_connectors,
		    res->count_encoders, res->count_fbs);
		fail += res->count_crtcs != 1 || res->count_connectors != 1 ||
		    res->count_encoders != 1 || res->count_fbs != 0;

		drmModeConnectorPtr c = drmModeGetConnector(fd,
		    res->connectors[0]);
		if (c == NULL) {
			printf("GETCONNECTOR failed\n");
			fail++;
		} else {
			printf("connector %d: %s, %d mode(s), %d prop(s), %dmm\n",
			    c->connector_id,
			    c->connection == DRM_MODE_CONNECTED ?
			    "connected" : "not-connected",
			    c->count_modes, c->count_props, c->mmWidth);
			fail += c->connection != DRM_MODE_CONNECTED ||
			    c->count_modes != 1 || c->count_props != 1;
			if (c->count_modes == 1) {
				printf("mode %s %dx%d@%d\n",
				    c->modes[0].name, c->modes[0].hdisplay,
				    c->modes[0].vdisplay, c->modes[0].vrefresh);
				fail += c->modes[0].hdisplay == 0 ||
				    c->modes[0].vrefresh != 60;
			}
			drmModeFreeConnector(c);
		}
		drmModeFreeResources(res);
	}

	fail += check_plane(fd);
	fail += drmModeSetCursor(fd, 3, 0, 0, 0) != 0;
	printf("hide software cursor: ok\n");
	close(fd);
	printf(fail == 0 ? "PASS\n" : "FAIL (%d)\n", fail);
	return (fail != 0);
}
