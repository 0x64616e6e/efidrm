/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-fbtest — step-2 verification: put pixels on the scanout and
 * read them back through /dev/mem.  Creates a dumb buffer the size of
 * the mode, fills it red, SETCRTCs it, then checks the real firmware
 * framebuffer (address from hw.efidrm_fb_addr) actually holds the
 * pixels.  Also exercises DPMS off (blank) and on (repaint).
 *
 * Needs root for /dev/mem: doas ./efidrm-fbtest /dev/dri/card1
 *
 * Build: cc -I/usr/local/include -I/usr/local/include/libdrm \
 *        -o efidrm-fbtest efidrm-fbtest.c -ldrm
 */

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define	RED	0x00ff0000u

static int
check_pixels(int memfd, uint64_t base, uint64_t size, uint32_t want,
    const char *what)
{
	uint32_t px[3];
	off_t offs[3];
	int i, fail = 0;

	offs[0] = 0;
	offs[1] = (off_t)(size / 2) & ~3;
	offs[2] = (off_t)(size - 4) & ~3;
	for (i = 0; i < 3; i++) {
		if (pread(memfd, &px[i], 4, base + offs[i]) != 4) {
			perror("pread /dev/mem");
			return (1);
		}
		if (px[i] != want) {
			printf("  %s: pixel at +%jd is %#010x, want %#010x\n",
			    what, (intmax_t)offs[i], px[i], want);
			fail = 1;
		}
	}
	printf("  %s: %s\n", what, fail ? "FAIL" : "ok");
	return (fail);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card1";
	int fd, memfd, fail = 0;
	drmModeResPtr res;
	drmModeConnectorPtr conn;
	drmModeModeInfoPtr mode;
	uint32_t handle, pitch, fb_id = 0, dpms_prop = 0, i;
	uint64_t buf_size, cookie, fb_addr, fb_size, scanout_size;
	void *map;
	uint32_t *px;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return (1);
	}

	res = drmModeGetResources(fd);
	if (res == NULL || res->count_crtcs != 1 || res->count_connectors != 1) {
		fprintf(stderr, "no crtc/connector (step 1 missing?)\n");
		return (1);
	}
	conn = drmModeGetConnector(fd, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1) {
		fprintf(stderr, "no mode\n");
		return (1);
	}
	mode = &conn->modes[0];

	for (i = 0; i < conn->count_props; i++) {
		drmModePropertyPtr p = drmModeGetProperty(fd, conn->props[i]);
		if (p != NULL && strcmp(p->name, "DPMS") == 0)
			dpms_prop = p->prop_id;
		if (p != NULL)
			drmModeFreeProperty(p);
	}
	if (dpms_prop == 0) {
		fprintf(stderr, "no DPMS property\n");
		return (1);
	}

	buf_size = 0;
	if (drmModeCreateDumbBuffer(fd, mode->hdisplay, mode->vdisplay, 32, 0,
	    &handle, &pitch, &buf_size) < 0) {
		perror("CREATE_DUMB");
		return (1);
	}
	printf("dumb buffer: %ux%u pitch %u size %llu handle %u\n",
	    mode->hdisplay, mode->vdisplay, pitch,
	    (unsigned long long)buf_size, handle);

	if (drmModeMapDumbBuffer(fd, handle, &cookie) < 0) {
		perror("MAP_DUMB");
		return (1);
	}
	map = mmap(NULL, buf_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cookie);
	if (map == MAP_FAILED) {
		perror("mmap");
		return (1);
	}
	px = map;
	for (i = 0; i < buf_size / 4; i++)
		px[i] = RED;

	if (drmModeAddFB(fd, mode->hdisplay, mode->vdisplay, 24, 32, pitch,
	    handle, &fb_id) < 0) {
		perror("ADDFB");
		return (1);
	}
	if (drmModeSetCrtc(fd, res->crtcs[0], fb_id, 0, 0, &conn->connector_id,
	    1, mode) < 0) {
		perror("SETCRTC");
		return (1);
	}
	printf("SETCRTC done, fb %u on crtc %u\n", fb_id, res->crtcs[0]);

	/* Copy-cost measurement (PLAN.md step 2): 100 SETCRTCs of the
	 * full-frame buffer, average per-copy time. */
	{
		struct timespec t0, t1;
		int n;

		clock_gettime(CLOCK_MONOTONIC, &t0);
		for (n = 0; n < 100; n++)
			drmModeSetCrtc(fd, res->crtcs[0], fb_id, 0, 0,
			    &conn->connector_id, 1, mode);
		clock_gettime(CLOCK_MONOTONIC, &t1);
		double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 +
		    (t1.tv_nsec - t0.tv_nsec) / 1e6;
		printf("SETCRTC full-frame copy: %.2f ms average over 100\n",
		    ms / 100);
	}

	size_t alen = sizeof(fb_addr);
	if (sysctlbyname("hw.efidrm_fb_addr", &fb_addr, &alen, NULL, 0) != 0) {
		perror("sysctl hw.efidrm_fb_addr");
		return (1);
	}
	alen = sizeof(fb_size);
	sysctlbyname("hw.efidrm_fb_size", &fb_size, &alen, NULL, 0);
	scanout_size = (uint64_t)mode->vdisplay * pitch;
	if (scanout_size > fb_size) {
		fprintf(stderr, "visible scanout exceeds the EFI framebuffer\n");
		return (1);
	}

	memfd = open("/dev/mem", O_RDONLY);
	if (memfd < 0) {
		perror("/dev/mem (run with doas)");
		return (1);
	}

	fail += check_pixels(memfd, fb_addr, scanout_size, RED, "after SETCRTC");

	if (drmModeConnectorSetProperty(fd, conn->connector_id, dpms_prop,
	    DRM_MODE_DPMS_OFF) != 0) {
		perror("DPMS off");
		fail++;
	}
	fail += check_pixels(memfd, fb_addr, scanout_size, 0, "after DPMS off");

	if (drmModeConnectorSetProperty(fd, conn->connector_id, dpms_prop,
	    DRM_MODE_DPMS_ON) != 0) {
		perror("DPMS on");
		fail++;
	}
	fail += check_pixels(memfd, fb_addr, scanout_size, RED, "after DPMS on");

	drmModeRmFB(fd, fb_id);
	drmModeDestroyDumbBuffer(fd, handle);
	close(memfd);
	close(fd);
	printf(fail == 0 ? "PASS\n" : "FAIL (%d)\n", fail);
	return (fail != 0);
}
