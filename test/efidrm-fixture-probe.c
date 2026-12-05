/* SPDX-License-Identifier: BSD-2-Clause */

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

struct buffer {
	uint32_t handle, pitch, fb_id;
	uint64_t size;
	int prime_fd;
};

static struct {
	int fd, done, fail;
	uint32_t crtc;
} flip_state;

static int
buffer_create(int fd, uint16_t width, uint16_t height, uint32_t color,
    struct buffer *b)
{
	uint64_t cookie;
	uint32_t *pixels, imported;
	void *map;
	size_t i;

	if (drmModeCreateDumbBuffer(fd, width, height, 32, 0, &b->handle,
	    &b->pitch, &b->size) != 0 || drmModeMapDumbBuffer(fd, b->handle,
	    &cookie) != 0)
		return (-1);
	map = mmap(NULL, b->size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cookie);
	if (map == MAP_FAILED)
		return (-1);
	pixels = map;
	for (i = 0; i < b->size / sizeof(*pixels); i++)
		pixels[i] = color;
	munmap(map, b->size);
	if (drmPrimeHandleToFD(fd, b->handle, DRM_CLOEXEC, &b->prime_fd) != 0 ||
	    drmPrimeFDToHandle(fd, b->prime_fd, &imported) != 0 ||
	    imported != b->handle)
		return (-1);
	if (drmModeAddFB(fd, width, height, 24, 32, b->pitch, imported,
	    &b->fb_id) != 0)
		return (-1);
	return (drmCloseBufferHandle(fd, imported));
}

static void
flip_handler(int fd, unsigned int sequence, unsigned int sec,
    unsigned int usec, unsigned int crtc_id, void *data)
{

	(void)sequence;
	(void)sec;
	(void)usec;
	if (data != &flip_state || fd != flip_state.fd || crtc_id != flip_state.crtc)
		flip_state.fail = 1;
	flip_state.done = 1;
}

static int
check_pixels(int memfd, uint64_t base, uint16_t width, uint16_t height,
    uint32_t real_stride, uint32_t expected)
{
	off_t offsets[3];
	uint32_t pixel;
	int i;

	offsets[0] = 0;
	offsets[1] = (off_t)(height / 2) * real_stride * 4 + (width / 2) * 4;
	offsets[2] = (off_t)(height - 1) * real_stride * 4 + (width - 1) * 4;
	for (i = 0; i < 3; i++) {
		if (pread(memfd, &pixel, sizeof(pixel),
		    (off_t)base + offsets[i]) != sizeof(pixel) || pixel != expected) {
			fprintf(stderr, "pixel %d: %#x expected %#x\n", i, pixel,
			    expected);
			return (-1);
		}
	}
	return (0);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	const char *expected_driver = getenv("GPU_PROBE_DRIVER");
	struct buffer b[2] = { 0 };
	drmModeConnectorPtr conn = NULL;
	drmModeResPtr res = NULL;
	drmEventContext ev;
	drmVersionPtr version;
	struct pollfd pfd;
	uint64_t base, fbsize;
	uint32_t real_stride;
	size_t len;
	int fd = -1, memfd = -1, ret = 1;

	if (expected_driver == NULL)
		expected_driver = "gpufixture";
	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		goto out;
	}
	version = drmGetVersion(fd);
	if (version == NULL || strcmp(version->name, expected_driver) != 0) {
		fprintf(stderr, "card0 is not %s\n", expected_driver);
		goto out;
	}
	drmFreeVersion(version);
	res = drmModeGetResources(fd);
	if (res == NULL || res->count_crtcs != 1 || res->count_connectors != 1)
		goto out;
	conn = drmModeGetConnector(fd, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1)
		goto out;
	if (argc >= 4 && (conn->modes[0].hdisplay != atoi(argv[2]) ||
	    conn->modes[0].vdisplay != atoi(argv[3]))) {
		fprintf(stderr, "native mode %ux%u, expected %sx%s\n",
		    conn->modes[0].hdisplay, conn->modes[0].vdisplay, argv[2], argv[3]);
		goto out;
	}
	if (buffer_create(fd, conn->modes[0].hdisplay, conn->modes[0].vdisplay,
	    0x00ff0000, &b[0]) != 0 ||
	    buffer_create(fd, conn->modes[0].hdisplay, conn->modes[0].vdisplay,
	    0x000000ff, &b[1]) != 0) {
		perror("native dumb buffers");
		goto out;
	}
	real_stride = b[0].pitch / 4;
	if (argc >= 5)
		real_stride = atoi(argv[4]);
	len = sizeof(base);
	if (sysctlbyname("hw.efidrm_fb_addr", &base, &len, NULL, 0) != 0)
		goto out;
	len = sizeof(fbsize);
	if (sysctlbyname("hw.efidrm_fb_size", &fbsize, &len, NULL, 0) != 0 ||
	    (uint64_t)conn->modes[0].vdisplay * real_stride * 4 > fbsize)
		goto out;
	memfd = open("/dev/mem", O_RDONLY | O_CLOEXEC);
	if (memfd < 0) {
		perror("/dev/mem");
		goto out;
	}
	if (drmModeSetCrtc(fd, res->crtcs[0], b[0].fb_id, 0, 0,
	    &conn->connector_id, 1, &conn->modes[0]) != 0) {
		perror("native SETCRTC");
		goto out;
	}
	if (check_pixels(memfd, base, conn->modes[0].hdisplay,
	    conn->modes[0].vdisplay, real_stride, 0x00ff0000) != 0)
		goto out;
	memset(&flip_state, 0, sizeof(flip_state));
	flip_state.fd = fd;
	flip_state.crtc = res->crtcs[0];
	if (drmModePageFlip(fd, flip_state.crtc, b[1].fb_id,
	    DRM_MODE_PAGE_FLIP_EVENT, &flip_state) != 0) {
		perror("native PAGE_FLIP");
		goto out;
	}
	memset(&ev, 0, sizeof(ev));
	ev.version = 3;
	ev.page_flip_handler2 = flip_handler;
	pfd.fd = fd;
	pfd.events = POLLIN;
	if (poll(&pfd, 1, 2000) != 1 || !(pfd.revents & POLLIN) ||
	    drmHandleEvent(fd, &ev) != 0 || !flip_state.done || flip_state.fail) {
		fprintf(stderr, "native flip event failed\n");
		goto out;
	}
	if (check_pixels(memfd, base, conn->modes[0].hdisplay,
	    conn->modes[0].vdisplay, real_stride, 0x000000ff) != 0)
		goto out;
	printf("%s KMS: SETCRTC red, PAGE_FLIP blue, event and pixels: PASS\n",
	    expected_driver);
	ret = 0;
out:
	if (fd >= 0) {
		if (b[1].fb_id != 0)
			drmModeCloseFB(fd, b[1].fb_id);
		if (b[0].fb_id != 0)
			drmModeCloseFB(fd, b[0].fb_id);
		if (b[0].prime_fd > 0)
			close(b[0].prime_fd);
		if (b[1].prime_fd > 0)
			close(b[1].prime_fd);
		if (b[0].handle != 0)
			drmModeDestroyDumbBuffer(fd, b[0].handle);
		if (b[1].handle != 0)
			drmModeDestroyDumbBuffer(fd, b[1].handle);
	}
	if (conn != NULL)
		drmModeFreeConnector(conn);
	if (res != NULL)
		drmModeFreeResources(res);
	if (memfd >= 0)
		close(memfd);
	if (fd >= 0)
		close(fd);
	return (ret);
}
