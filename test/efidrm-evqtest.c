/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-evqtest — per-open event queues and their cap
 * (docs/flip-events.md).  It checks that
 *   - an event goes only to the open that armed it;
 *   - a blocking read sleeps until an event arrives;
 *   - an open holds at most 128 unread events: arming one more fails with
 *     ENOMEM and does not change the screen, for PAGE_FLIP and for
 *     WAIT_VBLANK events alike, and reading makes room again;
 *   - one open's full queue does not stop another open's flips;
 *   - closing an open with unread events discards them.
 *
 * This is a scanout test: never run it while a GPU vendor driver is
 * loaded (README, "Safety").
 *
 *   ./efidrm-evqtest /dev/dri/card0
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define	QMAX	128	/* EFIDRM_EVENT_MAX */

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

static uint32_t crtc;

static int
readable(int fd)
{
	struct pollfd p = { .fd = fd, .events = POLLIN };

	return (poll(&p, 1, 0) == 1 && (p.revents & POLLIN) != 0);
}

static uint32_t
current_fb(int fd)
{
	drmModeCrtcPtr c = drmModeGetCrtc(fd, crtc);
	uint32_t id = c != NULL ? c->buffer_id : 0;

	if (c != NULL)
		drmModeFreeCrtc(c);
	return (id);
}

static int
vblank_event(int fd, unsigned long cookie)
{
	drmVBlank v;

	memset(&v, 0, sizeof(v));
	v.request.type = DRM_VBLANK_RELATIVE | DRM_VBLANK_EVENT;
	v.request.sequence = 1;
	v.request.signal = cookie;
	return (drmWaitVBlank(fd, &v));
}

static void *
late_flip(void *arg)
{
	int *a = arg;	/* fd, fb */

	usleep(300000);
	drmModePageFlip(a[0], crtc, (uint32_t)a[1], DRM_MODE_PAGE_FLIP_EVENT,
	    (void *)(uintptr_t)0xb10c);
	return (NULL);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	struct drm_event_vblank ev[QMAX + 1];
	drmModeConnectorPtr conn;
	drmModeResPtr res;
	pthread_t thr;
	uint32_t handle[2], pitch, fb[2], w, h, before;
	uint64_t size;
	ssize_t n;
	int a, b, c, i, ok, targ[2];

	a = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	b = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (a < 0 || b < 0) {
		perror(path);
		return (1);
	}
	res = drmModeGetResources(a);
	if (res == NULL || res->count_crtcs != 1 || res->count_connectors != 1) {
		fprintf(stderr, "unexpected mode resources\n");
		return (1);
	}
	conn = drmModeGetConnector(a, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1) {
		fprintf(stderr, "unexpected connector\n");
		return (1);
	}
	crtc = res->crtcs[0];
	w = conn->modes[0].hdisplay;
	h = conn->modes[0].vdisplay;
	for (i = 0; i < 2; i++) {
		if (drmModeCreateDumbBuffer(a, w, h, 32, 0, &handle[i], &pitch,
		    &size) != 0 ||
		    drmModeAddFB(a, w, h, 24, 32, pitch, handle[i], &fb[i]) != 0) {
			perror("buffer/ADDFB");
			return (1);
		}
	}
	if (drmModeSetCrtc(a, crtc, fb[0], 0, 0, &conn->connector_id, 1,
	    &conn->modes[0]) != 0) {
		perror("SETCRTC");
		return (1);
	}

	/* --- an event goes to the open that armed it --- */
	CHECK(drmModePageFlip(a, crtc, fb[1], DRM_MODE_PAGE_FLIP_EVENT,
	    (void *)(uintptr_t)0xa11ce) == 0, "A: PAGE_FLIP with event");
	CHECK(readable(a), "A: poll reports its event");
	CHECK(!readable(b), "B: poll reports nothing");
	errno = 0;
	CHECK(read(b, ev, sizeof(ev)) == -1 && errno == EAGAIN,
	    "B: read is EAGAIN");
	n = read(a, ev, sizeof(ev));
	CHECK(n == (ssize_t)sizeof(ev[0]) && ev[0].user_data == 0xa11ce &&
	    ev[0].base.type == DRM_EVENT_FLIP_COMPLETE && ev[0].crtc_id == crtc,
	    "A: read returns exactly its one event");
	CHECK(!readable(a), "A: queue empty after the read");

	/* B may flip A's framebuffer (ids are global); the event is B's. */
	CHECK(drmModePageFlip(b, crtc, fb[0], DRM_MODE_PAGE_FLIP_EVENT,
	    (void *)(uintptr_t)0xb0b) == 0, "B: PAGE_FLIP with event");
	CHECK(readable(b) && !readable(a), "only B is readable");
	n = read(b, ev, sizeof(ev));
	CHECK(n == (ssize_t)sizeof(ev[0]) && ev[0].user_data == 0xb0b,
	    "B: read returns its event");

	/* --- a blocking read sleeps until an event arrives --- */
	c = open(path, O_RDWR | O_CLOEXEC);
	targ[0] = c;
	targ[1] = (int)fb[1];
	pthread_create(&thr, NULL, late_flip, targ);
	n = read(c, ev, sizeof(ev[0]));
	pthread_join(thr, NULL);
	CHECK(n == (ssize_t)sizeof(ev[0]) && ev[0].user_data == 0xb10c,
	    "blocking read wakes with the event");
	close(c);

	/* --- the cap --- */
	for (ok = 0, i = 0; i < QMAX; i++)
		ok += drmModePageFlip(a, crtc, fb[i & 1],
		    DRM_MODE_PAGE_FLIP_EVENT, (void *)(uintptr_t)(1000 + i)) == 0;
	CHECK(ok == QMAX, "A: 128 unread flip events are accepted");
	before = current_fb(a);
	errno = 0;
	CHECK(drmModePageFlip(a, crtc, before == fb[0] ? fb[1] : fb[0],
	    DRM_MODE_PAGE_FLIP_EVENT, NULL) != 0 && errno == ENOMEM,
	    "A: the 129th is ENOMEM");
	CHECK(current_fb(a) == before, "the refused flip left the screen alone");
	errno = 0;
	CHECK(vblank_event(a, 7) != 0 && errno == ENOMEM,
	    "A: a WAIT_VBLANK event is ENOMEM too");
	CHECK(drmModePageFlip(a, crtc, before == fb[0] ? fb[1] : fb[0], 0,
	    NULL) == 0, "A: a flip without an event still works");
	CHECK(drmModePageFlip(b, crtc, fb[0], DRM_MODE_PAGE_FLIP_EVENT,
	    (void *)(uintptr_t)0xb0b) == 0 && readable(b),
	    "B: unaffected by A's full queue");
	n = read(b, ev, sizeof(ev));
	CHECK(n == (ssize_t)sizeof(ev[0]), "B: reads its one event");

	n = read(a, ev, sizeof(ev));
	for (ok = n == (ssize_t)(QMAX * sizeof(ev[0])), i = 0; ok && i < QMAX;
	    i++)
		ok = ev[i].user_data == (uint64_t)(1000 + i) &&
		    (i == 0 || ev[i].sequence > ev[i - 1].sequence);
	CHECK(ok, "A: one read returns all 128, in order");
	CHECK(vblank_event(a, 7) == 0, "A: room again after reading");
	n = read(a, ev, sizeof(ev));
	CHECK(n == (ssize_t)sizeof(ev[0]) && ev[0].user_data == 7 &&
	    ev[0].base.type == DRM_EVENT_VBLANK, "A: reads the vblank event");

	/* --- close discards unread events --- */
	for (i = 0; i < QMAX; i++)
		drmModePageFlip(b, crtc, fb[i & 1], DRM_MODE_PAGE_FLIP_EVENT,
		    (void *)(uintptr_t)0xdead);
	close(b);
	b = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	CHECK(b >= 0 && !readable(b), "a new open starts with an empty queue");
	CHECK(!readable(a), "A did not inherit the closed open's events");
	CHECK(drmModePageFlip(b, crtc, fb[0], DRM_MODE_PAGE_FLIP_EVENT,
	    NULL) == 0, "the new open has a full quota");

	/* Leave 128 unread events on A and one on B for close to free. */
	for (i = 0; i < QMAX; i++)
		drmModePageFlip(a, crtc, fb[i & 1], DRM_MODE_PAGE_FLIP_EVENT,
		    NULL);
	drmModeFreeConnector(conn);
	drmModeFreeResources(res);
	close(b);
	close(a);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return (failures != 0);
}
