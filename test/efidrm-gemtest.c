/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 Este Systems
 *
 * efidrm-gemtest — buffer lifetime and per-open handle regression test
 * (docs/gem-design.md).  It checks that
 *   - a mapping outlives DESTROY_DUMB, close(2) and (with a hold time)
 *     kldunload, and still holds its own pixels;
 *   - mmap is bounded by the buffer's size and new buffers read as zero;
 *   - a handle can only be dropped as often as it was acquired, so a
 *     framebuffer's buffer cannot be freed underneath it;
 *   - handles and framebuffer removal are private to the open that owns
 *     them, while PRIME still shares a buffer between opens;
 *   - closing an open reclaims its framebuffers.
 *
 * One step issues SETCRTC, so this is a scanout test: never run it while
 * a GPU vendor driver is loaded (README, "Safety").
 *
 *   ./efidrm-gemtest /dev/dri/card0
 *   ./efidrm-gemtest /dev/dri/card0 10   # then kldunload within 10 s
 */

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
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

struct buf {
	uint32_t handle, pitch;
	uint64_t size;
};

static int
buf_create(int fd, uint32_t w, uint32_t h, struct buf *b)
{

	return (drmModeCreateDumbBuffer(fd, w, h, 32, 0, &b->handle,
	    &b->pitch, &b->size));
}

static void *
buf_map(int fd, uint32_t handle, size_t len, off_t extra)
{
	uint64_t cookie;

	if (drmModeMapDumbBuffer(fd, handle, &cookie) != 0)
		return (MAP_FAILED);
	return (mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cookie + extra));
}

static void
fill(uint32_t *px, size_t bytes, uint32_t seed)
{
	size_t i;

	for (i = 0; i < bytes / sizeof(*px); i++)
		px[i] = seed + (uint32_t)i;
}

static int
verify(const uint32_t *px, size_t bytes, uint32_t seed)
{
	size_t i;

	for (i = 0; i < bytes / sizeof(*px); i++) {
		if (px[i] != seed + (uint32_t)i)
			return (0);
	}
	return (1);
}

int
main(int argc, char **argv)
{
	const char *path = argc > 1 ? argv[1] : "/dev/dri/card0";
	int hold = argc > 2 ? atoi(argv[2]) : 0;
	drmModeConnectorPtr conn;
	drmModeResPtr res;
	drmModeFBPtr fbinfo;
	struct buf a, b, c;
	uint32_t *ma, *mb, *mc, *m2, fb_a, fb_c, h2, same, w, h;
	uint64_t cookie;
	drm_magic_t magic;
	size_t i, page = (size_t)getpagesize();
	void *p;
	int fd, fd2, prime, zero;

	fd = open(path, O_RDWR | O_CLOEXEC);
	fd2 = open(path, O_RDWR | O_CLOEXEC);
	if (fd < 0 || fd2 < 0) {
		perror(path);
		return (1);
	}
	res = drmModeGetResources(fd);
	if (res == NULL || res->count_crtcs != 1 || res->count_connectors != 1) {
		fprintf(stderr, "unexpected mode resources\n");
		return (1);
	}
	conn = drmModeGetConnector(fd, res->connectors[0]);
	if (conn == NULL || conn->count_modes != 1) {
		fprintf(stderr, "unexpected connector\n");
		return (1);
	}
	w = conn->modes[0].hdisplay;
	h = conn->modes[0].vdisplay;

	/* --- zero fill, bounds, and a mapping that outlives its handle --- */
	CHECK(buf_create(fd, w, h, &a) == 0, "CREATE_DUMB");
	ma = buf_map(fd, a.handle, a.size, 0);
	CHECK(ma != MAP_FAILED, "mmap whole buffer");
	if (ma == MAP_FAILED)
		return (1);
	for (zero = 1, i = 0; i < a.size / sizeof(*ma); i++)
		zero &= ma[i] == 0;
	CHECK(zero, "new buffer is zero-filled");

	p = buf_map(fd, a.handle, a.size + page, 0);
	CHECK(p == MAP_FAILED && errno == EINVAL, "mmap past the end is refused");
	p = buf_map(fd, a.handle, page, (off_t)a.size);
	CHECK(p == MAP_FAILED && errno == EINVAL, "mmap at the end is refused");
	p = buf_map(fd, a.handle, page, (off_t)(a.size - page));
	CHECK(p != MAP_FAILED, "mmap of the last page");
	fill(ma, a.size, 0xa0000000);
	CHECK(p != MAP_FAILED && ((uint32_t *)p)[0] ==
	    0xa0000000 + (uint32_t)((a.size - page) / 4),
	    "offset mapping sees the same pages");
	if (p != MAP_FAILED)
		munmap(p, page);

	/* --- handle references cannot be over-dropped --- */
	CHECK(drmModeAddFB(fd, w, h, 24, 32, a.pitch, a.handle, &fb_a) == 0,
	    "ADDFB");
	CHECK(drmModeDestroyDumbBuffer(fd, a.handle) == 0, "DESTROY_DUMB");
	CHECK_ERR(drmModeDestroyDumbBuffer(fd, a.handle), ENOENT,
	    "second DESTROY_DUMB is ENOENT");
	CHECK_ERR(drmCloseBufferHandle(fd, a.handle), ENOENT,
	    "GEM_CLOSE of the dead handle is ENOENT");
	CHECK_ERR(drmModeMapDumbBuffer(fd, a.handle, &cookie), ENOENT,
	    "MAP_DUMB of the dead handle is ENOENT");
	CHECK(verify(ma, a.size, 0xa0000000),
	    "mapping intact after its handle is destroyed");
	fill(ma, a.size, 0xa1000000);
	CHECK(drmModeSetCrtc(fd, res->crtcs[0], fb_a, 0, 0,
	    &conn->connector_id, 1, &conn->modes[0]) == 0,
	    "SETCRTC from a framebuffer whose handle is gone");
	fbinfo = drmModeGetFB(fd, fb_a);
	CHECK(fbinfo != NULL && fbinfo->handle == 0,
	    "GETFB reports no handle once it is closed");
	if (fbinfo != NULL)
		drmModeFreeFB(fbinfo);

	/* --- handles are private to their open --- */
	CHECK(buf_create(fd, w, h, &b) == 0, "CREATE_DUMB (second buffer)");
	mb = buf_map(fd, b.handle, b.size, 0);
	CHECK(mb != MAP_FAILED, "mmap second buffer");
	if (mb == MAP_FAILED)
		return (1);
	fill(mb, b.size, 0xb0000000);
	CHECK_ERR(drmModeMapDumbBuffer(fd2, b.handle, &cookie), ENOENT,
	    "other open: MAP_DUMB of a foreign handle is ENOENT");
	p = mmap(NULL, b.size, PROT_READ | PROT_WRITE, MAP_SHARED, fd2,
	    (off_t)((uint64_t)b.handle << 32));
	CHECK(p == MAP_FAILED, "other open: mmap of a foreign cookie fails");
	CHECK_ERR(drmModeAddFB(fd2, w, h, 24, 32, b.pitch, b.handle, &fb_c),
	    ENOENT, "other open: ADDFB of a foreign handle is ENOENT");
	CHECK_ERR(drmModeDestroyDumbBuffer(fd2, b.handle), ENOENT,
	    "other open: DESTROY_DUMB of a foreign handle is ENOENT");
	CHECK_ERR(drmModeRmFB(fd2, fb_a), ENOENT,
	    "other open: RMFB of a foreign framebuffer is ENOENT");

	/* --- PRIME: same open counts references, other opens share --- */
	CHECK(drmPrimeHandleToFD(fd, b.handle, DRM_CLOEXEC, &prime) == 0,
	    "PRIME export");
	CHECK(drmPrimeFDToHandle(fd, prime, &same) == 0 && same == b.handle,
	    "same-open import returns the existing handle");
	CHECK(drmCloseBufferHandle(fd, same) == 0, "GEM_CLOSE of the import");
	CHECK(drmModeMapDumbBuffer(fd, b.handle, &cookie) == 0,
	    "original handle survives the import's GEM_CLOSE");
	/* PRIME needs an authenticated open: the master vouches for fd2,
	 * the way wlroots' allocator reopen does. */
	CHECK(drmGetMagic(fd2, &magic) == 0 && drmAuthMagic(fd, magic) == 0,
	    "other open: authenticated by the master");
	CHECK(drmPrimeFDToHandle(fd2, prime, &h2) == 0,
	    "other open: PRIME import");
	m2 = buf_map(fd2, h2, b.size, 0);
	CHECK(m2 != MAP_FAILED && verify(m2, b.size, 0xb0000000),
	    "other open: imported buffer shows the exporter's pixels");
	if (m2 != MAP_FAILED)
		munmap(m2, b.size);
	CHECK(drmModeDestroyDumbBuffer(fd, b.handle) == 0,
	    "exporter destroys its handle");
	CHECK_ERR(drmModeDestroyDumbBuffer(fd, b.handle), ENOENT,
	    "exporter cannot drop the importer's reference");
	m2 = buf_map(fd2, h2, b.size, 0);
	CHECK(m2 != MAP_FAILED && verify(m2, b.size, 0xb0000000),
	    "other open: import still valid after the exporter's destroy");
	if (m2 != MAP_FAILED)
		munmap(m2, b.size);
	close(prime);

	/* --- close reclaims the open's framebuffers and handles --- */
	CHECK(buf_create(fd2, w, h, &c) == 0, "other open: CREATE_DUMB");
	mc = buf_map(fd2, c.handle, c.size, 0);
	CHECK(mc != MAP_FAILED, "other open: mmap");
	if (mc == MAP_FAILED)
		return (1);
	fill(mc, c.size, 0xc0000000);
	CHECK(drmModeAddFB(fd2, w, h, 24, 32, c.pitch, c.handle, &fb_c) == 0,
	    "other open: ADDFB");
	fbinfo = drmModeGetFB(fd, fb_c);
	CHECK(fbinfo != NULL, "framebuffer ids are visible to every open");
	if (fbinfo != NULL)
		drmModeFreeFB(fbinfo);
	close(fd2);
	errno = 0;
	fbinfo = drmModeGetFB(fd, fb_c);
	CHECK(fbinfo == NULL && errno == ENOENT,
	    "close removed the open's framebuffers");
	CHECK(verify(mc, c.size, 0xc0000000), "mapping intact after close");

	/* --- the current scanout buffer goes away with its open, too --- */
	drmModeFreeConnector(conn);
	drmModeFreeResources(res);
	close(fd);
	CHECK(verify(ma, a.size, 0xa1000000) && verify(mb, b.size, 0xb0000000),
	    "all mappings intact after the last close");

	if (hold > 0) {
		printf("holding 3 mappings with no fd for %d s: "
		    "kldunload efidrm now\n", hold);
		fflush(stdout);
		sleep((unsigned int)hold);
		CHECK(verify(ma, a.size, 0xa1000000) &&
		    verify(mb, b.size, 0xb0000000) &&
		    verify(mc, c.size, 0xc0000000),
		    "mappings intact after the hold");
		fill(ma, a.size, 1);
		fill(mb, b.size, 2);
		fill(mc, c.size, 3);
		CHECK(verify(ma, a.size, 1) && verify(mb, b.size, 2) &&
		    verify(mc, c.size, 3), "mappings writable after the hold");
	}
	munmap(ma, a.size);
	munmap(mb, b.size);
	munmap(mc, c.size);

	printf("%s\n", failures == 0 ? "PASS" : "FAIL");
	return (failures != 0);
}
