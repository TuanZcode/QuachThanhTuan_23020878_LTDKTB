/*
 * test_sbpipe.c - Comprehensive test suite for sbpipe character drive
 *
 * Covers every requirement in the specification:
 *   TC-01: /dev/sbpipe0 & /dev/sbpipe1 independence + capacity paramete
 *   TC-02: stream_open() -> lseek()/pread()/pwrite() return ESPIPE
 *   TC-03: FIFO read() order, partial drain, ring-buffer wrap-around
 *   TC-04: Blocking read() on empty buffer when writer open wakes on write
 *   TC-05: read() returns 0 (EOF) when buffer empty & no writers open
 *   TC-06: write() with free space stores max possible bytes and returns count
 *   TC-07: Blocking write() on full buffer sleeps until reader frees space
 *   TC-08: write() <= 64 bytes is atomic (waits for full fit, never interleaves)
 *   TC-09: O_NONBLOCK read()/write() return -1 / EAGAIN when would block
 *   TC-10: Signal interrupts sleeping read()/write() (-ERESTARTSYS -> EINTR)
 *   TC-11: Invalid/straddling user pointer returns EFAULT; buffer unchanged
 *   TC-12: poll() readiness (POLLIN, POLLOUT, POLLHUP) and wakeup
 *   TC-14: 4-writer + 4-reader multi-threaded stress test (>= 60s default 65s)
 *   TC-15: Concurrent mixed-size (> 64B) byte-accounting test on /dev/sbpipe1
 *
 * (TC-13 rmmod refcount & TC-16 dmesg verification are run by run_tests.sh)
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"
#define ATOMIC_MAX 64U
#define PKT_MAGIC 0x53425050U /* "SBPP" */

static size_t g_capacity = 4096;
static int g_stress_secs = 65;

static long long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void sleep_ms(long ms)
{
	struct timespec req, rem;

	req.tv_sec = ms / 1000;
	req.tv_nsec = (ms % 1000) * 1000000L;
	while (nanosleep(&req, &rem) == -1 && errno == EINTR)
		req = rem;
}

static size_t read_sysfs_capacity(void)
{
	FILE *f = fopen("/sys/module/sbpipe/parameters/capacity", "r");
	unsigned long val = 0;

	if (!f)
		return 4096;
	if (fscanf(f, "%lu", &val) != 1 || val == 0)
		val = 4096;
	fclose(f);
	return (size_t)val;
}

static int drain_device(const char *path)
{
	int fd = open(path, O_RDONLY | O_NONBLOCK);
	uint8_t buf[1024];

	if (fd < 0)
		return -1;
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n > 0)
			continue;
		if (n == 0)
			break;
		if (errno == EAGAIN)
			break;
		if (errno == EINTR)
			continue;
		close(fd);
		return -1;
	}
	close(fd);
	return 0;
}

static int write_all(int fd, const void *buf, size_t len)
{
	const uint8_t *p = (const uint8_t *)buf;
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		off += (size_t)n;
	}
	return 0;
}

static int read_exact(int fd, void *buf, size_t len)
{
	uint8_t *p = (uint8_t *)buf;
	size_t off = 0;

	while (off < len) {
		ssize_t n = read(fd, p + off, len - off);
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (n == 0)
			return -1;
		off += (size_t)n;
	}
	return 0;
}

static uint64_t splitmix64(uint64_t x)
{
	x += 0x9e3779b97f4a7c15ULL;
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
	x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
	return x ^ (x >> 31);
}

/* --------------------------------------------------------------------------
 * TC-01: Two independent devices (/dev/sbpipe0, /dev/sbpipe1) & capacity
 * -------------------------------------------------------------------------- */
static int tc01_devices_and_isolation(void)
{
	struct stat st0, st1;
	int fd0 = -1, fd1 = -1;
	const char *msg0 = "DEVICE_ZERO_ONLY_DATA";
	const char *msg1 = "DEVICE_ONE_DIFFERENT_PAYLOAD";
	char rbuf[64];
	uint8_t *fill = NULL;
	size_t written = 0;
	ssize_t n;
	int rc = -1;

	if (stat(DEV0, &st0) != 0 || !S_ISCHR(st0.st_mode)) {
		fprintf(stderr, "  [ERR] %s missing or not a char device\n", DEV0);
		return -1;
	}
	if (stat(DEV1, &st1) != 0 || !S_ISCHR(st1.st_mode)) {
		fprintf(stderr, "  [ERR] %s missing or not a char device\n", DEV1);
		return -1;
	}

	fd0 = open(DEV0, O_RDWR | O_NONBLOCK);
	fd1 = open(DEV1, O_RDWR | O_NONBLOCK);
	if (fd0 < 0 || fd1 < 0) {
		perror("  [ERR] open devices");
		goto out;
	}

	if (write_all(fd0, msg0, strlen(msg0)) != 0 ||
	    write_all(fd1, msg1, strlen(msg1)) != 0) {
		perror("  [ERR] write isolation");
		goto out;
	}

	memset(rbuf, 0, sizeof(rbuf));
	n = read(fd1, rbuf, sizeof(rbuf));
	if (n != (ssize_t)strlen(msg1) || memcmp(rbuf, msg1, strlen(msg1)) != 0) {
		fprintf(stderr, "  [ERR] sbpipe1 data mismatch (n=%zd)\n", n);
		goto out;
	}

	memset(rbuf, 0, sizeof(rbuf));
	n = read(fd0, rbuf, sizeof(rbuf));
	if (n != (ssize_t)strlen(msg0) || memcmp(rbuf, msg0, strlen(msg0)) != 0) {
		fprintf(stderr, "  [ERR] sbpipe0 data mismatch (n=%zd)\n", n);
		goto out;
	}

	/* Verify actual buffer capacity matches sysfs parameter */
	fill = calloc(1, g_capacity + 256);
	if (!fill)
		goto out;
	memset(fill, 0x5A, g_capacity + 256);

	while (written < g_capacity + 256) {
		n = write(fd0, fill + written, 1);
		if (n < 0) {
			if (errno == EAGAIN)
				break;
			perror("  [ERR] capacity probe write");
			goto out;
		}
		written += (size_t)n;
	}
	if (written != g_capacity) {
		fprintf(stderr, "  [ERR] capacity mismatch: wrote %zu, expected %zu\n",
			written, g_capacity);
		goto out;
	}

	printf("  Device 0       : OPEN OK\n");
	printf("  Device 1       : OPEN OK\n");
	printf("  Write device 0 : %zu bytes\n", strlen(msg0));
	printf("  Read device 0  : %zu bytes - MATCH\n", strlen(msg0));
	printf("  Write device 1 : %zu bytes\n", strlen(msg1));
	printf("  Read device 1  : %zu bytes - MATCH\n", strlen(msg1));
	printf("  Isolation      : VERIFIED\n");
	printf("  Capacity       : wrote %zu bytes; expected %zu bytes; next write returned EAGAIN\n",
		   written, g_capacity);
	rc = 0;
out:
	free(fill);
	if (fd0 >= 0)
		close(fd0);
	if (fd1 >= 0)
		close(fd1);
	drain_device(DEV0);
	drain_device(DEV1);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-02: stream_open() -> lseek/pread/pwrite fail with ESPIPE
 * -------------------------------------------------------------------------- */
static int tc02_stream_espipe(void)
{
	int fd = open(DEV0, O_RDWR);
	char buf[8] = {0};
	int rc = -1;

	if (fd < 0) {
		perror("  [ERR] open");
		return -1;
	}

	if (lseek(fd, 0, SEEK_SET) != -1 || errno != ESPIPE) {
		fprintf(stderr, "  [ERR] lseek SEEK_SET expected ESPIPE, got errno=%d\n", errno);
		goto out;
	}
	if (lseek(fd, 10, SEEK_CUR) != -1 || errno != ESPIPE) {
		fprintf(stderr, "  [ERR] lseek SEEK_CUR expected ESPIPE, got errno=%d\n", errno);
		goto out;
	}
	if (lseek(fd, 0, SEEK_END) != -1 || errno != ESPIPE) {
		fprintf(stderr, "  [ERR] lseek SEEK_END expected ESPIPE, got errno=%d\n", errno);
		goto out;
	}
	if (pread(fd, buf, sizeof(buf), 0) != -1 || errno != ESPIPE) {
		fprintf(stderr, "  [ERR] pread expected ESPIPE, got errno=%d\n", errno);
		goto out;
	}
	if (pwrite(fd, buf, sizeof(buf), 0) != -1 || errno != ESPIPE) {
		fprintf(stderr, "  [ERR] pwrite expected ESPIPE, got errno=%d\n", errno);
		goto out;
	}

	printf("  lseek(SEEK_SET): ret=-1, errno=ESPIPE (%d)\n", ESPIPE);
	printf("  lseek(SEEK_CUR): ret=-1, errno=ESPIPE (%d)\n", ESPIPE);
	printf("  lseek(SEEK_END): ret=-1, errno=ESPIPE (%d)\n", ESPIPE);
	printf("  pread()		 : ret=-1, errno=ESPIPE (%d)\n", ESPIPE);
	printf("  pwrite()		: ret=-1, errno=ESPIPE (%d)\n", ESPIPE);
	rc = 0;
out:
	close(fd);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-03: FIFO read(), partial drain, and ring-buffer wrap-around
 * -------------------------------------------------------------------------- */
static int tc03_fifo_and_wraparound(void)
{
	int fd = open(DEV0, O_RDWR | O_NONBLOCK);
	const char *seq = "0123456789ABCDEF";
	char small[32];
	uint8_t *wbuf = NULL, *rbuf = NULL;
	size_t step1, step2, remain;
	ssize_t n;
	int rc = -1;

	if (fd < 0) {
		perror("  [ERR] open");
		return -1;
	}

	if (write_all(fd, seq, 16) != 0) {
		perror("  [ERR] write seq");
		goto out;
	}

	memset(small, 0, sizeof(small));
	n = read(fd, small, 5);
	if (n != 5 || memcmp(small, "01234", 5) != 0) {
		fprintf(stderr, "  [ERR] first partial read mismatch (n=%zd)\n", n);
		goto out;
	}

	memset(small, 0, sizeof(small));
	n = read(fd, small, 20);
	if (n != 11 || memcmp(small, "56789ABCDEF", 11) != 0) {
		fprintf(stderr, "  [ERR] second partial read mismatch (n=%zd)\n", n);
		goto out;
	}

	/* Now test ring buffer wrap-around */
	step1 = (g_capacity > 128) ? (g_capacity - 32) : g_capacity;
	step2 = step1 / 2;
	remain = step1 - step2;

	wbuf = malloc(step1);
	rbuf = malloc(step1);
	if (!wbuf || !rbuf)
		goto out;

	for (size_t i = 0; i < step1; i++)
		wbuf[i] = (uint8_t)((i * 7 + 3) & 0xFF);

	if (write_all(fd, wbuf, step1) != 0) {
		perror("  [ERR] wrap step1 write");
		goto out;
	}
	if (read_exact(fd, rbuf, step2) != 0 || memcmp(rbuf, wbuf, step2) != 0) {
		fprintf(stderr, "  [ERR] wrap step2 read mismatch\n");
		goto out;
	}

	/* Writing step2 bytes forces head to wrap around capacity */
	for (size_t i = 0; i < step2; i++)
		wbuf[i] = (uint8_t)((i * 13 + 11) & 0xFF);
	if (write_all(fd, wbuf, step2) != 0) {
		perror("  [ERR] wrap second write");
		goto out;
	}

	/* Read remaining (remain bytes from step1 + step2 bytes just written) */
	if (read_exact(fd, rbuf, remain) != 0) {
		fprintf(stderr, "  [ERR] wrap tail read failed\n");
		goto out;
	}
	for (size_t i = 0; i < remain; i++) {
		uint8_t exp = (uint8_t)(((step2 + i) * 7 + 3) & 0xFF);
		if (rbuf[i] != exp) {
			fprintf(stderr, "  [ERR] wrap tail byte %zu mismatch\n", i);
			goto out;
		}
	}
	if (read_exact(fd, rbuf, step2) != 0 || memcmp(rbuf, wbuf, step2) != 0) {
		fprintf(stderr, "  [ERR] wrap wrapped-part mismatch\n");
		goto out;
	}

	printf("  FIFO order	 : 16 bytes written; reads returned 5 + 11 bytes in order\n");
	printf("  Ring wraparound: step1=%zu, drained=%zu, wrapped write=%zu bytes; data matched\n",
		   step1, step2, step2);
	rc = 0;
out:
	free(wbuf);
	free(rbuf);
	close(fd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-04: Blocking read() on empty buffer when writer open wakes up on write
 * -------------------------------------------------------------------------- */
struct tc04_ctx {
	int rfd;
	atomic_int done;
	ssize_t n;
	int err;
	char buf[32];
};

static void *tc04_reader_fn(void *arg)
{
	struct tc04_ctx *c = (struct tc04_ctx *)arg;

	c->n = read(c->rfd, c->buf, sizeof(c->buf));
	c->err = (c->n < 0) ? errno : 0;
	atomic_store(&c->done, 1);
	return NULL;
}

static int tc04_blocking_read_wakeup(void)
{
	int wfd = open(DEV0, O_WRONLY);
	int rfd = open(DEV0, O_RDONLY);
	struct tc04_ctx ctx;
	pthread_t tid;
	long long t0, elapsed;
	const char *msg = "WAKEUP_DATA";
	int rc = -1;

	if (wfd < 0 || rfd < 0) {
		perror("  [ERR] open");
		if (wfd >= 0) close(wfd);
		if (rfd >= 0) close(rfd);
		return -1;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.rfd = rfd;
	atomic_init(&ctx.done, 0);

	t0 = now_ms();
	if (pthread_create(&tid, NULL, tc04_reader_fn, &ctx) != 0) {
		perror("  [ERR] pthread_create");
		goto out;
	}

	sleep_ms(220);
	if (atomic_load(&ctx.done) != 0) {
		fprintf(stderr, "  [ERR] reader returned prematurely without data\n");
		pthread_join(tid, NULL);
		goto out;
	}

	if (write_all(wfd, msg, strlen(msg)) != 0) {
		perror("  [ERR] write wakeup");
		pthread_join(tid, NULL);
		goto out;
	}

	pthread_join(tid, NULL);
	elapsed = now_ms() - t0;

	if (ctx.n != (ssize_t)strlen(msg) || memcmp(ctx.buf, msg, strlen(msg)) != 0) {
		fprintf(stderr, "  [ERR] reader got n=%zd (err=%d)\n", ctx.n, ctx.err);
		goto out;
	}
	if (elapsed < 180) {
		fprintf(stderr, "  [ERR] reader did not block long enough (%lld ms)\n", elapsed);
		goto out;
	}

	printf("  Reader blocked : YES\n");
	printf("  Wait time      : %lld ms\n", elapsed);
	printf("  Writer data    : %s\n", msg);
	printf("  Reader received: %zd bytes - MATCH\n", ctx.n);
	rc = 0;
out:
	close(wfd);
	close(rfd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-05: read() on empty buffer with no writers open returns 0 (EOF)
 * -------------------------------------------------------------------------- */
static int tc05_read_eof_no_writers(void)
{
	int rfd = -1, rfd_nb = -1, wfd = -1;
	char buf[32];
	struct tc04_ctx ctx;
	pthread_t tid;
	ssize_t n;
	int rc = -1;

	/* Part A & B: no writers open at all */
	rfd = open(DEV0, O_RDONLY);
	rfd_nb = open(DEV0, O_RDONLY | O_NONBLOCK);
	if (rfd < 0 || rfd_nb < 0) {
		perror("  [ERR] open");
		goto out;
	}

	n = read(rfd, buf, sizeof(buf));
	if (n != 0) {
		fprintf(stderr, "  [ERR] blocking read with no writers returned %zd (exp 0)\n", n);
		goto out;
	}
	n = read(rfd_nb, buf, sizeof(buf));
	if (n != 0) {
		fprintf(stderr, "  [ERR] nonblock read with no writers returned %zd (exp 0)\n", n);
		goto out;
	}
	close(rfd);
	close(rfd_nb);
	rfd = rfd_nb = -1;

	/* Part C: reader blocks while writer open, wakes with 0 when writer closes */
	wfd = open(DEV0, O_WRONLY);
	rfd = open(DEV0, O_RDONLY);
	if (wfd < 0 || rfd < 0) {
		perror("  [ERR] open Part C");
		goto out;
	}

	memset(&ctx, 0, sizeof(ctx));
	ctx.rfd = rfd;
	atomic_init(&ctx.done, 0);
	if (pthread_create(&tid, NULL, tc04_reader_fn, &ctx) != 0) {
		perror("  [ERR] pthread_create");
		goto out;
	}

	sleep_ms(180);
	if (atomic_load(&ctx.done) != 0) {
		fprintf(stderr, "  [ERR] reader returned before writer closed\n");
		pthread_join(tid, NULL);
		goto out;
	}

	close(wfd);
	wfd = -1;
	pthread_join(tid, NULL);

	if (ctx.n != 0) {
		fprintf(stderr, "  [ERR] reader after last writer close got %zd (exp 0)\n", ctx.n);
		goto out;
	}
	close(rfd);
	rfd = -1;

	/* Part D: writer writes data then closes; reader drains data then gets EOF */
	wfd = open(DEV0, O_WRONLY);
	rfd = open(DEV0, O_RDONLY);
	if (wfd < 0 || rfd < 0)
		goto out;
	if (write_all(wfd, "TAIL", 4) != 0)
		goto out;
	close(wfd);
	wfd = -1;

	n = read(rfd, buf, sizeof(buf));
	if (n != 4 || memcmp(buf, "TAIL", 4) != 0) {
		fprintf(stderr, "  [ERR] drain after close failed (n=%zd)\n", n);
		goto out;
	}
	n = read(rfd, buf, sizeof(buf));
	if (n != 0) {
		fprintf(stderr, "  [ERR] read after draining tail returned %zd (exp 0)\n", n);
		goto out;
	}

	printf("  No-writer EOF  : blocking read=0, nonblocking read=0\n");
	printf("  Last writer	: close woke reader; read=0\n");
	printf("  Buffered EOF   : read 4 bytes \"TAIL\" then read=0\n");
	rc = 0;
out:
	if (wfd >= 0) close(wfd);
	if (rfd >= 0) close(rfd);
	if (rfd_nb >= 0) close(rfd_nb);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-06: write() with free space stores max possible bytes and returns count
 * -------------------------------------------------------------------------- */
static int tc06_write_max_possible(void)
{
	int fd = open(DEV0, O_RDWR);
	size_t prefill = (g_capacity > 128) ? 100 : (g_capacity / 4);
	size_t remain = g_capacity - prefill;
	uint8_t *wbuf = malloc(g_capacity + 512);
	uint8_t *rbuf = malloc(g_capacity);
	ssize_t n;
	int rc = -1;

	if (fd < 0 || !wbuf || !rbuf) {
		perror("  [ERR] setup");
		goto out;
	}

	for (size_t i = 0; i < g_capacity + 512; i++)
		wbuf[i] = (uint8_t)(i & 0xFF);

	if (write_all(fd, wbuf, prefill) != 0) {
		perror("  [ERR] prefill");
		goto out;
	}

	/* Request > 64 bytes and > remaining space: must store exactly remain */
	n = write(fd, wbuf + prefill, remain + 512);
	if (n != (ssize_t)remain) {
		fprintf(stderr, "  [ERR] write returned %zd, expected %zu\n", n, remain);
		goto out;
	}

	if (read_exact(fd, rbuf, g_capacity) != 0 || memcmp(rbuf, wbuf, g_capacity) != 0) {
		fprintf(stderr, "  [ERR] readback verification failed\n");
		goto out;
	}

	printf("  Capacity	   : %zu bytes\n", g_capacity);
	printf("  Prefill		: %zu bytes; free space=%zu bytes\n", prefill, remain);
	printf("  Requested	  : %zu bytes; write() returned %zd bytes\n",
		   remain + 512, n);
	printf("  Readback	   : %zu bytes; contents matched\n", g_capacity);
	rc = 0;
out:
	free(wbuf);
	free(rbuf);
	if (fd >= 0) close(fd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-07: Blocking write() when buffer full sleeps until reader frees space
 * -------------------------------------------------------------------------- */
struct tc07_ctx {
	int wfd;
	const uint8_t *data;
	size_t len;
	atomic_int done;
	ssize_t n;
	int err;
};

static void *tc07_writer_fn(void *arg)
{
	struct tc07_ctx *c = (struct tc07_ctx *)arg;

	c->n = write(c->wfd, c->data, c->len);
	c->err = (c->n < 0) ? errno : 0;
	atomic_store(&c->done, 1);
	return NULL;
}

static int tc07_blocking_write_wakeup(void)
{
	int wfd = open(DEV0, O_WRONLY);
	int rfd = open(DEV0, O_RDONLY);
	size_t extra = (g_capacity >= 128) ? 128 : g_capacity;
	uint8_t *fill = malloc(g_capacity);
	uint8_t *extra_buf = malloc(extra);
	uint8_t *rbuf = malloc(g_capacity + extra);
	struct tc07_ctx ctx;
	pthread_t tid;
	long long t0, elapsed;
	int rc = -1;

	if (wfd < 0 || rfd < 0 || !fill || !extra_buf || !rbuf) {
		perror("  [ERR] setup");
		goto out;
	}

	for (size_t i = 0; i < g_capacity; i++)
		fill[i] = (uint8_t)(i & 0xFF);
	for (size_t i = 0; i < extra; i++)
		extra_buf[i] = (uint8_t)(0xA0 ^ (i & 0x3F));

	if (write_all(wfd, fill, g_capacity) != 0) {
		perror("  [ERR] initial fill");
		goto out;
	}

	ctx.wfd = wfd;
	ctx.data = extra_buf;
	ctx.len = extra;
	atomic_init(&ctx.done, 0);
	ctx.n = 0;
	ctx.err = 0;

	t0 = now_ms();
	if (pthread_create(&tid, NULL, tc07_writer_fn, &ctx) != 0) {
		perror("  [ERR] pthread_create");
		goto out;
	}

	sleep_ms(220);
	if (atomic_load(&ctx.done) != 0) {
		fprintf(stderr, "  [ERR] writer returned prematurely on full buffer\n");
		pthread_join(tid, NULL);
		goto out;
	}

	/* Free extra*2 (or full capacity) bytes so blocked writer can complete */
	if (read_exact(rfd, rbuf, g_capacity) != 0 || memcmp(rbuf, fill, g_capacity) != 0) {
		fprintf(stderr, "  [ERR] initial drain mismatch\n");
		pthread_join(tid, NULL);
		goto out;
	}

	pthread_join(tid, NULL);
	elapsed = now_ms() - t0;

	if (ctx.n != (ssize_t)extra) {
		fprintf(stderr, "  [ERR] blocked writer returned %zd (err=%d, exp=%zu)\n",
			ctx.n, ctx.err, extra);
		goto out;
	}
	if (elapsed < 180) {
		fprintf(stderr, "  [ERR] writer did not block (%lld ms)\n", elapsed);
		goto out;
	}

	if (read_exact(rfd, rbuf, extra) != 0 || memcmp(rbuf, extra_buf, extra) != 0) {
		fprintf(stderr, "  [ERR] post-wakeup data mismatch\n");
		goto out;
	}

	printf("  Initial buffer : FULL (%zu bytes)\n", g_capacity);
	printf("  Writer blocked : YES\n");
	printf("  Wait time      : %lld ms\n", elapsed);
	printf("  Reader drained : %zu bytes\n", g_capacity);
	printf("  Writer resumed : %s\n", ctx.n == (ssize_t)extra ? "YES" : "NO");
	printf("  Write result   : %zd bytes - MATCH\n", ctx.n);
	rc = 0;
out:
	free(fill);
	free(extra_buf);
	free(rbuf);
	if (wfd >= 0) close(wfd);
	if (rfd >= 0) close(rfd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-08: write() <= 64 bytes is atomic (all-at-once, never interleaved)
 * -------------------------------------------------------------------------- */
struct atomic_pkt {
	uint32_t magic;
	uint32_t writer_id;
	uint32_t seq;
	uint32_t csum;
	uint8_t fill[48];
};

struct tc08_wargs {
	uint32_t id;
	int count;
	int fail;
};

static atomic_int g_tc08_done = 0;

static uint32_t atomic_pkt_csum(const struct atomic_pkt *p)
{
	uint32_t c = p->magic ^ p->writer_id ^ p->seq;
	for (size_t i = 0; i < sizeof(p->fill); i++)
		c = (c * 131U) + p->fill[i];
	return c;
}

static void *tc08_writer_fn(void *arg)
{
	struct tc08_wargs *a = (struct tc08_wargs *)arg;
	int fd = open(DEV0, O_WRONLY);
	struct atomic_pkt pkt;

	if (fd < 0) {
		a->fail = 1;
		atomic_fetch_add(&g_tc08_done, 1);
		return NULL;
	}

	for (int s = 0; s < a->count; s++) {
		pkt.magic = PKT_MAGIC;
		pkt.writer_id = a->id;
		pkt.seq = (uint32_t)s;
		memset(pkt.fill, (int)('A' + a->id), sizeof(pkt.fill));
		pkt.csum = atomic_pkt_csum(&pkt);

		ssize_t n = write(fd, &pkt, sizeof(pkt));
		if (n != (ssize_t)sizeof(pkt)) {
			fprintf(stderr, "  [ERR] TC-08 writer %u partial/err write %zd\n",
				a->id, n);
			a->fail = 1;
			break;
		}
	}

	close(fd);
	atomic_fetch_add(&g_tc08_done, 1);
	return NULL;
}

static int tc08_atomic_64(void)
{
	int wfd = -1, wfd_nb = -1, rfd = -1, keep_fd = -1;
	int started = 0;
	uint8_t *fill = NULL;
	uint8_t pkt64[ATOMIC_MAX];
	uint8_t rbuf[128];
	struct tc07_ctx ctx;
	pthread_t wthreads[4];
	struct tc08_wargs wargs[4];
	int last_seq[4];
	int seen_cnt[4];
	int total_expected;
	int rc = -1;

	if (g_capacity < ATOMIC_MAX) {
		fprintf(stderr, "  [ERR] capacity %zu < 64 for TC-08\n", g_capacity);
		return -1;
	}

	wfd = open(DEV0, O_WRONLY);
	wfd_nb = open(DEV0, O_WRONLY | O_NONBLOCK);
	rfd = open(DEV0, O_RDONLY);
	fill = malloc(g_capacity);
	if (wfd < 0 || wfd_nb < 0 || rfd < 0 || !fill)
		goto out;

	memset(fill, 0x33, g_capacity);
	memset(pkt64, 0x77, sizeof(pkt64));

	/* Part A: Leave 30 bytes free; non-blocking 64B write must return EAGAIN */
	if (write_all(wfd, fill, g_capacity - 30) != 0)
		goto out;
	if (write(wfd_nb, pkt64, 64) != -1 || errno != EAGAIN) {
		fprintf(stderr, "  [ERR] nonblock 64B write with 30B free did not return EAGAIN\n");
		goto out;
	}

	/* Part B: Blocking 64B write with 30B free must sleep until >= 64B free */
	ctx.wfd = wfd;
	ctx.data = pkt64;
	ctx.len = 64;
	atomic_init(&ctx.done, 0);
	ctx.n = 0;
	ctx.err = 0;

	if (pthread_create(&wthreads[0], NULL, tc07_writer_fn, &ctx) != 0)
		goto out;
	sleep_ms(180);
	if (atomic_load(&ctx.done) != 0) {
		fprintf(stderr, "  [ERR] blocking 64B write returned prematurely with 30B free\n");
		pthread_join(wthreads[0], NULL);
		goto out;
	}

	/* Read 34 bytes -> frees 64 bytes total -> writer must complete all 64B */
	if (read_exact(rfd, rbuf, 34) != 0)
		goto out;
	pthread_join(wthreads[0], NULL);
	if (ctx.n != 64) {
		fprintf(stderr, "  [ERR] atomic 64B writer returned %zd\n", ctx.n);
		goto out;
	}
	drain_device(DEV0);
	close(wfd);
	close(wfd_nb);
	close(rfd);
	wfd = wfd_nb = rfd = -1;

	/* Part C: 4 concurrent writers writing 64B records, 1 reader checking integrity */
	rfd = open(DEV0, O_RDONLY);
	/*
	 * Keep one writer fd open in the main thread: otherwise read() returns
	 * 0 (EOF) when it runs before any writer thread has called open().
	 */
	keep_fd = open(DEV0, O_WRONLY);
	if (rfd < 0 || keep_fd < 0)
		goto out;

	atomic_store(&g_tc08_done, 0);
	for (int i = 0; i < 4; i++) {
		wargs[i].id = (uint32_t)i;
		wargs[i].count = 500;
		wargs[i].fail = 0;
		last_seq[i] = -1;
		seen_cnt[i] = 0;
		if (pthread_create(&wthreads[i], NULL, tc08_writer_fn, &wargs[i]) != 0)
			goto join_partc;
		started++;
	}

	total_expected = 4 * 500;
	for (int idx = 0; idx < total_expected; idx++) {
		struct atomic_pkt p;
		ssize_t n = read(rfd, &p, sizeof(p));

		if (n != (ssize_t)sizeof(p)) {
			fprintf(stderr, "  [ERR] TC-08 read %zd bytes (expected 64)\n", n);
			goto join_partc;
		}
		if (p.magic != PKT_MAGIC || p.writer_id >= 4 || p.csum != atomic_pkt_csum(&p)) {
			fprintf(stderr, "  [ERR] TC-08 interleaved/corrupted 64B record at #%d\n", idx);
			goto join_partc;
		}
		for (size_t k = 0; k < sizeof(p.fill); k++) {
			if (p.fill[k] != (uint8_t)('A' + p.writer_id)) {
				fprintf(stderr, "  [ERR] TC-08 byte mixing in record #%d\n", idx);
				goto join_partc;
			}
		}
		if ((int)p.seq != last_seq[p.writer_id] + 1) {
			fprintf(stderr, "  [ERR] TC-08 out-of-order/dup seq for W%u: got %u exp %d\n",
				p.writer_id, p.seq, last_seq[p.writer_id] + 1);
			goto join_partc;
		}
		last_seq[p.writer_id] = (int)p.seq;
		seen_cnt[p.writer_id]++;
	}

	rc = 0;
join_partc:
	/* On failure the reader stops; drain so blocked writers can finish. */
	while (rc != 0 && atomic_load(&g_tc08_done) < started) {
		drain_device(DEV0);
		sleep_ms(2);
	}
	for (int i = 0; i < started; i++) {
		pthread_join(wthreads[i], NULL);
		if (wargs[i].fail)
			rc = -1;
	}
	if (rc == 0) {
		for (int i = 0; i < 4; i++) {
			if (seen_cnt[i] != 500) {
				fprintf(stderr, "  [ERR] TC-08 W%d count %d != 500\n", i, seen_cnt[i]);
				rc = -1;
			}
		}
	}
	if (rc == 0) {
		printf("  O_NONBLOCK    : 64-byte request with 30 bytes free -> ret=-1, errno=EAGAIN (%d)\n", EAGAIN);
		printf("  Blocking write: 64-byte request resumed after 34 bytes were read; ret=%zd\n", ctx.n);
		printf("  Concurrency   : 4 writers x 500 packets = 2000 packets; each packet 64 bytes\n");
		printf("  Integrity     : magic, checksum, payload and per-writer sequence matched\n");
	}

out:
	free(fill);
	if (wfd >= 0) close(wfd);
	if (wfd_nb >= 0) close(wfd_nb);
	if (rfd >= 0) close(rfd);
	if (keep_fd >= 0) close(keep_fd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-09: O_NONBLOCK read() & write() return -EAGAIN when would block
 * -------------------------------------------------------------------------- */
static int tc09_nonblock_eagain(void)
{
	int wfd = open(DEV0, O_WRONLY);
	int rfd_nb = open(DEV0, O_RDONLY | O_NONBLOCK);
	int wfd_nb = open(DEV0, O_WRONLY | O_NONBLOCK);
	uint8_t *fill = malloc(g_capacity);
	char buf[16] = {0};
	int rc = -1;

	if (wfd < 0 || rfd_nb < 0 || wfd_nb < 0 || !fill)
		goto out;

	/* Empty buffer + writer open -> nonblock read must return EAGAIN */
	if (read(rfd_nb, buf, sizeof(buf)) != -1 || errno != EAGAIN) {
		fprintf(stderr, "  [ERR] nonblock read on empty buffer did not return EAGAIN\n");
		goto out;
	}

	/* Fill buffer -> nonblock write must return EAGAIN */
	memset(fill, 0x42, g_capacity);
	if (write_all(wfd, fill, g_capacity) != 0)
		goto out;

	if (write(wfd_nb, buf, 1) != -1 || errno != EAGAIN) {
		fprintf(stderr, "  [ERR] nonblock 1B write on full buffer did not return EAGAIN\n");
		goto out;
	}
	if (write(wfd_nb, buf, 16) != -1 || errno != EAGAIN) {
		fprintf(stderr, "  [ERR] nonblock 16B write on full buffer did not return EAGAIN\n");
		goto out;
	}

	printf("  Empty read	: ret=-1, errno=EAGAIN (%d)\n", EAGAIN);
	printf("  Full write 1B : ret=-1, errno=EAGAIN (%d)\n", EAGAIN);
	printf("  Full write 16B: ret=-1, errno=EAGAIN (%d)\n", EAGAIN);
	rc = 0;
out:
	free(fill);
	if (wfd >= 0) close(wfd);
	if (rfd_nb >= 0) close(rfd_nb);
	if (wfd_nb >= 0) close(wfd_nb);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-10: Signal interrupts sleeping read()/write() (-ERESTARTSYS -> EINTR)
 * -------------------------------------------------------------------------- */
static volatile sig_atomic_t g_sigusr1_hits = 0;

static void sigusr1_handler(int sig)
{
	(void)sig;
	g_sigusr1_hits++;
}

static int tc10_signal_interrupt(void)
{
	struct sigaction sa, old_sa;
	int wfd = -1, rfd = -1;
	uint8_t *fill = NULL;
	struct tc04_ctx rctx;
	struct tc07_ctx wctx;
	uint8_t dummy[64] = {0};
	pthread_t tid;
	int rc = -1;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = sigusr1_handler;
	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* No SA_RESTART so -ERESTARTSYS translates to EINTR */
	if (sigaction(SIGUSR1, &sa, &old_sa) != 0) {
		perror("  [ERR] sigaction");
		return -1;
	}

	wfd = open(DEV0, O_WRONLY);
	rfd = open(DEV0, O_RDONLY);
	fill = malloc(g_capacity);
	if (wfd < 0 || rfd < 0 || !fill)
		goto out;

	/* Case A: Signal sleeping reader */
	g_sigusr1_hits = 0;
	memset(&rctx, 0, sizeof(rctx));
	rctx.rfd = rfd;
	atomic_init(&rctx.done, 0);

	if (pthread_create(&tid, NULL, tc04_reader_fn, &rctx) != 0)
		goto out;
	sleep_ms(160);
	pthread_kill(tid, SIGUSR1);
	pthread_join(tid, NULL);

	if (rctx.n != -1 || rctx.err != EINTR || g_sigusr1_hits == 0) {
		fprintf(stderr, "  [ERR] sleeping read not interrupted cleanly (n=%zd, err=%d, hits=%d)\n",
			rctx.n, rctx.err, (int)g_sigusr1_hits);
		goto out;
	}

	/* Case B: Signal sleeping writer on full buffer */
	memset(fill, 0x55, g_capacity);
	if (write_all(wfd, fill, g_capacity) != 0)
		goto out;

	g_sigusr1_hits = 0;
	wctx.wfd = wfd;
	wctx.data = dummy;
	wctx.len = sizeof(dummy);
	atomic_init(&wctx.done, 0);
	wctx.n = 0;
	wctx.err = 0;

	if (pthread_create(&tid, NULL, tc07_writer_fn, &wctx) != 0)
		goto out;
	sleep_ms(160);
	pthread_kill(tid, SIGUSR1);
	pthread_join(tid, NULL);

	if (wctx.n != -1 || wctx.err != EINTR || g_sigusr1_hits == 0) {
		fprintf(stderr, "  [ERR] sleeping write not interrupted cleanly (n=%zd, err=%d, hits=%d)\n",
			wctx.n, wctx.err, (int)g_sigusr1_hits);
		goto out;
	}

	printf("  Blocking read : ret=-1, errno=EINTR (%d); SIGUSR1 handler invoked\n", EINTR);
	printf("  Blocking write: ret=-1, errno=EINTR (%d); SIGUSR1 handler invoked\n", EINTR);
	printf("  Signal handler: invoked for both interrupted operations\n");
	rc = 0;
out:
	sigaction(SIGUSR1, &old_sa, NULL);
	free(fill);
	if (wfd >= 0) close(wfd);
	if (rfd >= 0) close(rfd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-11: Invalid user pointer returns EFAULT and leaves buffer unchanged
 * -------------------------------------------------------------------------- */
static int tc11_efault_buffer_preserved(void)
{
	long page_sz = sysconf(_SC_PAGESIZE);
	uint8_t *mapped = MAP_FAILED;
	uint8_t *bad_page;
	uint8_t *straddle;
	int fd = open(DEV0, O_RDWR | O_NONBLOCK);
	const char *sentinel = "SENTINEL_1234567"; /* 16 bytes */
	uint8_t *tmp = NULL;
	char verify[32];
	ssize_t n;
	int rc = -1;

	if (fd < 0 || page_sz <= 0)
		goto out;

	mapped = mmap(NULL, (size_t)page_sz * 2, PROT_READ | PROT_WRITE,
		      MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (mapped == MAP_FAILED) {
		perror("  [ERR] mmap");
		goto out;
	}
	if (mprotect(mapped + page_sz, (size_t)page_sz, PROT_NONE) != 0) {
		perror("  [ERR] mprotect");
		goto out;
	}
	bad_page = mapped + page_sz;
	straddle = mapped + page_sz - 4;
	memset(straddle, 'X', 4);

	/* Advance head/tail near capacity - 6 so sentinel wraps around end */
	if (g_capacity > 16) {
		size_t adv = g_capacity - 6;
		tmp = malloc(adv);
		if (!tmp)
			goto out;
		memset(tmp, 0x11, adv);
		if (write_all(fd, tmp, adv) != 0 || read_exact(fd, tmp, adv) != 0)
			goto out;
	}

	if (write_all(fd, sentinel, 16) != 0)
		goto out;

	void * volatile null_ptr = NULL;

	/* Invalid read pointers */
	if (read(fd, null_ptr, 8) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] read(NULL) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}
	if (read(fd, bad_page, 8) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] read(PROT_NONE) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}
	if (read(fd, straddle, 16) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] read(straddle) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}

	/* Invalid write pointers */
	if (write(fd, null_ptr, 8) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] write(NULL) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}
	if (write(fd, bad_page, 8) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] write(PROT_NONE) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}
	if (write(fd, straddle, 16) != -1 || errno != EFAULT) {
		fprintf(stderr, "  [ERR] write(straddle) expected EFAULT, got errno=%d\n", errno);
		goto out;
	}

	/* Verify ring buffer content is completely untouched */
	memset(verify, 0, sizeof(verify));
	n = read(fd, verify, sizeof(verify));
	if (n != 16 || memcmp(verify, sentinel, 16) != 0) {
		fprintf(stderr, "  [ERR] sentinel corrupted after EFAULT (n=%zd)\n", n);
		goto out;
	}
	if (read(fd, verify, 8) != -1 || errno != EAGAIN) {
		fprintf(stderr, "  [ERR] unexpected extra bytes after sentinel\n");
		goto out;
	}

	printf("  read(NULL)	  : ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  read(PROT_NONE) : ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  read(straddle)  : ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  write(NULL)	 : ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  write(PROT_NONE): ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  write(straddle) : ret=-1, errno=EFAULT (%d)\n", EFAULT);
	printf("  Buffer state	: 16-byte sentinel preserved; no extra data (EAGAIN=%d)\n", EAGAIN);
	rc = 0;
out:
	free(tmp);
	if (mapped != MAP_FAILED)
		munmap(mapped, (size_t)page_sz * 2);
	if (fd >= 0)
		close(fd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-12: poll() readiness in empty, partial, full, blocking, and EOF states
 * -------------------------------------------------------------------------- */
struct tc12_ctx {
	int fd;
	short events;
	short revents;
	int ret;
};

static void *tc12_poll_fn(void *arg)
{
	struct tc12_ctx *c = (struct tc12_ctx *)arg;
	struct pollfd pfd = { .fd = c->fd, .events = c->events, .revents = 0 };

	c->ret = poll(&pfd, 1, 2000);
	c->revents = pfd.revents;
	return NULL;
}

static int tc12_poll_states(void)
{
	int wfd = open(DEV0, O_WRONLY);
	int rfd = open(DEV0, O_RDONLY);
	struct pollfd pfd;
	uint8_t *fill = malloc(g_capacity);
	struct tc12_ctx pctx;
	pthread_t tid;
	char buf[16];
	int ret;
	int rc = -1;

	if (wfd < 0 || rfd < 0 || !fill)
		goto out;
	memset(fill, 0x2A, g_capacity);

	/* 1) Empty with writer open: writable only */
	pfd.fd = rfd;
	pfd.events = POLLIN | POLLOUT;
	ret = poll(&pfd, 1, 0);
	if (ret != 1 || (pfd.revents & POLLIN) || !(pfd.revents & POLLOUT) || (pfd.revents & POLLHUP)) {
		fprintf(stderr, "  [ERR] empty poll revents=0x%x (ret=%d)\n", pfd.revents, ret);
		goto out;
	}

	/* 2) Partial data: both readable and writable */
	if (write_all(wfd, "POLLTEST", 8) != 0)
		goto out;
	ret = poll(&pfd, 1, 0);
	if (ret != 1 || !(pfd.revents & POLLIN) || !(pfd.revents & POLLOUT)) {
		fprintf(stderr, "  [ERR] partial poll revents=0x%x\n", pfd.revents);
		goto out;
	}

	/* 3) Full buffer: readable only, NOT writable */
	if (write_all(wfd, fill, g_capacity - 8) != 0)
		goto out;
	ret = poll(&pfd, 1, 0);
	if (ret != 1 || !(pfd.revents & POLLIN) || (pfd.revents & POLLOUT)) {
		fprintf(stderr, "  [ERR] full poll revents=0x%x\n", pfd.revents);
		goto out;
	}

	/* 4) Drain all -> writable again, not readable */
	if (read_exact(rfd, fill, g_capacity) != 0)
		goto out;
	ret = poll(&pfd, 1, 0);
	if (ret != 1 || (pfd.revents & POLLIN) || !(pfd.revents & POLLOUT)) {
		fprintf(stderr, "  [ERR] post-drain poll revents=0x%x\n", pfd.revents);
		goto out;
	}

	/* 5) Blocking poll(POLLIN) wakes on write */
	pctx.fd = rfd;
	pctx.events = POLLIN;
	pctx.revents = 0;
	pctx.ret = 0;
	if (pthread_create(&tid, NULL, tc12_poll_fn, &pctx) != 0)
		goto out;
	sleep_ms(150);
	if (write_all(wfd, "PING", 4) != 0) {
		pthread_join(tid, NULL);
		goto out;
	}
	pthread_join(tid, NULL);
	if (pctx.ret != 1 || !(pctx.revents & POLLIN)) {
		fprintf(stderr, "  [ERR] poll wakeup on write failed (ret=%d, revents=0x%x)\n",
			pctx.ret, pctx.revents);
		goto out;
	}
	if (read_exact(rfd, buf, 4) != 0)
		goto out;

	/* 6) Blocking poll(POLLIN) wakes with POLLHUP when writer closes */
	pctx.fd = rfd;
	pctx.events = POLLIN;
	pctx.revents = 0;
	pctx.ret = 0;
	if (pthread_create(&tid, NULL, tc12_poll_fn, &pctx) != 0)
		goto out;
	sleep_ms(150);
	close(wfd);
	wfd = -1;
	pthread_join(tid, NULL);
	if (pctx.ret != 1 || !(pctx.revents & POLLHUP)) {
		fprintf(stderr, "  [ERR] poll wakeup on EOF failed (ret=%d, revents=0x%x)\n",
			pctx.ret, pctx.revents);
		goto out;
	}

	printf("  Empty buffer	: POLLIN=0, POLLOUT=1\n");
	printf("  Partial buffer  : POLLIN=1, POLLOUT=1\n");
	printf("  Full buffer	 : POLLIN=1, POLLOUT=0\n");
	printf("  After drain	 : POLLIN=0, POLLOUT=1\n");
	printf("  Write wakeup	: poll returned 1 with POLLIN\n");
	printf("  Writer closed   : poll returned 1 with POLLHUP\n");
	rc = 0;
out:
	free(fill);
	if (wfd >= 0) close(wfd);
	if (rfd >= 0) close(rfd);
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-14: 4-writer + 4-reader multi-thread stress test (>= 60s default 65s)
 * -------------------------------------------------------------------------- */
#define STRESS_WRITERS 4
#define STRESS_READERS 4

struct stress_pkt {
	uint32_t magic;
	uint32_t writer_id;
	uint64_t seq;
	uint64_t payload;
	uint32_t csum;
	uint32_t pad;
}; /* 32 bytes (<= 64B atomic) */

struct stress_stats {
	uint64_t count[STRESS_WRITERS];
	uint64_t xor_h[STRESS_WRITERS];
	uint64_t sum_h[STRESS_WRITERS];
	int fail;
};

static atomic_int g_stress_stop = 0;
static atomic_int g_stress_wdone = 0;
static atomic_int g_stress_rdone = 0;

static uint32_t stress_pkt_csum(const struct stress_pkt *p)
{
	uint64_t x = ((uint64_t)p->magic << 32) | p->writer_id;
	x ^= splitmix64(p->seq);
	x ^= p->payload;
	return (uint32_t)(x ^ (x >> 32));
}

static uint64_t pkt_identity_hash(uint32_t wid, uint64_t seq)
{
	return splitmix64((((uint64_t)wid + 1ULL) << 48) ^ seq);
}

static void *stress_writer_fn(void *arg)
{
	uint32_t wid = (uint32_t)(uintptr_t)arg & 0xFFFFFFFFU;
	int fd = open(DEV0, O_WRONLY);
	struct stress_pkt pkt;
	uint64_t seq = 0;
	struct stress_stats *st = calloc(1, sizeof(*st));

	if (!st || fd < 0) {
		if (fd >= 0) close(fd);
		if (st) st->fail = 1;
		atomic_fetch_add(&g_stress_wdone, 1);
		return st;
	}

	while (!atomic_load_explicit(&g_stress_stop, memory_order_relaxed)) {
		pkt.magic = PKT_MAGIC;
		pkt.writer_id = wid;
		pkt.seq = seq;
		pkt.payload = pkt_identity_hash(wid, seq);
		pkt.pad = 0xCAFEBABEU;
		pkt.csum = stress_pkt_csum(&pkt);

		ssize_t n = write(fd, &pkt, sizeof(pkt));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			perror("  [ERR] stress write");
			st->fail = 1;
			break;
		}
		if (n != (ssize_t)sizeof(pkt)) {
			fprintf(stderr, "  [ERR] stress W%u partial atomic write %zd\n", wid, n);
			st->fail = 1;
			break;
		}

		uint64_t h = pkt_identity_hash(wid, seq);
		st->count[wid]++;
		st->xor_h[wid] ^= h;
		st->sum_h[wid] += h;
		seq++;
	}

	close(fd);
	atomic_fetch_add(&g_stress_wdone, 1);
	return st;
}

static void *stress_reader_fn(void *arg)
{
	uint32_t rid = (uint32_t)(uintptr_t)arg & 0xFFFFFFFFU;
	int fd = open(DEV0, O_RDONLY);
	struct stress_pkt pkt;
	int64_t last_seq[STRESS_WRITERS];
	struct stress_stats *st = calloc(1, sizeof(*st));

	if (!st || fd < 0) {
		if (fd >= 0) close(fd);
		if (st) st->fail = 1;
		atomic_fetch_add(&g_stress_rdone, 1);
		return st;
	}

	for (int i = 0; i < STRESS_WRITERS; i++)
		last_seq[i] = -1;

	for (;;) {
		ssize_t n = read(fd, &pkt, sizeof(pkt));
		if (n == 0)
			break; /* EOF when all 4 writers close */
		if (n < 0) {
			if (errno == EINTR)
				continue;
			perror("  [ERR] stress read");
			st->fail = 1;
			break;
		}
		if (n != (ssize_t)sizeof(pkt)) {
			fprintf(stderr, "  [ERR] stress R%u short read %zd (expected %zu)\n",
				rid, n, sizeof(pkt));
			st->fail = 1;
			break;
		}
		if (pkt.magic != PKT_MAGIC || pkt.writer_id >= STRESS_WRITERS ||
		    pkt.pad != 0xCAFEBABEU || pkt.csum != stress_pkt_csum(&pkt)) {
			fprintf(stderr, "  [ERR] stress R%u corrupted/mixed packet (magic=0x%x wid=%u)\n",
				rid, pkt.magic, pkt.writer_id);
			st->fail = 1;
			break;
		}

		uint32_t w = pkt.writer_id;
		if ((int64_t)pkt.seq <= last_seq[w]) {
			fprintf(stderr, "  [ERR] stress R%u dup/out-of-order W%u seq=%llu <= %lld\n",
				rid, w, (unsigned long long)pkt.seq, (long long)last_seq[w]);
			st->fail = 1;
			break;
		}
		last_seq[w] = (int64_t)pkt.seq;

		uint64_t h = pkt_identity_hash(w, pkt.seq);
		if (pkt.payload != h) {
			fprintf(stderr, "  [ERR] stress R%u payload mismatch W%u seq=%llu\n",
				rid, w, (unsigned long long)pkt.seq);
			st->fail = 1;
			break;
		}
		st->count[w]++;
		st->xor_h[w] ^= h;
		st->sum_h[w] += h;
	}

	close(fd);
	atomic_fetch_add(&g_stress_rdone, 1);
	return st;
}

static int tc14_stress_4w4r(void)
{
	pthread_t wtids[STRESS_WRITERS], rtids[STRESS_READERS];
	struct stress_stats *wstats[STRESS_WRITERS] = {0};
	struct stress_stats *rstats[STRESS_READERS] = {0};
	struct stress_stats total_w = {0}, total_r = {0};
	uint64_t grand_w = 0, grand_r = 0;
	int r_started = 0, w_started = 0;
	int keep_fd;
	int rc = 0;

	if (sizeof(struct stress_pkt) != 32) {
		fprintf(stderr, "  [ERR] unexpected stress_pkt size %zu\n", sizeof(struct stress_pkt));
		return -1;
	}

	atomic_store(&g_stress_stop, 0);
	atomic_store(&g_stress_wdone, 0);
	atomic_store(&g_stress_rdone, 0);
	/*
	 * Hold one writer fd in the main thread for the whole run. Without it a
	 * reader that starts before any writer calls open() sees "no writers"
	 * and read() returns 0 (EOF), so the reader exits and the writers later
	 * block forever on a full buffer.
	 */
	keep_fd = open(DEV0, O_WRONLY);
	if (keep_fd < 0) {
		perror("  [ERR] open keeper writer");
		return -1;
	}
	printf("  [INFO] Running 4-writer + 4-reader stress test on %s for %d seconds...\n",
	       DEV0, g_stress_secs);
	fflush(stdout);

	for (int i = 0; i < STRESS_READERS; i++) {
		if (pthread_create(&rtids[i], NULL, stress_reader_fn, (void *)(uintptr_t)i) != 0) {
			rc = -1;
			goto stop_threads;
		}
		r_started++;
	}
	for (int i = 0; i < STRESS_WRITERS; i++) {
		if (pthread_create(&wtids[i], NULL, stress_writer_fn, (void *)(uintptr_t)i) != 0) {
			rc = -1;
			goto stop_threads;
		}
		w_started++;
	}

	for (int s = 0; s < g_stress_secs; s++) {
		sleep_ms(1000);
		if (atomic_load(&g_stress_rdone) > 0)
			break;
		if ((s + 1) % 15 == 0 || s + 1 == g_stress_secs) {
			printf("  [INFO] ... elapsed %d/%d s\n", s + 1, g_stress_secs);
			fflush(stdout);
		}
	}

stop_threads:
	atomic_store(&g_stress_stop, 1);

	/* A reader exiting before EOF means it failed: drain so writers can exit. */
	while (atomic_load(&g_stress_wdone) < w_started) {
		if (atomic_load(&g_stress_rdone) > 0 || r_started < STRESS_READERS)
			drain_device(DEV0);
		sleep_ms(5);
	}

	for (int i = 0; i < w_started; i++) {
		pthread_join(wtids[i], (void **)&wstats[i]);
		if (!wstats[i] || wstats[i]->fail)
			rc = -1;
		if (wstats[i]) {
			total_w.count[i] += wstats[i]->count[i];
			total_w.xor_h[i] ^= wstats[i]->xor_h[i];
			total_w.sum_h[i] += wstats[i]->sum_h[i];
			grand_w += wstats[i]->count[i];
			free(wstats[i]);
		}
	}

	/* All writers done: release the keeper so readers drain and see EOF. */
	close(keep_fd);

	for (int i = 0; i < r_started; i++) {
		pthread_join(rtids[i], (void **)&rstats[i]);
		if (!rstats[i] || rstats[i]->fail)
			rc = -1;
		if (rstats[i]) {
			for (int w = 0; w < STRESS_WRITERS; w++) {
				total_r.count[w] += rstats[i]->count[w];
				total_r.xor_h[w] ^= rstats[i]->xor_h[w];
				total_r.sum_h[w] += rstats[i]->sum_h[w];
				grand_r += rstats[i]->count[w];
			}
			free(rstats[i]);
		}
	}

	for (int w = 0; w < STRESS_WRITERS; w++) {
		if (total_w.count[w] == 0) {
			fprintf(stderr, "  [ERR] W%d wrote 0 packets\n", w);
			rc = -1;
		}
		if (total_w.count[w] != total_r.count[w] ||
		    total_w.xor_h[w] != total_r.xor_h[w] ||
		    total_w.sum_h[w] != total_r.sum_h[w]) {
			fprintf(stderr,
				"  [ERR] W%d mismatch: wrote=%llu read=%llu xor(w=0x%llx,r=0x%llx) sum(w=0x%llx,r=0x%llx)\n",
				w,
				(unsigned long long)total_w.count[w],
				(unsigned long long)total_r.count[w],
				(unsigned long long)total_w.xor_h[w],
				(unsigned long long)total_r.xor_h[w],
				(unsigned long long)total_w.sum_h[w],
				(unsigned long long)total_r.sum_h[w]);
			rc = -1;
		}
	}

	printf("  Duration       : %d seconds\n", g_stress_secs);
	printf("  Writers/Readers: %d/%d\n", STRESS_WRITERS, STRESS_READERS);
	printf("  Packet size    : %zu bytes\n", sizeof(struct stress_pkt));
	printf("  Packets written: %llu\n", (unsigned long long)grand_w);
	printf("  Packets read   : %llu\n", (unsigned long long)grand_r);
	printf("  Bytes written  : %llu\n", (unsigned long long)(grand_w * sizeof(struct stress_pkt)));
	printf("  Bytes read     : %llu\n", (unsigned long long)(grand_r * sizeof(struct stress_pkt)));
	printf("  Integrity      : %s\n", rc == 0 ? "MATCH" : "FAILED");
	drain_device(DEV0);
	return rc;
}

/* --------------------------------------------------------------------------
 * TC-15: Concurrent mixed-size (> 64B) byte accounting on /dev/sbpipe1
 * -------------------------------------------------------------------------- */
struct hist_stats {
	uint64_t hist[256];
	uint64_t total_bytes;
	int fail;
};

static atomic_int g_tc15_stop = 0;
static atomic_int g_tc15_wdone = 0;
static atomic_int g_tc15_rdone = 0;

static void *tc15_writer_fn(void *arg)
{
	int id = (int)(uintptr_t)arg;
	int fd = open(DEV1, O_WRONLY);
	const size_t sizes[4] = { 17, 199, 513, 1500 };
	uint8_t buf[1500];
	struct hist_stats *hs = calloc(1, sizeof(*hs));
	uint64_t iter = 0;

	if (!hs || fd < 0) {
		if (fd >= 0) close(fd);
		if (hs) hs->fail = 1;
		atomic_fetch_add(&g_tc15_wdone, 1);
		return hs;
	}

	while (!atomic_load_explicit(&g_tc15_stop, memory_order_relaxed)) {
		size_t sz = sizes[iter % 4];
		for (size_t i = 0; i < sz; i++)
			buf[i] = (uint8_t)((id * 128) + ((iter + i) & 0x7F));

		size_t off = 0;
		while (off < sz) {
			ssize_t n = write(fd, buf + off, sz - off);
			if (n < 0) {
				if (errno == EINTR)
					continue;
				hs->fail = 1;
				break;
			}
			for (ssize_t k = 0; k < n; k++)
				hs->hist[buf[off + (size_t)k]]++;
			hs->total_bytes += (uint64_t)n;
			off += (size_t)n;
		}
		if (hs->fail)
			break;
		iter++;
	}

	close(fd);
	atomic_fetch_add(&g_tc15_wdone, 1);
	return hs;
}

static void *tc15_reader_fn(void *arg)
{
	int id = (int)(uintptr_t)arg;
	int fd = open(DEV1, O_RDONLY);
	uint8_t buf[700];
	struct hist_stats *hs = calloc(1, sizeof(*hs));

	(void)id;
	if (!hs || fd < 0) {
		if (fd >= 0) close(fd);
		if (hs) hs->fail = 1;
		atomic_fetch_add(&g_tc15_rdone, 1);
		return hs;
	}

	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n == 0)
			break;
		if (n < 0) {
			if (errno == EINTR)
				continue;
			hs->fail = 1;
			break;
		}
		for (ssize_t k = 0; k < n; k++)
			hs->hist[buf[k]]++;
		hs->total_bytes += (uint64_t)n;
	}

	close(fd);
	atomic_fetch_add(&g_tc15_rdone, 1);
	return hs;
}

static int tc15_sbpipe1_mixed_sizes(void)
{
	pthread_t wt[2], rt[2];
	struct hist_stats *ws[2] = {0}, *rs[2] = {0};
	uint64_t w_hist[256] = {0}, r_hist[256] = {0};
	uint64_t w_tot = 0, r_tot = 0;
	int r_started = 0, w_started = 0;
	int rc = 0;
	int keep_fd = open(DEV1, O_WRONLY); /* avoid reader-before-writer EOF race */

	if (keep_fd < 0) {
		perror("  [ERR] open keeper writer");
		return -1;
	}

	atomic_store(&g_tc15_stop, 0);
	atomic_store(&g_tc15_wdone, 0);
	atomic_store(&g_tc15_rdone, 0);
	for (int i = 0; i < 2; i++) {
		if (pthread_create(&rt[i], NULL, tc15_reader_fn, (void *)(uintptr_t)i) != 0) {
			rc = -1;
			goto stop_tc15;
		}
		r_started++;
	}
	for (int i = 0; i < 2; i++) {
		if (pthread_create(&wt[i], NULL, tc15_writer_fn, (void *)(uintptr_t)i) != 0) {
			rc = -1;
			goto stop_tc15;
		}
		w_started++;
	}

	sleep_ms(3000);

stop_tc15:
	atomic_store(&g_tc15_stop, 1);

	while (atomic_load(&g_tc15_wdone) < w_started) {
		if (atomic_load(&g_tc15_rdone) > 0 || r_started < 2)
			drain_device(DEV1);
		sleep_ms(5);
	}

	for (int i = 0; i < w_started; i++) {
		pthread_join(wt[i], (void **)&ws[i]);
		if (!ws[i] || ws[i]->fail)
			rc = -1;
		if (ws[i]) {
			for (int b = 0; b < 256; b++)
				w_hist[b] += ws[i]->hist[b];
			w_tot += ws[i]->total_bytes;
			free(ws[i]);
		}
	}
	close(keep_fd); /* readers drain remaining data, then see EOF */
	for (int i = 0; i < r_started; i++) {
		pthread_join(rt[i], (void **)&rs[i]);
		if (!rs[i] || rs[i]->fail)
			rc = -1;
		if (rs[i]) {
			for (int b = 0; b < 256; b++)
				r_hist[b] += rs[i]->hist[b];
			r_tot += rs[i]->total_bytes;
			free(rs[i]);
		}
	}

	if (w_tot == 0 || w_tot != r_tot) {
		fprintf(stderr, "  [ERR] sbpipe1 total mismatch: written=%llu read=%llu\n",
			(unsigned long long)w_tot, (unsigned long long)r_tot);
		rc = -1;
	}
	for (int b = 0; b < 256; b++) {
		if (w_hist[b] != r_hist[b]) {
			fprintf(stderr, "  [ERR] sbpipe1 byte 0x%02x count mismatch: w=%llu r=%llu\n",
				b, (unsigned long long)w_hist[b], (unsigned long long)r_hist[b]);
			rc = -1;
			break;
		}
	}

	printf("  Duration       : 3 seconds\n");
	printf("  Writers/Readers: %d/%d\n", 2, 2);
	printf("  Packet sizes   : 17, 199, 513, 1500 bytes\n");
	printf("  Bytes written  : %llu\n", (unsigned long long)w_tot);
	printf("  Bytes read     : %llu\n", (unsigned long long)r_tot);
	printf("  Data integrity : %s\n", rc == 0 ? "MATCH" : "FAILED");
	drain_device(DEV1);
	return rc;
}

/* --------------------------------------------------------------------------
 * Test runne
 * -------------------------------------------------------------------------- */
struct test_entry {
	const char *id;
	const char *name;
	int (*fn)(void);
};

static const struct test_entry TESTS[] = {
	{ "TC-01", "Device nodes /dev/sbpipe0 & /dev/sbpipe1 isolation and capacity", tc01_devices_and_isolation },
	{ "TC-02", "stream_open() -> lseek()/pread()/pwrite() return ESPIPE", tc02_stream_espipe },
	{ "TC-03", "read() FIFO ordering, partial drain, and ring-buffer wrap-around", tc03_fifo_and_wraparound },
	{ "TC-04", "Blocking read() on empty buffer sleeps and wakes on write()", tc04_blocking_read_wakeup },
	{ "TC-05", "read() on empty buffer with no writers open returns 0 (EOF)", tc05_read_eof_no_writers },
	{ "TC-06", "write() with free space stores max possible bytes and returns count", tc06_write_max_possible },
	{ "TC-07", "Blocking write() on full buffer sleeps until reader frees space", tc07_blocking_write_wakeup },
	{ "TC-08", "write() <= 64 bytes is atomic (waits for fit, never interleaves)", tc08_atomic_64 },
	{ "TC-09", "O_NONBLOCK read()/write() return EAGAIN when would block", tc09_nonblock_eagain },
	{ "TC-10", "Signal interrupts sleeping read()/write() (-ERESTARTSYS -> EINTR)", tc10_signal_interrupt },
	{ "TC-11", "Invalid user pointer returns EFAULT and leaves buffer unchanged", tc11_efault_buffer_preserved },
	{ "TC-12", "poll() readiness across empty, partial, full, blocking, and EOF", tc12_poll_states },
	{ "TC-14", "4-writer + 4-reader stress test with self-verifying packets", tc14_stress_4w4r },
	{ "TC-15", "Concurrent mixed-size (> 64B) byte-accounting on /dev/sbpipe1", tc15_sbpipe1_mixed_sizes },
};


int main(int argc, char **argv)
{
    const char *only = NULL;
    int skip_stress = 0;
    int total = 0;
    int passed = 0;
    int failed = 0;

    /* Parse command-line arguments */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--stress-secs") == 0 && i + 1 < argc) {
            g_stress_secs = atoi(argv[++i]);

            if (g_stress_secs <= 0)
                g_stress_secs = 1;

        } else if (strcmp(argv[i], "--quick") == 0) {
            g_stress_secs = 5;

        } else if (strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
            only = argv[++i];

        } else if (strcmp(argv[i], "--skip-stress") == 0) {
            skip_stress = 1;

        } else {
            fprintf(stderr,
                    "Usage: %s [--stress-secs N] [--quick] "
                    "[--only TC-XX] [--skip-stress]\n",
                    argv[0]);
            return 2;
        }
    }

    /* Initialize test environment */
    g_capacity = read_sysfs_capacity();

    drain_device(DEV0);
    drain_device(DEV1);

    setvbuf(stdout, NULL, _IOLBF, 0);
    /* Execute test cases */
    size_t ntests = sizeof(TESTS) / sizeof(TESTS[0]);

    for (size_t i = 0; i < ntests; i++) {

        if (only && strcmp(TESTS[i].id, only) != 0)
            continue;

        if (skip_stress && strcmp(TESTS[i].id, "TC-14") == 0)
            continue;

        total++;

        printf("\n[%s] %s\n",
               TESTS[i].id,
               TESTS[i].name);
        fflush(stdout);

        long long t0 = now_ms();

        int rc = TESTS[i].fn();

        long long dt = now_ms() - t0;

        if (rc == 0) {
            passed++;

            printf("[PASS] %s (%lld ms)\n",
                   TESTS[i].id,
                   dt);
        } else {
            failed++;

            printf("[FAIL] %s (%lld ms)\n",
                   TESTS[i].id,
                   dt);
        }

        fflush(stdout);
    }

    /* Return status to run_tests.sh */
    return (failed == 0 && total > 0) ? 0 : 1;
}

