/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-stress — eight threads race buffer, framebuffer, PRIME, mmap,
 * flip, master and close operations over one shared open and many private
 * ones,
 * including double destroys, guessed foreign ids and mappings that
 * outlive everything else.  It has no assertions of its own: it passes
 * if the kernel survives, memory returns afterwards (hw.efidrm_buf_bytes
 * is 0 once it exits) and a WITNESS/INVARIANTS kernel stays silent.
 * The shared open deliberately accumulates buffers up to
 * hw.efidrm_buf_max, so CREATE_DUMB failures are part of the run.
 *
 * This is a scanout test: never run it while a GPU vendor driver is
 * loaded (README, "Safety").
 *
 *   ./efidrm-stress /dev/dri/card0 30     # seconds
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
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static const char *path;
static int shared_fd;
static volatile int stop;
static uint32_t W, H, crtc;

static void *
worker(void *arg)
{
	unsigned seed = (unsigned)(uintptr_t)arg;
	unsigned long n = 0;
	void *leaked = MAP_FAILED;
	size_t leaked_size = 0;

	while (!stop) {
		int own = open(path, O_RDWR | O_CLOEXEC);
		int fd = (rand_r(&seed) & 1) ? own : shared_fd;
		uint32_t h, pitch, fb = 0, imp;
		uint64_t size, cookie;
		int prime = -1;
		uint32_t *m = MAP_FAILED;

		if (own < 0) { perror("open"); exit(1); }
		if (drmModeCreateDumbBuffer(fd, W, H, 32, 0, &h, &pitch, &size) != 0) {
			close(own);
			continue;
		}
		if (drmModeMapDumbBuffer(fd, h, &cookie) == 0)
			m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, (off_t)cookie);
		if (m != MAP_FAILED)
			memset(m, (int)seed, size);
		drmModeAddFB(fd, W, H, 24, 32, pitch, h, &fb);
		if (rand_r(&seed) & 1)
			drmPrimeHandleToFD(fd, h, DRM_CLOEXEC, &prime);
		switch (rand_r(&seed) % 4) {
		case 0: drmModeDestroyDumbBuffer(fd, h); /* fallthrough */
		case 1: drmModeDestroyDumbBuffer(fd, h); break;
		default: break;
		}
		if (fb != 0) {
			if (rand_r(&seed) & 1)
				drmModePageFlip(fd, crtc, fb,
				    (rand_r(&seed) & 1) ? DRM_MODE_PAGE_FLIP_EVENT : 0,
				    NULL);
			else
				drmModeSetCrtc(fd, crtc, fb, 0, 0, NULL, 0, NULL);
		}
		if ((rand_r(&seed) % 8) == 0) {
			/* drain whatever the shared open has queued (ENOMEM
			 * flips are expected in between) */
			char evbuf[4096];
			struct pollfd pfd = { .fd = shared_fd, .events = POLLIN };

			if (poll(&pfd, 1, 0) == 1)
				(void)read(shared_fd, evbuf, sizeof(evbuf));
		}
		/* fight over master: the shared open starts with it */
		switch (rand_r(&seed) % 16) {
		case 0: drmDropMaster(shared_fd); break;
		case 1: drmSetMaster(own); break;
		case 2: drmSetMaster(shared_fd); break;
		case 3: {
			drm_magic_t magic;

			if (drmGetMagic(own, &magic) == 0)
				drmAuthMagic(shared_fd, magic);
			break;
		}
		default: break;
		}
		/* guess at other threads' handles and fbs on the shared fd */
		drmModeDestroyDumbBuffer(shared_fd, 1 + rand_r(&seed) % 64);
		drmModeRmFB(shared_fd, 100 + rand_r(&seed) % 4096);
		drmModePageFlip(own, crtc, 100 + rand_r(&seed) % 4096, 0, NULL);
		if (prime >= 0) {
			if (drmPrimeFDToHandle(own, prime, &imp) == 0 && (rand_r(&seed) & 1))
				drmCloseBufferHandle(own, imp);
		}
		if (m != MAP_FAILED)
			memset(m, 0x5a, size);	/* after destroy: must not fault */
		if (rand_r(&seed) & 1)
			close(own), own = -1;
		if (m != MAP_FAILED) {
			m[0] = 1;
			/* sometimes keep the mapping past everything else,
			 * but only until this thread's next such mapping */
			if (rand_r(&seed) % 8)
				munmap(m, size);
			else {
				if (leaked != MAP_FAILED) {
					memset(leaked, 0x77, leaked_size);
					munmap(leaked, leaked_size);
				}
				leaked = m;
				leaked_size = size;
			}
		}
		if (fb != 0 && (rand_r(&seed) & 1))
			drmModeRmFB(fd, fb);
		if (prime >= 0)
			close(prime);
		if (fd == shared_fd && (rand_r(&seed) % 16)) {
			/* mostly tidy the long-lived fd; the rest pile up to the cap */
			drmModeRmFB(fd, fb);
			drmModeDestroyDumbBuffer(fd, h);
		}
		if (own >= 0)
			close(own);
		n++;
	}
	return ((void *)n);
}

int
main(int argc, char **argv)
{
	pthread_t t[8];
	unsigned long total = 0;
	drmModeResPtr res;
	drmModeConnectorPtr conn;
	int i, secs = argc > 2 ? atoi(argv[2]) : 10;

	path = argc > 1 ? argv[1] : "/dev/dri/card0";
	shared_fd = open(path, O_RDWR | O_CLOEXEC | O_NONBLOCK);
	if (shared_fd < 0) { perror(path); return (1); }
	res = drmModeGetResources(shared_fd);
	conn = drmModeGetConnector(shared_fd, res->connectors[0]);
	W = conn->modes[0].hdisplay; H = conn->modes[0].vdisplay; crtc = res->crtcs[0];
	for (i = 0; i < 8; i++)
		pthread_create(&t[i], NULL, worker, (void *)(uintptr_t)(i + 1));
	sleep(secs);
	stop = 1;
	for (i = 0; i < 8; i++) {
		void *r;
		pthread_join(t[i], &r);
		total += (unsigned long)r;
	}
	printf("stress: %lu iterations\n", total);
	return (0);
}
