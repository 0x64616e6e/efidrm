/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-evtest — exercise PAGE_FLIP through libdrm and validate the
 * flip-complete events wlroots consumes.  Run only on a target where no
 * vendor GPU driver owns the EFI framebuffer.
 */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define NFLIPS 240

struct buffer {
	uint32_t handle, pitch, fb_id;
	uint64_t size;
	int prime_fd;
};

static struct {
	int fd;
	uint32_t crtc_id, fb_id[2];
	unsigned int next_fb, flips, last_seq;
	int fail;
} state;

static int
buffer_create(int fd, uint16_t width, uint16_t height, uint32_t color,
    struct buffer *b)
{
	uint64_t cookie;
	uint32_t *px, imported;
	void *map;
	size_t i;

	if (drmModeCreateDumbBuffer(fd, width, height, 32, 0, &b->handle,
	    &b->pitch, &b->size) != 0)
		return (-1);
	if (drmModeMapDumbBuffer(fd, b->handle, &cookie) != 0)
		return (-1);
	map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cookie);
	if (map == MAP_FAILED)
		return (-1);
	px = map;
	for (i = 0; i < b->size / sizeof(*px); i++)
		px[i] = color;
	munmap(map, b->size);
	if (drmPrimeHandleToFD(fd, b->handle, DRM_CLOEXEC, &b->prime_fd) != 0 ||
	    drmPrimeFDToHandle(fd, b->prime_fd, &imported) != 0 ||
	    imported != b->handle) {
		errno = EIO;
		return (-1);
	}
	if (drmModeAddFB(fd, width, height, 24, 32, b->pitch, imported,
	    &b->fb_id) != 0)
		return (-1);
	if (drmCloseBufferHandle(fd, imported) != 0)
		return (-1);
	return (0);
}

static void
flip_handler(int fd, unsigned int sequence, unsigned int sec,
    unsigned int usec, unsigned int crtc_id, void *data)
{
	struct timespec now;

	(void)usec;
	if (data != &state || fd != state.fd || crtc_id != state.crtc_id) {
		fprintf(stderr, "bad event context: data=%p fd=%d crtc=%u\n",
		    data, fd, crtc_id);
		state.fail = 1;
		return;
	}
	if (state.last_seq != 0 && sequence != state.last_seq + 1) {
		fprintf(stderr, "sequence %u after %u\n", sequence,
		    state.last_seq);
		state.fail = 1;
	}
	state.last_seq = sequence;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (sec > now.tv_sec || sec + 2 < now.tv_sec) {
		fprintf(stderr, "non-monotonic timestamp %u (now %ju)\n", sec,
		    (uintmax_t)now.tv_sec);
		state.fail = 1;
	}

	state.flips++;
	state.next_fb ^= 1;
	if (state.flips < NFLIPS &&
	    drmModePageFlip(fd, state.crtc_id, state.fb_id[state.next_fb],
	    DRM_MODE_PAGE_FLIP_EVENT, &state) != 0) {
		perror("PAGE_FLIP rearm");
		state.fail = 1;
	}
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	struct buffer b[2] = { 0 };
	struct pollfd pfd;
	drmModeConnectorPtr conn;
	drmModeResPtr res;
	drmEventContext ev;
	int fd, ret = 1;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return (1);
	}
	res = drmModeGetResources(fd);
	if (res == NULL || res->count_crtcs != 1 || res->count_connectors != 1)
		goto out;
	conn = drmModeGetConnector(fd, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1)
		goto out_res;
	if (buffer_create(fd, conn->modes[0].hdisplay, conn->modes[0].vdisplay,
	    0x00ff0000, &b[0]) != 0 ||
	    buffer_create(fd, conn->modes[0].hdisplay, conn->modes[0].vdisplay,
	    0x000000ff, &b[1]) != 0) {
		perror("dumb buffer/ADDFB");
		goto out_conn;
	}
	if (argc > 2) {
		printf("holding cdev fd %d + 2 PRIME fds for %s second(s)\n", fd,
		    argv[2]);
		fflush(stdout);
		sleep((unsigned int)atoi(argv[2]));
	}
	if (drmModeSetCrtc(fd, res->crtcs[0], b[0].fb_id, 0, 0,
	    &conn->connector_id, 1, &conn->modes[0]) != 0) {
		perror("SETCRTC");
		goto out_conn;
	}

	memset(&state, 0, sizeof(state));
	state.fd = fd;
	state.crtc_id = res->crtcs[0];
	state.fb_id[0] = b[0].fb_id;
	state.fb_id[1] = b[1].fb_id;
	state.next_fb = 1;
	if (drmModePageFlip(fd, state.crtc_id, state.fb_id[state.next_fb],
	    DRM_MODE_PAGE_FLIP_EVENT, &state) != 0) {
		perror("PAGE_FLIP");
		goto out_conn;
	}

	memset(&ev, 0, sizeof(ev));
	ev.version = 3;
	ev.page_flip_handler2 = flip_handler;
	pfd.fd = fd;
	pfd.events = POLLIN;
	while (!state.fail && state.flips < NFLIPS) {
		if (poll(&pfd, 1, 2000) != 1 || !(pfd.revents & POLLIN) ||
		    drmHandleEvent(fd, &ev) != 0) {
			state.fail = 1;
			break;
		}
	}
	printf("%u flip events, crtc_id=%u, last sequence=%u: %s\n",
	    state.flips, state.crtc_id, state.last_seq,
	    !state.fail && state.flips == NFLIPS ? "PASS" : "FAIL");
	ret = state.fail || state.flips != NFLIPS;

out_conn:
	if (drmModeCloseFB(fd, b[1].fb_id) != 0 ||
	    drmModeCloseFB(fd, b[0].fb_id) != 0)
		ret = 1;
	close(b[0].prime_fd);
	close(b[1].prime_fd);
	drmModeDestroyDumbBuffer(fd, b[1].handle);
	drmModeDestroyDumbBuffer(fd, b[0].handle);
	drmModeFreeConnector(conn);
out_res:
	drmModeFreeResources(res);
out:
	close(fd);
	return (ret);
}
