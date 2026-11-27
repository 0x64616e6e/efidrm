/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-authtest — DRM master, magic authentication and the per-open
 * UNIVERSAL_PLANES cap (docs/design.md).  It checks that
 *   - the first open is master and later opens are not;
 *   - only the master may SETCRTC, PAGE_FLIP, set DPMS or the cursor,
 *     while reading state and creating buffers stays open to all;
 *   - PRIME needs authentication: GET_MAGIC, then the master's
 *     AUTH_MAGIC, which works once per magic;
 *   - master can be dropped and taken back by the open that had it, and
 *     a new open inherits it once the master has closed;
 *   - UNIVERSAL_PLANES is remembered per open.
 *
 * Privileged openers are authenticated from the start and may take
 * master at will, so the test expects different answers as root. Run it
 * both ways; the unprivileged user must be in the video group:
 *
 *   ./efidrm-authtest /dev/dri/card0
 *   su -m someuser -c './efidrm-authtest /dev/dri/card0'
 *
 * This is a scanout test: never run it while a GPU vendor driver is
 * loaded (README, "Safety").
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int failures;

#define	CHECK(cond, what) do {						\
	if (cond)							\
		printf("ok    %s\n", what);				\
	else {								\
		printf("FAIL  %s (errno %d: %s)\n", what, errno,	\
		    strerror(errno));					\
		failures++;						\
	}								\
} while (0)

/* The call must fail with exactly this errno. */
#define	CHECK_ERR(call, err, what) do {					\
	errno = 0;							\
	CHECK((call) != 0 && errno == (err), what);			\
} while (0)

static int
nplanes(int fd)
{
	drmModePlaneResPtr r = drmModeGetPlaneResources(fd);
	int n = r != NULL ? (int)r->count_planes : -1;

	if (r != NULL)
		drmModeFreePlaneResources(r);
	return (n);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	int root = geteuid() == 0;
	drmModeConnectorPtr conn;
	drmModeResPtr res;
	drm_magic_t magic, magic2;
	uint32_t ha, hb, pitch, fba, fbb, w, h, crtc, imp;
	uint64_t size;
	int a, b, c, prime;

	printf("running %s\n", root ? "as root" : "unprivileged");
	a = open(path, O_RDWR | O_CLOEXEC);
	b = open(path, O_RDWR | O_CLOEXEC);
	if (a < 0 || b < 0) {
		perror(path);
		return (1);
	}

	/* --- who is master --- */
	CHECK(drmIsMaster(a), "A: the first open is master");
	CHECK(!drmIsMaster(b), "B: a later open is not");

	res = drmModeGetResources(b);
	CHECK(res != NULL && res->count_crtcs == 1,
	    "B: reading mode resources needs no master");
	if (res == NULL)
		return (1);
	conn = drmModeGetConnector(b, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1)
		return (1);
	crtc = res->crtcs[0];
	w = conn->modes[0].hdisplay;
	h = conn->modes[0].vdisplay;

	if (drmModeCreateDumbBuffer(a, w, h, 32, 0, &ha, &pitch, &size) != 0 ||
	    drmModeAddFB(a, w, h, 24, 32, pitch, ha, &fba) != 0) {
		perror("A: buffer/ADDFB");
		return (1);
	}
	CHECK(drmModeCreateDumbBuffer(b, w, h, 32, 0, &hb, &pitch, &size) == 0 &&
	    drmModeAddFB(b, w, h, 24, 32, pitch, hb, &fbb) == 0,
	    "B: CREATE_DUMB and ADDFB need no master");

	/* --- the display is the master's --- */
	CHECK(drmModeSetCrtc(a, crtc, fba, 0, 0, &conn->connector_id, 1,
	    &conn->modes[0]) == 0, "A: SETCRTC");
	CHECK_ERR(drmModeSetCrtc(b, crtc, fbb, 0, 0, &conn->connector_id, 1,
	    &conn->modes[0]), EACCES, "B: SETCRTC is EACCES");
	CHECK_ERR(drmModePageFlip(b, crtc, fbb, 0, NULL), EACCES,
	    "B: PAGE_FLIP is EACCES");
	CHECK_ERR(drmModeConnectorSetProperty(b, conn->connector_id,
	    conn->props[0], DRM_MODE_DPMS_OFF), EACCES, "B: DPMS is EACCES");
	CHECK_ERR(drmModeObjectSetProperty(b, conn->connector_id,
	    DRM_MODE_OBJECT_CONNECTOR, conn->props[0], DRM_MODE_DPMS_OFF),
	    EACCES, "B: DPMS through OBJ_SETPROPERTY is EACCES");
	CHECK_ERR(drmModeSetCursor(b, crtc, 0, 0, 0), EACCES,
	    "B: SETCURSOR is EACCES");
	{
		drmModeCrtcPtr cr = drmModeGetCrtc(b, crtc);

		CHECK(cr != NULL && cr->buffer_id == fba,
		    "the screen still shows A's framebuffer");
		if (cr != NULL)
			drmModeFreeCrtc(cr);
	}
	CHECK(drmModePageFlip(a, crtc, fba, 0, NULL) == 0, "A: PAGE_FLIP");

	/* --- authentication --- */
	if (!root)
		CHECK_ERR(drmPrimeHandleToFD(b, hb, DRM_CLOEXEC, &prime), EACCES,
		    "B: PRIME export before authentication is EACCES");
	CHECK(drmGetMagic(b, &magic) == 0 && magic != 0,
	    "B: GET_MAGIC returns a nonzero magic");
	CHECK(drmGetMagic(b, &magic2) == 0 && magic2 == magic,
	    "B: GET_MAGIC is stable");
	CHECK(drmGetMagic(a, &magic2) == 0 && magic2 != magic && magic2 != 0,
	    "A: another open gets a different magic");
	CHECK_ERR(drmAuthMagic(b, magic), EACCES,
	    "B: AUTH_MAGIC by a non-master is EACCES");
	CHECK_ERR(drmAuthMagic(a, magic + 1000), EINVAL,
	    "A: AUTH_MAGIC of an unknown magic is EINVAL");
	if (!root)
		CHECK_ERR(drmPrimeHandleToFD(b, hb, DRM_CLOEXEC, &prime), EACCES,
		    "B: still not authenticated");
	CHECK(drmAuthMagic(a, magic) == 0, "A: AUTH_MAGIC of B's magic");
	CHECK_ERR(drmAuthMagic(a, magic), EINVAL,
	    "A: the same magic does not authenticate twice");
	CHECK(drmPrimeHandleToFD(b, hb, DRM_CLOEXEC, &prime) == 0,
	    "B: PRIME export after authentication");
	CHECK(drmPrimeFDToHandle(a, prime, &imp) == 0,
	    "A: imports B's buffer");
	close(prime);

	/* --- dropping and taking master --- */
	CHECK_ERR(drmSetMaster(b), root ? EBUSY : EACCES,
	    root ? "B: SET_MASTER while A holds it is EBUSY" :
	    "B: SET_MASTER by an open that never held it is EACCES");
	CHECK(drmSetMaster(a) == 0, "A: SET_MASTER when already master");
	CHECK(drmDropMaster(a) == 0, "A: DROP_MASTER");
	CHECK(!drmIsMaster(a), "A: no longer master");
	CHECK_ERR(drmModePageFlip(a, crtc, fba, 0, NULL), EACCES,
	    "A: PAGE_FLIP without master is EACCES");
	if (root) {
		/* A privileged caller is not master, so EINVAL. */
		CHECK_ERR(drmDropMaster(b), EINVAL,
		    "B: DROP_MASTER when not master is EINVAL");
		CHECK(drmSetMaster(b) == 0, "B: privileged SET_MASTER");
		CHECK(drmModePageFlip(b, crtc, fbb, 0, NULL) == 0,
		    "B: PAGE_FLIP as the new master");
		CHECK_ERR(drmSetMaster(a), EBUSY,
		    "A: SET_MASTER while B holds it is EBUSY");
		CHECK(drmDropMaster(b) == 0, "B: DROP_MASTER");
	} else {
		CHECK_ERR(drmDropMaster(b), EACCES,
		    "B: DROP_MASTER by an open that never held it is EACCES");
		CHECK_ERR(drmSetMaster(b), EACCES,
		    "B: cannot take the free master unprivileged");
	}
	CHECK_ERR(drmDropMaster(a), EINVAL,
	    "A: DROP_MASTER when not master is EINVAL");
	CHECK(drmSetMaster(a) == 0 && drmIsMaster(a),
	    "A: takes master back");
	CHECK(drmModePageFlip(a, crtc, fba, 0, NULL) == 0,
	    "A: PAGE_FLIP as master again");

	/* --- master passes on when its open closes --- */
	drmModeFreeConnector(conn);
	drmModeFreeResources(res);
	close(a);
	CHECK(!drmIsMaster(b), "B: not promoted when the master closes");
	c = open(path, O_RDWR | O_CLOEXEC);
	CHECK(c >= 0 && drmIsMaster(c),
	    "C: a new open becomes master once there is none");

	/* --- UNIVERSAL_PLANES is per open --- */
	CHECK(nplanes(c) == 0, "C: no planes listed without the cap");
	CHECK(drmSetClientCap(c, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 1) == 0 &&
	    nplanes(c) == 1, "C: the primary plane is listed with it");
	CHECK(nplanes(b) == 0, "B: unaffected by C's cap");
	CHECK_ERR(drmSetClientCap(c, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 2),
	    EINVAL, "C: cap value 2 is EINVAL");
	CHECK(drmSetClientCap(c, DRM_CLIENT_CAP_UNIVERSAL_PLANES, 0) == 0 &&
	    nplanes(c) == 0, "C: the cap can be cleared");
	close(c);
	close(b);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return (failures != 0);
}
