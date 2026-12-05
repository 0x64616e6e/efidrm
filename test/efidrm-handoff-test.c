/* SPDX-License-Identifier: BSD-2-Clause */

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <xf86drm.h>
#include <xf86drmMode.h>

static int checks, failures;

#define CHECK(cond, name) do {						\
	checks++;							\
	if (cond)							\
		printf("ok    %s\n", name);				\
	else {								\
		printf("FAIL  %s (errno %d: %s)\n", name, errno,	\
		    strerror(errno));					\
		failures++;						\
	}								\
} while (0)

static int
request_handoff(void)
{
	int one = 1;

	return (sysctlbyname("hw.gpufixture_request", NULL, NULL, &one,
	    sizeof(one)));
}

static int
set_int(const char *name, int value)
{

	return (sysctlbyname(name, NULL, NULL, &value, sizeof(value)));
}

static int
set_fail_before(int value)
{

	return (set_int("hw.gpufixture_fail_before", value));
}

static int
get_int(const char *name, int *value)
{
	size_t size = sizeof(*value);

	return (sysctlbyname(name, value, &size, NULL, 0));
}

static int
get_u64(const char *name, uint64_t *value)
{
	size_t size = sizeof(*value);

	return (sysctlbyname(name, value, &size, NULL, 0));
}

static int
state_is(const char *expected)
{
	char state[32];
	size_t size = sizeof(state);

	if (sysctlbyname("hw.efidrm_handoff_state", state, &size, NULL, 0) != 0)
		return (0);
	return (strcmp(state, expected) == 0);
}

static int
check_resources(int fd)
{
	drmModeResPtr res;

	res = drmModeGetResources(fd);
	if (res == NULL)
		return (0);
	CHECK(res->count_crtcs == 1 && res->count_connectors == 1,
	    "GETRESOURCES works");
	drmModeFreeResources(res);
	return (1);
}

static void
fill(uint32_t *pixels, size_t size, uint32_t seed)
{
	size_t i;

	for (i = 0; i < size / sizeof(*pixels); i++)
		pixels[i] = seed + (uint32_t)i;
}

static int
verify(const uint32_t *pixels, size_t size, uint32_t seed)
{
	size_t i;

	for (i = 0; i < size / sizeof(*pixels); i++) {
		if (pixels[i] != seed + (uint32_t)i)
			return (0);
	}
	return (1);
}

static void
test_open(void)
{
	drmModeResPtr res;
	int error, fd, touched;

	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "open card0 before hand-off");
	if (fd < 0)
		return;
	res = drmModeGetResources(fd);
	CHECK(res != NULL, "initial KMS resources");
	if (res != NULL)
		drmModeFreeResources(res);
	errno = 0;
	error = request_handoff();
	CHECK(error != 0 && errno == EBUSY, "open fd makes hand-off EBUSY");
	CHECK(state_is("efi-active"), "busy refusal leaves efidrm active");
	check_resources(fd);
	close(fd);
	CHECK(request_handoff() == 0, "close permits a successful retry");
	CHECK(state_is("gpu-active"), "native fixture owns the display");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 1,
	    "fixture recorded native touch");
	errno = 0;
	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "native fixture card0 is published");
	if (fd >= 0) {
		drmVersionPtr version = drmGetVersion(fd);
		CHECK(version != NULL && strcmp(version->name, "gpufixture") == 0,
		    "card0 belongs to gpufixture, not efidrm");
		if (version != NULL)
			drmFreeVersion(version);
		check_resources(fd);
		close(fd);
	}
}

static void
test_mapping(void)
{
	unsigned char before[4096], after[4096];
	uint64_t cookie, size, bytes, fb_addr;
	uint32_t handle, pitch, *pixels;
	int fd, memfd, touched;

	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "open for detached GEM mapping");
	if (fd < 0)
		return;
	CHECK(drmModeCreateDumbBuffer(fd, 64, 64, 32, 0, &handle, &pitch,
	    &size) == 0, "CREATE_DUMB");
	CHECK(drmModeMapDumbBuffer(fd, handle, &cookie) == 0, "MAP_DUMB");
	pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    (off_t)cookie);
	CHECK(pixels != MAP_FAILED, "mmap GEM object");
	if (pixels == MAP_FAILED)
		return;
	fill(pixels, size, 0x12340000);
	CHECK(drmModeDestroyDumbBuffer(fd, handle) == 0,
	    "destroy handle before quiescence");
	close(fd);
	CHECK(verify(pixels, size, 0x12340000),
	    "mapping survives its handle and last close");
	CHECK(get_u64("hw.efidrm_buf_bytes", &bytes) == 0 && bytes == 0,
	    "no driver-owned GEM allocation remains");
	CHECK(request_handoff() == 0, "detached mapping does not block hand-off");
	CHECK(state_is("gpu-active"), "native fixture active with detached mapping");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 1,
	    "native touch completed");
	CHECK(verify(pixels, size, 0x12340000),
	    "detached pixels survive native takeover");
	CHECK(get_u64("hw.efidrm_fb_addr", &fb_addr) == 0, "read EFI fb address");
	memfd = open("/dev/mem", O_RDONLY | O_CLOEXEC);
	CHECK(memfd >= 0, "open /dev/mem for pixel isolation");
	if (memfd >= 0) {
		CHECK(pread(memfd, before, sizeof(before), (off_t)fb_addr) ==
		    sizeof(before), "read native frame before detached write");
		fill(pixels, size, 0x56780000);
		CHECK(verify(pixels, size, 0x56780000),
		    "detached RAM remains writable after takeover");
		CHECK(pread(memfd, after, sizeof(after), (off_t)fb_addr) ==
		    sizeof(after), "read native frame after detached write");
		CHECK(memcmp(before, after, sizeof(before)) == 0,
		    "detached writes do not alter native scanout");
		close(memfd);
	}
	munmap(pixels, size);
}

static void
test_pretouch(void)
{
	int error, fd, touched;

	CHECK(set_fail_before(1) == 0, "arm pre-touch failure");
	errno = 0;
	error = request_handoff();
	CHECK(error != 0 && errno == ENXIO, "native attach reports pre-touch failure");
	CHECK(state_is("efi-active"), "pre-touch failure restores efidrm state");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 0,
	    "no native touch occurred");
	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "restored card0 opens");
	if (fd >= 0) {
		check_resources(fd);
		close(fd);
	}
	CHECK(set_fail_before(0) == 0, "disarm failure for a later retry");
}

static void
test_console(void)
{
	int error, fd, i, touched;

	CHECK(system("pgrep -x bootscreen >/dev/null 2>&1") == 0,
	    "bootscreen owns efidrm before the request");
	errno = 0;
	error = request_handoff();
	CHECK(error != 0 && errno == EBUSY, "active console writer makes hand-off EBUSY");
	CHECK(state_is("efi-active"), "console refusal leaves efidrm active");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 0,
	    "console refusal occurs before native touch");
	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "console refusal leaves card0 available");
	if (fd >= 0) {
		check_resources(fd);
		close(fd);
	}
	CHECK(system("pgrep -x bootscreen >/dev/null 2>&1") == 0,
	    "console writer survives the refused request");
	CHECK(system("/usr/local/bin/bootscreenctl QUIT >/dev/null 2>&1") == 0,
	    "quiesce the actual console writer");
	for (i = 0; i < 100 && system("pgrep -x bootscreen >/dev/null 2>&1") == 0;
	    i++)
		usleep(100000);
	CHECK(system("pgrep -x bootscreen >/dev/null 2>&1") != 0,
	    "console writer and its fds are gone before retry");
	CHECK(request_handoff() == 0, "hand-off succeeds after console writer exits");
	CHECK(state_is("gpu-active"), "console retry reaches native ownership");
}

static void
test_posttouch(void)
{
	int error, touched;

	CHECK(set_int("hw.gpufixture_fail_after", 1) == 0,
	    "arm post-touch failure");
	errno = 0;
	error = request_handoff();
	CHECK(error != 0 && errno == ENXIO, "native attach reports post-touch failure");
	CHECK(state_is("recovery"), "post-touch failure enters recovery");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 1,
	    "native touch occurred before failure");
	errno = 0;
	CHECK(open("/dev/dri/card0", O_RDWR | O_CLOEXEC) < 0,
	    "recovery does not republish efidrm card0");
	errno = 0;
	error = request_handoff();
	CHECK(error != 0 && errno == ENODEV, "recovery rejects another attach");
}

struct request_result {
	int error;
	int reason;
};

static void *
request_thread(void *arg)
{
	struct request_result *result = arg;

	errno = 0;
	result->error = request_handoff();
	result->reason = errno;
	return (NULL);
}

static void
test_race(void)
{
	pthread_t threads[8];
	struct request_result results[8];
	int attaches, created = 0, i, requests, successes = 0, refused = 0;

	for (i = 0; i < 8; i++) {
		results[i].error = results[i].reason = 0;
		if (pthread_create(&threads[i], NULL, request_thread, &results[i]) == 0)
			created++;
	}
	CHECK(created == 8, "eight request racers started");
	for (i = 0; i < created; i++)
		pthread_join(threads[i], NULL);
	for (i = 0; i < created; i++) {
		if (results[i].error == 0)
			successes++;
		else if (results[i].reason == EBUSY || results[i].reason == EALREADY)
			refused++;
	}
	CHECK(successes == 1, "exactly one request succeeds");
	CHECK(refused == created - 1, "all losers get EBUSY or EALREADY");
	CHECK(state_is("gpu-active"), "raced requests finish gpu-active");
	CHECK(get_int("hw.gpufixture_attaches", &attaches) == 0 && attaches == 1,
	    "native attach runs exactly once");
	CHECK(get_int("hw.efidrm_handoff_requests", &requests) == 0 && requests == 8,
	    "all eight requests are accounted");
}

static void
test_open_race(void)
{
	pthread_t thread;
	struct request_result result;
	int error, fd = -1, i, touched;

	CHECK(set_fail_before(1) == 0, "arm pre-touch failure for open race");
	CHECK(set_int("hw.efidrm_handoff_delay", 50) == 0,
	    "open the deterministic quiescing window");
	result.error = result.reason = 0;
	CHECK(pthread_create(&thread, NULL, request_thread, &result) == 0,
	    "start delayed hand-off request");
	for (i = 0; i < 1000 && !state_is("quiescing"); i++)
		usleep(1000);
	CHECK(state_is("quiescing"), "request reached quiescing state");
	errno = 0;
	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	error = errno;
	CHECK(fd < 0 && error == EBUSY, "new open races quiescence and gets EBUSY");
	if (fd >= 0)
		close(fd);
	pthread_join(thread, NULL);
	CHECK(result.error != 0 && result.reason == ENXIO,
	    "delayed request completes its pre-touch failure");
	CHECK(state_is("efi-active"), "open race leaves restored efidrm active");
	CHECK(set_int("hw.efidrm_handoff_delay", 0) == 0,
	    "close the test quiescing window");
	CHECK(set_fail_before(0) == 0, "allow close/retry success");
	fd = open("/dev/dri/card0", O_RDWR | O_CLOEXEC);
	CHECK(fd >= 0, "restored card0 still opens");
	if (fd >= 0) {
		check_resources(fd);
		close(fd);
	}
	CHECK(request_handoff() == 0, "close and retry succeeds after open race");
	CHECK(state_is("gpu-active"), "open race retry reaches gpu-active");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 1,
	    "open race retry touches native fixture once");
}

static void
test_retry(void)
{
	int touched;

	CHECK(request_handoff() == 0, "later request succeeds after restoration");
	CHECK(state_is("gpu-active"), "retry reaches native ownership");
	CHECK(get_int("hw.gpufixture_touched", &touched) == 0 && touched == 1,
	    "retry records native touch");
}

int
main(int argc, char **argv)
{

	if (argc != 2 || (strcmp(argv[1], "open") != 0 &&
	    strcmp(argv[1], "mapping") != 0 && strcmp(argv[1], "pretouch") != 0 &&
	    strcmp(argv[1], "retry") != 0 && strcmp(argv[1], "posttouch") != 0 &&
	    strcmp(argv[1], "race") != 0 && strcmp(argv[1], "open-race") != 0 &&
	    strcmp(argv[1], "console") != 0)) {
		fprintf(stderr,
		    "usage: %s open|mapping|pretouch|retry|posttouch|race|open-race|console\n",
		    argv[0]);
		return (1);
	}
	if (strcmp(argv[1], "open") == 0)
		test_open();
	else if (strcmp(argv[1], "mapping") == 0)
		test_mapping();
	else if (strcmp(argv[1], "pretouch") == 0)
		test_pretouch();
	else if (strcmp(argv[1], "posttouch") == 0)
		test_posttouch();
	else if (strcmp(argv[1], "console") == 0)
		test_console();
	else if (strcmp(argv[1], "race") == 0)
		test_race();
	else if (strcmp(argv[1], "open-race") == 0)
		test_open_race();
	else
		test_retry();
	printf("efidrm-handoff-test %s: %d checks, %d failures\n", argv[1],
	    checks, failures);
	return (failures != 0);
}
