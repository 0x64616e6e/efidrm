/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-faulttest — free buffers while userspace is faulting on them.
 *
 * Regression test for a panic in the first VM-object buffer design
 * ("sleeping thread holds vm map (system)", docs/gem-design.md): the
 * driver's kernel mapping was a kernel_map entry, and removing it slept
 * on a busy page with the kernel map locked while another thread wanted
 * that lock.  Here, for each buffer, several threads keep dropping and
 * re-faulting its pages (madvise + touch) while the main thread destroys
 * the handle, and other threads create and destroy buffers of their own
 * so that something always wants the kernel's maps.
 *
 * There is nothing to assert beyond survival: it passes if the kernel is
 * still up, hw.efidrm_buf_bytes is 0 afterwards, and an
 * INVARIANTS/WITNESS kernel stays silent.  No scanout is written.
 *
 *   ./efidrm-faulttest /dev/dri/card0 20     # seconds
 */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/mman.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

#define	NFAULT	4
#define	NCHURN	3

static int fd;
static volatile int stop;

static struct {
	pthread_mutex_t	 mtx;
	uint8_t		*map;	/* current victim mapping, or NULL */
	size_t		 size;
	unsigned long	 gen;
} victim = { .mtx = PTHREAD_MUTEX_INITIALIZER };

/* Keep the victim's pages bouncing in and out of this process's pmap. */
static void *
faulter(void *arg)
{
	unsigned seed = (unsigned)(uintptr_t)arg;
	size_t page = (size_t)getpagesize(), off, len;
	uint8_t *m;

	while (!stop) {
		pthread_mutex_lock(&victim.mtx);
		m = victim.map;
		len = victim.size;
		if (m != NULL) {
			/* Hold the lock: the main thread must not munmap under us.
			 * It destroys the *handle* without taking this lock. */
			off = ((size_t)rand_r(&seed) % (len / page)) * page;
			madvise(m + off, page * 16 < len - off ? page * 16 : len - off,
			    MADV_DONTNEED);
			m[off] = (uint8_t)seed;
			for (off = 0; off < len; off += page * 64)
				m[off]++;
		}
		pthread_mutex_unlock(&victim.mtx);
		if (m == NULL)
			sched_yield();
	}
	return (NULL);
}

/* Something else that takes and releases kernel address space. */
static void *
churner(void *arg)
{
	uint32_t h, pitch;
	uint64_t size;

	(void)arg;
	while (!stop) {
		if (drmModeCreateDumbBuffer(fd, 256, 256, 32, 0, &h, &pitch,
		    &size) == 0)
			drmModeDestroyDumbBuffer(fd, h);
	}
	return (NULL);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	int secs = argc > 2 ? atoi(argv[2]) : 10;
	pthread_t tf[NFAULT], tc[NCHURN];
	unsigned long rounds = 0;
	time_t end;
	int i;

	fd = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		perror(path);
		return (1);
	}
	for (i = 0; i < NFAULT; i++)
		pthread_create(&tf[i], NULL, faulter, (void *)(uintptr_t)(i + 1));
	for (i = 0; i < NCHURN; i++)
		pthread_create(&tc[i], NULL, churner, NULL);

	end = time(NULL) + secs;
	while (time(NULL) < end) {
		uint32_t h, pitch;
		uint64_t size, cookie;
		uint8_t *m;

		if (drmModeCreateDumbBuffer(fd, 1024, 512, 32, 0, &h, &pitch,
		    &size) != 0 ||
		    drmModeMapDumbBuffer(fd, h, &cookie) != 0) {
			perror("CREATE_DUMB/MAP_DUMB");
			return (1);
		}
		m = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    (off_t)cookie);
		if (m == MAP_FAILED) {
			perror("mmap");
			return (1);
		}
		pthread_mutex_lock(&victim.mtx);
		victim.map = m;
		victim.size = size;
		pthread_mutex_unlock(&victim.mtx);

		usleep(2000);		/* let the faulters get going */
		/* The driver drops its hold while the pages are being faulted. */
		drmModeDestroyDumbBuffer(fd, h);
		usleep(1000);

		pthread_mutex_lock(&victim.mtx);
		victim.map = NULL;
		pthread_mutex_unlock(&victim.mtx);
		munmap(m, size);
		rounds++;
	}
	stop = 1;
	for (i = 0; i < NFAULT; i++)
		pthread_join(tf[i], NULL);
	for (i = 0; i < NCHURN; i++)
		pthread_join(tc[i], NULL);
	close(fd);
	printf("faulttest: %lu buffers freed under fault load\n", rounds);
	return (0);
}
