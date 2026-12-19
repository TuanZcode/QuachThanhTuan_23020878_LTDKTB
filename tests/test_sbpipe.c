
/*
 * test_sbpipe.c
 *
 * Comprehensive test suite for the sbpipe Linux character driver.
 *
 * TC-01: Device existence, capacity and device isolation.
 * TC-02: Stream semantics: lseek, pread, pwrite -> ESPIPE.
 * TC-03: FIFO ordering and partial reads.
 * TC-04: Ring buffer wrap-around.
 * TC-05: Blocking read wakeup.
 * TC-06: EOF when no writers remain.
 * TC-07: Maximum partial write.
 * TC-08: Blocking write wakeup.
 * TC-09: Atomic writes <= 64 bytes.
 * TC-10: Signal interruption of blocking read and write.
 * TC-11: Invalid user pointers and EFAULT.
 * TC-12: poll readiness states.
 * TC-13: dup descriptor lifetime.
 * TC-14: Multi-writer / multi-reader stress.
 * TC-15: Concurrent mixed-size transfers.
 * TC-16: Zero-length read/write.
 * TC-17: Write larger than buffer capacity.
 * TC-18: Atomic write boundaries and EFAULT preservation.
 * TC-19: Multiple blocking readers.
 * TC-20: Concurrent atomic writers.
 * TC-21: Open/close stress.
 * TC-22: fork descriptor lifetime.
 * TC-23: POLLOUT wakeup.
 * TC-24: Repeated ring-buffer wrap-around.
 *
 * Build:
 * gcc -Wall -Wextra -O2 -pthread tests/test_sbpipe.c \
 *     -o tests/test_sbpipe
 *
 * Run:
 * sudo ./tests/test_sbpipe
 *
 * Quick:
 * sudo ./tests/test_sbpipe --quick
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
#include <sys/syscall.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"
#define ATOMIC_MAX 64
#define WRITERS 4
#define READERS 4
#define PKT_MAGIC 0x53425050U

static size_t capacity = 4096;
static int stress_seconds = 65;


static int passed, failed, total;

static uint64_t splitmix64(uint64_t x)
{
    x += 0x9e3779b97f4a7c15ULL;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
    return x ^ (x >> 31);
}


/* Per-test syscall evidence. Counters are atomic because tests use threads. */
struct io_metrics {
    atomic_ullong read_calls;
    atomic_ullong read_requested;
    atomic_ullong read_received;
    atomic_ullong read_errors;
    atomic_ullong read_eagain;
    atomic_ullong read_eintr;
    atomic_ullong read_efault;
    atomic_ullong write_calls;
    atomic_ullong write_requested;
    atomic_ullong write_sent;
    atomic_ullong write_errors;
    atomic_ullong write_eagain;
    atomic_ullong write_eintr;
    atomic_ullong write_efault;
};

static struct io_metrics io_stats;

/* Authoritative byte totals for stress tests with their own accounting. */
static unsigned long long tc14_read_bytes;
static unsigned long long tc14_write_bytes;
static unsigned long long tc15_read_bytes;
static unsigned long long tc15_write_bytes;

static void reset_io_metrics(void)
{
    atomic_store(&io_stats.read_calls, 0);
    atomic_store(&io_stats.read_requested, 0);
    atomic_store(&io_stats.read_received, 0);
    atomic_store(&io_stats.read_errors, 0);
    atomic_store(&io_stats.read_eagain, 0);
    atomic_store(&io_stats.read_eintr, 0);
    atomic_store(&io_stats.read_efault, 0);
    atomic_store(&io_stats.write_calls, 0);
    atomic_store(&io_stats.write_requested, 0);
    atomic_store(&io_stats.write_sent, 0);
    atomic_store(&io_stats.write_errors, 0);
    atomic_store(&io_stats.write_eagain, 0);
    atomic_store(&io_stats.write_eintr, 0);
    atomic_store(&io_stats.write_efault, 0);
}

static ssize_t measured_read(int fd, void *buf, size_t count)
{
    ssize_t n;
    atomic_fetch_add(&io_stats.read_calls, 1);
    atomic_fetch_add(&io_stats.read_requested, count);
    n = syscall(SYS_read, fd, buf, count);
    if (n > 0)
        atomic_fetch_add(&io_stats.read_received, (unsigned long long)n);
    else if (n < 0) {
        atomic_fetch_add(&io_stats.read_errors, 1);
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            atomic_fetch_add(&io_stats.read_eagain, 1);
        else if (errno == EINTR)
            atomic_fetch_add(&io_stats.read_eintr, 1);
        else if (errno == EFAULT)
            atomic_fetch_add(&io_stats.read_efault, 1);
    }
    return n;
}

static ssize_t measured_write(int fd, const void *buf, size_t count)
{
    ssize_t n;
    atomic_fetch_add(&io_stats.write_calls, 1);
    atomic_fetch_add(&io_stats.write_requested, count);
    n = syscall(SYS_write, fd, buf, count);
    if (n > 0)
        atomic_fetch_add(&io_stats.write_sent, (unsigned long long)n);
    else if (n < 0) {
        atomic_fetch_add(&io_stats.write_errors, 1);
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            atomic_fetch_add(&io_stats.write_eagain, 1);
        else if (errno == EINTR)
            atomic_fetch_add(&io_stats.write_eintr, 1);
        else if (errno == EFAULT)
            atomic_fetch_add(&io_stats.write_efault, 1);
    }
    return n;
}

#define read(fd, buf, count) measured_read((fd), (buf), (count))
#define write(fd, buf, count) measured_write((fd), (buf), (count))

static unsigned long long metric(atomic_ullong *v)
{
    return (unsigned long long)atomic_load(v);
}

static int has_detailed_output(const char *id)
{
    static const char *const detailed[] = {
        "TC-03", "TC-04", "TC-05", "TC-06", "TC-07",
        "TC-08", "TC-09", "TC-11", "TC-12", "TC-14",
        "TC-15", "TC-20"
    };
    size_t i;

    for (i = 0; i < sizeof(detailed) / sizeof(detailed[0]); i++) {
        if (strcmp(id, detailed[i]) == 0)
            return 1;
    }
    return 0;
}

static void print_test_metrics(const char *id, int rc)
{
    unsigned long long read_bytes;
    unsigned long long written_bytes;

    if (!has_detailed_output(id))
        return;

    if (strcmp(id, "TC-14") == 0) {
        read_bytes = tc14_read_bytes;
        written_bytes = tc14_write_bytes;
    } else if (strcmp(id, "TC-15") == 0) {
        read_bytes = tc15_read_bytes;
        written_bytes = tc15_write_bytes;
    } else {
        read_bytes = metric(&io_stats.read_received);
        written_bytes = metric(&io_stats.write_sent);
    }

    /* Always show only successfully transferred bytes, never requested bytes. */
    printf(" | READ=%llu B | WRITE=%llu B",
           read_bytes, written_bytes);

    if (strcmp(id, "TC-11") == 0) {
        printf(" | EFAULT(R/W)=%llu/%llu",
               metric(&io_stats.read_efault),
               metric(&io_stats.write_efault));
    } else if (strcmp(id, "TC-20") == 0) {
        printf(" | WRITERS=4 | PACKETS=400 | DATA_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-04") == 0) {
        printf(" | WRAP_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-03") == 0) {
        printf(" | FIFO_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-05") == 0 || strcmp(id, "TC-08") == 0) {
        printf(" | WAKEUP_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-09") == 0) {
        printf(" | ATOMIC_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-12") == 0) {
        printf(" | POLL_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-06") == 0) {
        printf(" | EOF_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-07") == 0) {
        printf(" | PARTIAL_WRITE_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-14") == 0) {
        printf(" | THREADS=4W+4R | DATA_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    } else if (strcmp(id, "TC-15") == 0) {
        printf(" | DATA_CHECK=%s", rc == 0 ? "OK" : "FAIL");
    }
}

static long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms(long ms)
{
    struct timespec t = {
        .tv_sec = ms / 1000,
        .tv_nsec = (ms % 1000) * 1000000L
    };

    while (nanosleep(&t, &t) == -1 && errno == EINTR)
        ;
}

static size_t get_capacity(void)
{
    FILE *f = fopen("/sys/module/sbpipe/parameters/capacity", "r");
    unsigned long n = 4096;

    if (f) {
        if (fscanf(f, "%lu", &n) != 1 || n == 0)
            n = 4096;
        fclose(f);
    }

    return (size_t)n;
}

static int write_all(int fd, const void *buf, size_t len)
{
    const unsigned char *p = buf;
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
    unsigned char *p = buf;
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

static void drain(const char *path)
{
    int fd = open(path, O_RDONLY | O_NONBLOCK);
    unsigned char buf[1024];

    if (fd < 0)
        return;

    for (;;) {
        ssize_t n = read(fd, buf, sizeof(buf));

        if (n > 0)
            continue;

        if (n < 0 && errno == EINTR)
            continue;

        break;
    }

    close(fd);
}

static void clean_devices(void)
{
    drain(DEV0);
    drain(DEV1);
}

/* ================================================================
 * TC-01: Device existence, capacity and isolation
 * ================================================================ */

static int tc01(void)
{
    struct stat a, b;
    int x = open(DEV0, O_RDWR | O_NONBLOCK);
    int y = open(DEV1, O_RDWR | O_NONBLOCK);
    char buf[64] = {0};
    const char *s0 = "DEVICE_ZERO";
    const char *s1 = "DEVICE_ONE";
    int rc = -1;

    if (stat(DEV0, &a) || stat(DEV1, &b))
        goto out;

    if (!S_ISCHR(a.st_mode) || !S_ISCHR(b.st_mode))
        goto out;

    if (x < 0 || y < 0)
        goto out;

    if (write_all(x, s0, strlen(s0)) ||
        write_all(y, s1, strlen(s1)))
        goto out;

    if (read(y, buf, sizeof(buf)) != (ssize_t)strlen(s1))
        goto out;

    if (memcmp(buf, s1, strlen(s1)))
        goto out;

    memset(buf, 0, sizeof(buf));

    if (read(x, buf, sizeof(buf)) != (ssize_t)strlen(s0))
        goto out;

    if (memcmp(buf, s0, strlen(s0)))
        goto out;

    rc = 0;

out:
    if (x >= 0) close(x);
    if (y >= 0) close(y);
    clean_devices();
    return rc;
}

/* ================================================================
 * TC-02: Stream semantics
 * ================================================================ */

static int tc02(void)
{
    int fd = open(DEV0, O_RDWR);
    char b[8] = {0};
    int rc = -1;

    if (fd < 0)
        return -1;

    if (lseek(fd, 0, SEEK_SET) != -1 || errno != ESPIPE)
        goto out;

    if (pread(fd, b, sizeof(b), 0) != -1 || errno != ESPIPE)
        goto out;

    if (pwrite(fd, b, sizeof(b), 0) != -1 || errno != ESPIPE)
        goto out;

    rc = 0;

out:
    close(fd);
    return rc;
}

/* ================================================================
 * TC-03: FIFO and partial reads
 * ================================================================ */

static int tc03(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    char out[32] = {0};
    const char *s = "0123456789ABCDEF";
    int rc = -1;

    if (fd < 0)
        return -1;

    if (write_all(fd, s, 16))
        goto out;

    if (read(fd, out, 5) != 5)
        goto out;

    if (memcmp(out, "01234", 5))
        goto out;

    memset(out, 0, sizeof(out));

    if (read(fd, out, 20) != 11)
        goto out;

    if (memcmp(out, "56789ABCDEF", 11))
        goto out;

    rc = 0;

out:
    close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-04: Ring buffer wrap-around
 * ================================================================ */

static int tc04(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    unsigned char *w = malloc(capacity);
    unsigned char *r = malloc(capacity);
    size_t first = capacity > 128 ? capacity - 32 : capacity;
    size_t half = first / 2;
    int rc = -1;

    if (fd < 0 || !w || !r)
        goto out;

    for (size_t i = 0; i < first; i++)
        w[i] = (unsigned char)(i * 7 + 3);

    if (write_all(fd, w, first))
        goto out;

    if (read_exact(fd, r, half))
        goto out;

    if (memcmp(r, w, half))
        goto out;

    for (size_t i = 0; i < half; i++)
        w[i] = (unsigned char)(i * 13 + 11);

    if (write_all(fd, w, half))
        goto out;

    if (read_exact(fd, r, first - half))
        goto out;

    for (size_t i = 0; i < first - half; i++) {
        unsigned char expected =
            (unsigned char)((half + i) * 7 + 3);

        if (r[i] != expected)
            goto out;
    }

    if (read_exact(fd, r, half))
        goto out;

    if (memcmp(r, w, half))
        goto out;

    rc = 0;

out:
    free(w);
    free(r);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * Blocking reader/writer helpers
 * ================================================================ */

struct io_ctx {
    int fd;
    const void *data;
    size_t len;
    ssize_t result;
    int error;
    atomic_int done;
};

static void *reader_thread(void *arg)
{
    struct io_ctx *c = arg;
    unsigned char buf[128];

    c->result = read(c->fd, buf, sizeof(buf));
    c->error = c->result < 0 ? errno : 0;
    atomic_store(&c->done, 1);
    return NULL;
}

static void *writer_thread(void *arg)
{
    struct io_ctx *c = arg;

    c->result = write(c->fd, c->data, c->len);
    c->error = c->result < 0 ? errno : 0;
    atomic_store(&c->done, 1);
    return NULL;
}

/* ================================================================
 * TC-05: Blocking read wakeup
 * ================================================================ */

static int tc05(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    struct io_ctx c = {0};
    pthread_t t;
    int rc = -1;

    if (w < 0 || r < 0)
        goto out;

    c.fd = r;
    atomic_init(&c.done, 0);

    if (pthread_create(&t, NULL, reader_thread, &c))
        goto out;

    sleep_ms(200);

    if (atomic_load(&c.done)) {
        pthread_join(t, NULL);
        goto out;
    }

    if (write_all(w, "WAKE", 4)) {
        pthread_join(t, NULL);
        goto out;
    }

    pthread_join(t, NULL);

    if (c.result != 4)
        goto out;

    rc = 0;

out:
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-06: EOF after last writer closes
 * ================================================================ */

static int tc06(void)
{
    int r = open(DEV0, O_RDONLY | O_NONBLOCK);
    char b[8];
    ssize_t n;
    int rc = -1;

    if (r < 0)
        return -1;

    n = read(r, b, sizeof(b));

    if (n == -1 && errno == EAGAIN)
        rc = 0;

    close(r);

    r = open(DEV0, O_RDONLY);

    if (r < 0)
        return -1;

    n = read(r, b, sizeof(b));

    if (n == 0)
        rc = 0;
    else
        rc = -1;

    close(r);
    return rc;
}

/* ================================================================
 * TC-07: Maximum partial write
 * ================================================================ */

static int tc07(void)
{
    int fd = open(DEV0, O_RDWR);
    unsigned char *w = malloc(capacity + 128);
    unsigned char *r = malloc(capacity);
    ssize_t n;
    int rc = -1;

    if (fd < 0 || !w || !r)
        goto out;

    for (size_t i = 0; i < capacity + 128; i++)
        w[i] = (unsigned char)i;

    if (write_all(fd, w, 100))
        goto out;

    n = write(fd, w + 100, capacity - 100 + 128);

    if (n != (ssize_t)(capacity - 100))
        goto out;

    if (read_exact(fd, r, capacity))
        goto out;

    if (memcmp(r, w, capacity))
        goto out;

    rc = 0;

out:
    free(w);
    free(r);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-08: Blocking write wakeup
 * ================================================================ */

static int tc08(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    unsigned char *fill = malloc(capacity);
    unsigned char extra[64];
    unsigned char *out = malloc(capacity);
    struct io_ctx c = {0};
    pthread_t t;
    int rc = -1;

    if (w < 0 || r < 0 || !fill || !out)
        goto done;

    memset(fill, 0x31, capacity);
    memset(extra, 0x72, sizeof(extra));

    if (write_all(w, fill, capacity))
        goto done;

    c.fd = w;
    c.data = extra;
    c.len = sizeof(extra);
    atomic_init(&c.done, 0);

    if (pthread_create(&t, NULL, writer_thread, &c))
        goto done;

    sleep_ms(200);

    if (atomic_load(&c.done)) {
        pthread_join(t, NULL);
        goto done;
    }

    if (read_exact(r, out, capacity)) {
        pthread_join(t, NULL);
        goto done;
    }

    pthread_join(t, NULL);

    if (c.result != 64)
        goto done;

    if (read_exact(r, out, 64))
        goto done;

    if (memcmp(out, extra, 64))
        goto done;

    rc = 0;

done:
    free(fill);
    free(out);
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-09: Atomic writes <= 64 bytes
 * ================================================================ */

struct packet {
    uint32_t magic;
    uint32_t id;
    uint32_t seq;
    uint32_t checksum;
    unsigned char payload[48];
};

static uint32_t packet_checksum(const struct packet *p)
{
    uint32_t x = p->magic ^ p->id ^ p->seq;

    for (size_t i = 0; i < sizeof(p->payload); i++)
        x = x * 131U + p->payload[i];

    return x;
}

struct atomic_arg {
    int id;
    int count;
    atomic_int *error;
};

static void *atomic_writer(void *arg)
{
    struct atomic_arg *a = arg;
    int fd = open(DEV0, O_WRONLY);

    if (fd < 0) {
        atomic_store(a->error, 1);
        return NULL;
    }

    for (int i = 0; i < a->count; i++) {
        struct packet p = {0};

        p.magic = PKT_MAGIC;
        p.id = (uint32_t)a->id;
        p.seq = (uint32_t)i;
        memset(p.payload, 'A' + a->id, sizeof(p.payload));
        p.checksum = packet_checksum(&p);

        if (write(fd, &p, sizeof(p)) != (ssize_t)sizeof(p)) {
            atomic_store(a->error, 1);
            break;
        }
    }

    close(fd);
    return NULL;
}

static int tc09(void)
{
    pthread_t threads[4];
    struct atomic_arg args[4];
    atomic_int error = 0;
    int r = open(DEV0, O_RDONLY);
    int keeper = open(DEV0, O_WRONLY);
    int started = 0;
    int rc = -1;

    if (r < 0 || keeper < 0)
        goto out;

    for (int i = 0; i < 4; i++) {
        args[i].id = i;
        args[i].count = 100;
        args[i].error = &error;

        if (pthread_create(&threads[i], NULL, atomic_writer, &args[i]))
            goto join;

        started++;
    }

    for (int i = 0; i < 400; i++) {
        struct packet p;
        ssize_t n = read(r, &p, sizeof(p));

        if (n != sizeof(p) ||
            p.magic != PKT_MAGIC ||
            p.id >= 4 ||
            p.checksum != packet_checksum(&p)) {
            atomic_store(&error, 1);
            break;
        }
    }

join:
    for (int i = 0; i < started; i++)
        pthread_join(threads[i], NULL);

    if (!atomic_load(&error) && started == 4)
        rc = 0;

out:
    if (r >= 0) close(r);
    if (keeper >= 0) close(keeper);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-10: Signal interruption of blocking read and write
 * ================================================================ */

static volatile sig_atomic_t signal_hits;

static void signal_handler(int sig)
{
    (void)sig;
    signal_hits++;
}

struct signal_arg {
    int fd;
    atomic_int done;
    ssize_t result;
    int error;
    int is_write;
};

static void *signal_io_thread(void *arg)
{
    struct signal_arg *a = arg;
    unsigned char data[64] = {0};

    if (a->is_write)
        a->result = write(a->fd, data, sizeof(data));
    else
        a->result = read(a->fd, data, sizeof(data));

    a->error = a->result < 0 ? errno : 0;
    atomic_store(&a->done, 1);
    return NULL;
}

static int tc10(void)
{
    struct sigaction sa, old;
    int w = -1, r = -1;
    pthread_t t;
    struct signal_arg a;
    int rc = -1;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGUSR1, &sa, &old))
        return -1;

    w = open(DEV0, O_WRONLY);
    r = open(DEV0, O_RDONLY);

    if (w < 0 || r < 0)
        goto out;

    /* Case A: interrupt a sleeping reader. */
    signal_hits = 0;
    memset(&a, 0, sizeof(a));
    a.fd = r;
    atomic_init(&a.done, 0);

    if (pthread_create(&t, NULL, signal_io_thread, &a))
        goto out;

    sleep_ms(250);
    pthread_kill(t, SIGUSR1);
    pthread_join(t, NULL);

    if (a.result != -1 || a.error != EINTR || signal_hits == 0) {
        fprintf(stderr,
                "  [ERR] read signal: result=%zd errno=%d hits=%d\n",
                a.result, a.error, (int)signal_hits);
        goto out;
    }

    /* Case B: interrupt a writer blocked on a full buffer. */
    unsigned char *fill = malloc(capacity);

    if (!fill)
        goto out;

    memset(fill, 0x44, capacity);

    if (write_all(w, fill, capacity)) {
        free(fill);
        goto out;
    }

    free(fill);

    signal_hits = 0;
    memset(&a, 0, sizeof(a));
    a.fd = w;
    a.is_write = 1;
    atomic_init(&a.done, 0);

    if (pthread_create(&t, NULL, signal_io_thread, &a))
        goto out;

    sleep_ms(250);
    pthread_kill(t, SIGUSR1);
    pthread_join(t, NULL);

    if (a.result != -1 || a.error != EINTR || signal_hits == 0) {
        fprintf(stderr,
                "  [ERR] write signal: result=%zd errno=%d hits=%d\n",
                a.result, a.error, (int)signal_hits);
        goto out;
    }

    rc = 0;

out:
    sigaction(SIGUSR1, &old, NULL);
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-11: EFAULT and buffer preservation
 * ================================================================ */

static int tc11(void)
{
    long page = sysconf(_SC_PAGESIZE);
    unsigned char *mem = MAP_FAILED;
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    char verify[32];
    const char *sentinel = "SENTINEL_1234567";
    int rc = -1;

    if (fd < 0 || page <= 0)
        goto out;

    mem = mmap(NULL, (size_t)page * 2,
               PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (mem == MAP_FAILED)
        goto out;

    if (mprotect(mem + page, (size_t)page, PROT_NONE))
        goto out;

    if (write_all(fd, sentinel, 16))
        goto out;

    /* Invalid read destinations must not consume data. */
    if (read(fd, NULL, 8) != -1 || errno != EFAULT)
        goto out;

    if (read(fd, mem + page, 8) != -1 || errno != EFAULT)
        goto out;

    /* Invalid write sources must not insert data. */
    if (write(fd, NULL, 8) != -1 || errno != EFAULT)
        goto out;

    if (write(fd, mem + page, 8) != -1 || errno != EFAULT)
        goto out;

    memset(verify, 0, sizeof(verify));

    if (read(fd, verify, 16) != 16)
        goto out;

    if (memcmp(verify, sentinel, 16))
        goto out;

    if (read(fd, verify, 1) != -1 || errno != EAGAIN)
        goto out;

    rc = 0;

out:
    if (mem != MAP_FAILED)
        munmap(mem, (size_t)page * 2);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-12: poll states
 * ================================================================ */

static int tc12(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    struct pollfd p = {0};
    unsigned char *fill = malloc(capacity);
    int rc = -1;

    if (w < 0 || r < 0 || !fill)
        goto out;

    p.fd = r;
    p.events = POLLIN | POLLOUT;

    if (poll(&p, 1, 0) != 1)
        goto out;

    if (!(p.revents & POLLOUT) || (p.revents & POLLIN))
        goto out;

    if (write_all(w, "POLL", 4))
        goto out;

    if (poll(&p, 1, 0) != 1)
        goto out;

    if (!(p.revents & POLLIN))
        goto out;

    memset(fill, 0x55, capacity - 4);

    if (write_all(w, fill, capacity - 4))
        goto out;

    if (poll(&p, 1, 0) != 1)
        goto out;

    if (p.revents & POLLOUT)
        goto out;

    rc = 0;

out:
    free(fill);
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-13: dup descriptor lifetime
 * ================================================================ */

static int tc13(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    int w2 = -1;
    char b[16];
    int rc = -1;

    if (w < 0 || r < 0)
        goto out;

    w2 = dup(w);

    if (w2 < 0)
        goto out;

    close(w);
    w = -1;

    if (write_all(w2, "DUP_TEST", 8))
        goto out;

    if (read_exact(r, b, 8))
        goto out;

    if (memcmp(b, "DUP_TEST", 8))
        goto out;

    close(w2);
    w2 = -1;

    /* Last writer is gone; empty read must return EOF. */
    if (read(r, b, sizeof(b)) != 0)
        goto out;

    rc = 0;

out:
    if (w >= 0) close(w);
    if (w2 >= 0) close(w2);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-14 and TC-15: selected byte-accounting stress implementations
 * ================================================================ */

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

static int tc14(void)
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
	       DEV0, stress_seconds);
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

	for (int s = 0; s < stress_seconds; s++) {
		sleep_ms(1000);
		if (atomic_load(&g_stress_rdone) > 0)
			break;
		if ((s + 1) % 15 == 0 || s + 1 == stress_seconds) {
			printf("  [INFO] ... elapsed %d/%d s\n", s + 1, stress_seconds);
			fflush(stdout);
		}
	}

stop_threads:
	atomic_store(&g_stress_stop, 1);

	/* A reader exiting before EOF means it failed: drain so writers can exit. */
	while (atomic_load(&g_stress_wdone) < w_started) {
		if (atomic_load(&g_stress_rdone) > 0 || r_started < STRESS_READERS)
			drain(DEV0);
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

	tc14_write_bytes = (unsigned long long)(grand_w * 32ULL);
	tc14_read_bytes = (unsigned long long)(grand_r * 32ULL);
	drain(DEV0);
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

static int tc15(void)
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
			drain(DEV1);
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

	tc15_write_bytes = (unsigned long long)w_tot;
	tc15_read_bytes = (unsigned long long)r_tot;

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

	drain(DEV1);
	return rc;
}


/* ================================================================
 * TC-16: Zero-length operations
 * ================================================================ */

static int tc16(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    char b = 'X';
    int rc = -1;

    if (fd < 0)
        return -1;

    if (read(fd, &b, 0) != 0)
        goto out;

    if (write(fd, &b, 0) != 0)
        goto out;

    if (read(fd, &b, 1) != -1 || errno != EAGAIN)
        goto out;

    rc = 0;

out:
    close(fd);
    return rc;
}

/* ================================================================
 * TC-17: Write larger than capacity
 * ================================================================ */

static int tc17(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    unsigned char *w = malloc(capacity + 512);
    unsigned char *r = malloc(capacity);
    ssize_t n;
    int rc = -1;

    if (fd < 0 || !w || !r)
        goto out;

    memset(w, 0xA5, capacity + 512);

    n = write(fd, w, capacity + 512);

    if (n != (ssize_t)capacity)
        goto out;

    if (write(fd, w, 1) != -1 || errno != EAGAIN)
        goto out;

    if (read_exact(fd, r, capacity))
        goto out;

    if (memcmp(w, r, capacity))
        goto out;

    rc = 0;

out:
    free(w);
    free(r);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-18: Atomic boundaries and failed-write preservation
 * ================================================================ */

static int tc18(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    unsigned char *fill = malloc(capacity);
    unsigned char *verify = malloc(capacity);
    unsigned char data[65];
    unsigned char sentinel[16];
    long page = sysconf(_SC_PAGESIZE);
    unsigned char *bad = MAP_FAILED;
    int rc = -1;

    if (fd < 0 || !fill || !verify || page <= 0)
        goto out;

    memset(fill, 0x22, capacity);
    memset(data, 0x5A, sizeof(data));
    memset(sentinel, 0xC3, sizeof(sentinel));

    /* 64 bytes must fail atomically when only 63 bytes are free. */
    if (write_all(fd, fill, capacity - 63))
        goto out;

    if (write(fd, data, 64) != -1 || errno != EAGAIN)
        goto out;

    if (read_exact(fd, verify, capacity - 63))
        goto out;

    if (memcmp(verify, fill, capacity - 63))
        goto out;

    /* A 63-byte write can fit into 63 free bytes. */
    if (write(fd, data, 63) != 63)
        goto out;

    if (read_exact(fd, verify, 63))
        goto out;

    if (memcmp(verify, data, 63))
        goto out;

    /* Verify a failed user copy does not modify existing data. */
    if (write_all(fd, sentinel, sizeof(sentinel)))
        goto out;

    bad = mmap(NULL, (size_t)page,
               PROT_READ | PROT_WRITE,
               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    if (bad == MAP_FAILED)
        goto out;

    if (mprotect(bad, (size_t)page, PROT_NONE))
        goto out;

    if (write(fd, bad, 64) != -1 || errno != EFAULT)
        goto out;

    memset(verify, 0, 16);

    if (read(fd, verify, 16) != 16)
        goto out;

    if (memcmp(verify, sentinel, 16))
        goto out;

    rc = 0;

out:
    if (bad != MAP_FAILED)
        munmap(bad, (size_t)page);
    free(fill);
    free(verify);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-19: Multiple blocking readers
 * ================================================================ */

struct multi_reader_arg {
    int fd;
    atomic_int *done;
    ssize_t result;
};

static void *multi_reader(void *arg)
{
    struct multi_reader_arg *a = arg;
    unsigned char b[16];

    a->result = read(a->fd, b, sizeof(b));
    atomic_fetch_add(a->done, 1);
    return NULL;
}

static int tc19(void)
{
    int w = -1;
    int r[2] = {-1, -1};
    pthread_t t[2];
    struct multi_reader_arg a[2] = {0};
    atomic_int done;
    int created = 0;
    int rc = -1;

    atomic_init(&done, 0);

    w = open(DEV0, O_WRONLY);
    if (w < 0)
        goto cleanup;

    for (int i = 0; i < 2; i++) {
        r[i] = open(DEV0, O_RDONLY);
        if (r[i] < 0)
            goto cleanup;

        a[i].fd = r[i];
        a[i].done = &done;

        if (pthread_create(&t[i], NULL, multi_reader, &a[i]))
            goto cleanup;

        created++;
    }

    /* Ensure both readers have had time to block on the empty pipe. */
    sleep_ms(200);

    if (atomic_load(&done) != 0)
        goto cleanup;

    /* Release one reader with exactly one 8-byte chunk. */
    if (write_all(w, "AAAAAAAA", 8))
        goto cleanup;

    {
        long long deadline = now_ms() + 2000;
        while (atomic_load(&done) < 1 && now_ms() < deadline)
            sleep_ms(10);
        if (atomic_load(&done) != 1)
            goto cleanup;
    }

    /* The second reader must still be waiting; wake it separately. */
    if (write_all(w, "BBBBBBBB", 8))
        goto cleanup;

    {
        long long deadline = now_ms() + 2000;
        while (atomic_load(&done) < 2 && now_ms() < deadline)
            sleep_ms(10);
        if (atomic_load(&done) != 2)
            goto cleanup;
    }

    if (a[0].result == 8 && a[1].result == 8)
        rc = 0;

cleanup:
    /* Closing the final writer must wake any reader still blocked in read(). */
    if (w >= 0) {
        close(w);
        w = -1;
    }

    for (int i = 0; i < created; i++)
        pthread_join(t[i], NULL);

    for (int i = 0; i < 2; i++) {
        if (r[i] >= 0)
            close(r[i]);
    }

    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-20: Concurrent atomic writer verification
 *
 * Four writers each submit 100 packets of exactly 64 bytes.
 * Writers use O_NONBLOCK so a full buffer cannot leave a thread
 * stuck forever. The main thread drains and validates every packet.
 * ================================================================ */

#define TC20_WRITERS 4
#define TC20_PACKETS 100
#define TC20_TOTAL (TC20_WRITERS * TC20_PACKETS)
#define TC20_TIMEOUT_MS 15000

struct tc20_writer_arg {
    int id;
    atomic_int *error;
    atomic_int *done;
};

static void *tc20_writer(void *arg)
{
    struct tc20_writer_arg *a = arg;
    int fd = open(DEV0, O_WRONLY | O_NONBLOCK);
    long long overall_deadline = now_ms() + TC20_TIMEOUT_MS;

    if (fd < 0) {
        atomic_store(a->error, 1);
        atomic_fetch_add(a->done, 1);
        return NULL;
    }

    for (int seq = 0; seq < TC20_PACKETS; seq++) {
        struct packet p = {0};
        int completed = 0;

        p.magic = PKT_MAGIC;
        p.id = (uint32_t)a->id;
        p.seq = (uint32_t)seq;
        memset(p.payload, 'A' + a->id, sizeof(p.payload));
        p.checksum = packet_checksum(&p);

        while (!completed && now_ms() < overall_deadline) {
            ssize_t n = write(fd, &p, sizeof(p));

            if (n == (ssize_t)sizeof(p)) {
                completed = 1;
                break;
            }

            if (n < 0 && errno == EINTR)
                continue;

            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd pfd = {
                    .fd = fd,
                    .events = POLLOUT,
                    .revents = 0
                };
                int pr = poll(&pfd, 1, 100);

                if (pr < 0 && errno != EINTR) {
                    atomic_store(a->error, 1);
                    goto out;
                }
                continue;
            }

            /* A <=64-byte atomic write must not be partially accepted. */
            atomic_store(a->error, 1);
            goto out;
        }

        if (!completed) {
            atomic_store(a->error, 1);
            break;
        }
    }

out:
    close(fd);
    atomic_fetch_add(a->done, 1);
    return NULL;
}

static int tc20(void)
{
    pthread_t threads[TC20_WRITERS];
    struct tc20_writer_arg args[TC20_WRITERS];
    unsigned char seen[TC20_WRITERS][TC20_PACKETS] = {{0}};
    atomic_int error;
    atomic_int done;
    int reader = -1;
    int started = 0;
    int received = 0;
    int rc = -1;
    long long deadline;

    atomic_init(&error, 0);
    atomic_init(&done, 0);

    /* O_RDWR prevents open-order deadlock; nonblocking avoids blocking reads. */
    reader = open(DEV0, O_RDWR | O_NONBLOCK);
    if (reader < 0)
        goto cleanup;

    for (int i = 0; i < TC20_WRITERS; i++) {
        args[i].id = i;
        args[i].error = &error;
        args[i].done = &done;

        if (pthread_create(&threads[i], NULL, tc20_writer, &args[i])) {
            atomic_store(&error, 1);
            goto cleanup;
        }
        started++;
    }

    deadline = now_ms() + TC20_TIMEOUT_MS;

    while (received < TC20_TOTAL && now_ms() < deadline) {
        struct pollfd pfd = {
            .fd = reader,
            .events = POLLIN,
            .revents = 0
        };
        struct packet p;
        int pr = poll(&pfd, 1, 100);
        ssize_t n;

        if (pr < 0) {
            if (errno == EINTR)
                continue;
            atomic_store(&error, 1);
            break;
        }
        if (pr == 0)
            continue;
        if (!(pfd.revents & POLLIN)) {
            atomic_store(&error, 1);
            break;
        }

        n = read(reader, &p, sizeof(p));
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR))
            continue;
        if (n != (ssize_t)sizeof(p) ||
            p.magic != PKT_MAGIC ||
            p.id >= TC20_WRITERS ||
            p.seq >= TC20_PACKETS ||
            p.checksum != packet_checksum(&p)) {
            atomic_store(&error, 1);
            break;
        }

        for (size_t j = 0; j < sizeof(p.payload); j++) {
            if (p.payload[j] != (unsigned char)('A' + p.id)) {
                atomic_store(&error, 1);
                break;
            }
        }
        if (atomic_load(&error))
            break;

        if (seen[p.id][p.seq]) {
            atomic_store(&error, 1);
            break;
        }

        seen[p.id][p.seq] = 1;
        received++;
    }

    if (received != TC20_TOTAL)
        atomic_store(&error, 1);

cleanup:
    /* Writers are nonblocking and have bounded retry loops, so joins are bounded. */
    for (int i = 0; i < started; i++)
        pthread_join(threads[i], NULL);

    if (reader >= 0) {
        close(reader);
        reader = -1;
    }

    if (started == TC20_WRITERS &&
        atomic_load(&done) == TC20_WRITERS &&
        received == TC20_TOTAL &&
        !atomic_load(&error)) {
        int complete = 1;

        for (int i = 0; i < TC20_WRITERS; i++) {
            for (int j = 0; j < TC20_PACKETS; j++) {
                if (!seen[i][j]) {
                    complete = 0;
                    break;
                }
            }
            if (!complete)
                break;
        }

        if (complete)
            rc = 0;
    }

    drain(DEV0);
    return rc;
}

#undef TC20_WRITERS
#undef TC20_PACKETS
#undef TC20_TOTAL
#undef TC20_TIMEOUT_MS

/* ================================================================
 * TC-21: Open/close stress
 * ================================================================ */

static void *open_close_worker(void *arg)
{
    const char *path = arg;

    for (int i = 0; i < 500; i++) {
        int fd = open(path, O_RDWR | O_NONBLOCK);

        if (fd < 0)
            return (void *)1;

        close(fd);
    }

    return NULL;
}

static int tc21(void)
{
    pthread_t t[8];
    int started = 0;
    int rc = 0;

    for (int i = 0; i < 8; i++) {
        if (pthread_create(&t[i], NULL, open_close_worker,
                           (void *)(i & 1 ? DEV1 : DEV0))) {
            rc = -1;
            break;
        }
        started++;
    }

    for (int i = 0; i < started; i++) {
        void *result = NULL;
        pthread_join(t[i], &result);

        if (result)
            rc = -1;
    }

    return rc;
}

/* ================================================================
 * TC-22: fork descriptor lifetime
 * ================================================================ */

static int tc22(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    pid_t pid;
    int status;
    char b[8];
    int rc = -1;

    if (w < 0 || r < 0)
        goto out;

    pid = fork();

    if (pid < 0)
        goto out;

    if (pid == 0) {
        close(r);

        if (write_all(w, "FORK", 4))
            _exit(1);

        close(w);
        _exit(0);
    }

    close(w);
    w = -1;

    if (read_exact(r, b, 4))
        goto wait_child;

    if (memcmp(b, "FORK", 4))
        goto wait_child;

    rc = 0;

wait_child:
    waitpid(pid, &status, 0);

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        rc = -1;

out:
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-23: POLLOUT wakeup
 * ================================================================ */

static int tc23(void)
{
    int w = open(DEV0, O_WRONLY);
    int r = open(DEV0, O_RDONLY);
    unsigned char *fill = malloc(capacity);
    struct pollfd p;
    int rc = -1;

    if (w < 0 || r < 0 || !fill)
        goto out;

    memset(fill, 0x77, capacity);

    if (write_all(w, fill, capacity))
        goto out;

    p.fd = w;
    p.events = POLLOUT;
    p.revents = 0;

    if (poll(&p, 1, 0) != 0)
        goto out;

    if (read(r, fill, 128) != 128)
        goto out;

    if (poll(&p, 1, 1000) != 1)
        goto out;

    if (!(p.revents & POLLOUT))
        goto out;

    rc = 0;

out:
    free(fill);
    if (w >= 0) close(w);
    if (r >= 0) close(r);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * TC-24: Repeated ring-buffer wrap-around
 * ================================================================ */

static int tc24(void)
{
    int fd = open(DEV0, O_RDWR | O_NONBLOCK);
    unsigned char *w = malloc(capacity);
    unsigned char *r = malloc(capacity);
    int rc = -1;

    if (fd < 0 || !w || !r)
        goto out;

    for (int round = 0; round < 100; round++) {
        for (size_t i = 0; i < capacity; i++)
            w[i] = (unsigned char)(i * 17 + round);

        if (write_all(fd, w, capacity))
            goto out;

        if (read_exact(fd, r, capacity))
            goto out;

        if (memcmp(w, r, capacity))
            goto out;
    }

    rc = 0;

out:
    free(w);
    free(r);
    if (fd >= 0) close(fd);
    drain(DEV0);
    return rc;
}

/* ================================================================
 * Test runner
 * ================================================================ */

struct test_entry {
    const char *id;
    const char *name;
    int (*fn)(void);
};

static const struct test_entry tests[] = {
    {"TC-01", "Device existence, capacity and isolation", tc01},
    {"TC-02", "Stream semantics and ESPIPE", tc02},
    {"TC-03", "FIFO and partial reads", tc03},
    {"TC-04", "Ring buffer wrap-around", tc04},
    {"TC-05", "Blocking read wakeup", tc05},
    {"TC-06", "EOF when no writers remain", tc06},
    {"TC-07", "Maximum partial write", tc07},
    {"TC-08", "Blocking write wakeup", tc08},
    {"TC-09", "Atomic writes and concurrent writers", tc09},
    {"TC-10", "Signal interruption of blocking I/O", tc10},
    {"TC-11", "EFAULT and buffer preservation", tc11},
    {"TC-12", "poll readiness states", tc12},
    {"TC-13", "dup descriptor lifetime", tc13},
    {"TC-14", "4-writer / 4-reader stress", tc14},
    {"TC-15", "Concurrent mixed-size transfers", tc15},
    {"TC-16", "Zero-length read/write", tc16},
    {"TC-17", "Write larger than capacity", tc17},
    {"TC-18", "Atomic boundaries and EFAULT preservation", tc18},
    {"TC-19", "Multiple blocking readers", tc19},
    {"TC-20", "Concurrent atomic writer verification", tc20},
    {"TC-21", "Open/close stress", tc21},
    {"TC-22", "fork descriptor lifetime", tc22},
    {"TC-23", "POLLOUT wakeup", tc23},
    {"TC-24", "Repeated ring-buffer wrap-around", tc24}
};

int main(int argc, char **argv)
{
    const char *only = NULL;
    int quick = 0;
    int skip_stress = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--quick")) {
            quick = 1;
        } else if (!strcmp(argv[i], "--stress-secs") && i + 1 < argc) {
            stress_seconds = atoi(argv[++i]);
            if (stress_seconds <= 0)
                stress_seconds = 1;
        } else if (!strcmp(argv[i], "--only") && i + 1 < argc) {
            only = argv[++i];
        } else if (!strcmp(argv[i], "--skip-stress")) {
            skip_stress = 1;
        } else {
            fprintf(stderr,
                    "Usage: %s [--quick] [--stress-secs N] [--only TC-XX] [--skip-stress]\n",
                    argv[0]);
            return 2;
        }
    }

    if (quick)
        stress_seconds = 5;

    capacity = get_capacity();

    printf("====================================================\n");
    printf("          SBPIPE CHARACTER DRIVER TEST SUITE\n");
    printf("====================================================\n");
    printf("Device 0 : %s\n", DEV0);
    printf("Device 1 : %s\n", DEV1);
    printf("Capacity : %zu bytes\n", capacity);
    printf("Stress   : %d seconds%s\n", stress_seconds,
           skip_stress ? " (TC-14 and TC-15 skipped)" : "");
    printf("====================================================\n");

    clean_devices();

    size_t count = sizeof(tests) / sizeof(tests[0]);
    long long suite_start = now_ms();

    for (size_t i = 0; i < count; i++) {
        if (only && strcmp(only, tests[i].id))
            continue;
        if (skip_stress &&
            (!strcmp(tests[i].id, "TC-14") || !strcmp(tests[i].id, "TC-15")))
            continue;

        total++;

        reset_io_metrics();
        long long start = now_ms();
        int rc = tests[i].fn();
        long long elapsed = now_ms() - start;

        if (rc == 0)
            passed++;
        else
            failed++;

        printf("[%s] %-5s | %s", rc == 0 ? "PASS" : "FAIL",
               tests[i].id, tests[i].name);
        print_test_metrics(tests[i].id, rc);
        printf(" | TIME=%lld ms\n", elapsed);
        fflush(stdout);
    }

    clean_devices();
    long long suite_elapsed = now_ms() - suite_start;

    printf("SUMMARY | PASS=%d | FAIL=%d | TOTAL=%d | TIME=%lld ms (%.3f s)\n",
           passed, failed, total, suite_elapsed, suite_elapsed / 1000.0);

    return failed == 0 && total > 0 ? 0 : 1;
}
