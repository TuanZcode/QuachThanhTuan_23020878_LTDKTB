
/* SPDX-License-Identifier: GPL-2.0 */
/*
 * test_sbpipe.c
 *
 * Comprehensive test suite for the sbpipe character driver.
 *
 * TC-01: Device existence, capacity parameter and device independence.
 * TC-02: Stream semantics: lseek(), pread() and pwrite() return ESPIPE.
 * TC-03: FIFO ordering, partial reads and ring-buffer wrap-around.
 * TC-04: Blocking read waits for data and wakes after a write.
 * TC-05: EOF when the buffer is empty and no writers remain.
 * TC-06: Nonblocking write when the buffer is full.
 * TC-07: Blocking write waits for free space and wakes after a read.
 * TC-08: Atomic write with a maximum size of 64 bytes.
 * TC-09: O_NONBLOCK read/write and EAGAIN handling.
 * TC-10: Blocking read interruption by a signal.
 * TC-11: EFAULT handling without consuming buffered data.
 * TC-12: poll() readiness for readable and writable states.
 * TC-13: Module reference count prevents unloading while open.
 * TC-14: Concurrent multi-writer stress with record integrity checking.
 * TC-15: Independent sbpipe1 operation with mixed transfer sizes.
 * TC-16: Kernel log inspection for new warnings and errors.
 * TC-17: Zero-length read() and write().
 * TC-18: Atomic write boundary tests: 1, 63, 64 and 65 bytes.
 * TC-19: Write request larger than ring-buffer capacity.
 * TC-20: Multiple blocking readers consuming one shared stream.
 * TC-21: Concurrent atomic writers with sequence and checksum validation.
 * TC-22: Concurrent open()/close() lifetime stress.
 * TC-23: dup() descriptor lifetime and last-writer-close behavior.
 * TC-24: poll(POLLOUT) wakeup after a full buffer becomes writable.
 *
 * Build:
 *   gcc -std=gnu11 -O2 -Wall -Wextra -pthread \
 *       test_sbpipe.c -o test_sbpipe
 *
 * Run:
 *   sudo ./test_sbpipe
 *   sudo ./test_sbpipe --quick
 *   sudo ./test_sbpipe --skip-stress
 *   sudo ./test_sbpipe --only TC-21
 *
 * Assumptions:
 *   - Device nodes: /dev/sbpipe0 and /dev/sbpipe1.
 *   - Module name: sbpipe.
 *   - Module parameter: /sys/module/sbpipe/parameters/capacity.
 *   - Atomic write limit: 64 bytes.
 */

#define _GNU_SOURCE

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <poll.h>
#include <signal.h>
#include <pthread.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <limits.h>

#define DEV0 "/dev/sbpipe0"
#define DEV1 "/dev/sbpipe1"

#define DEFAULT_CAPACITY 4096U
#define ATOMIC_MAX       64U
#define PKT_MAGIC        0x53425050U

#define NUM_WRITERS      4
#define NUM_READERS      4

static size_t g_capacity = DEFAULT_CAPACITY;
static bool g_quick = false;
static bool g_skip_stress = false;
static const char *g_only = NULL;

static int g_passed;
static int g_failed;
static int g_skipped;

/* Opened at program start to observe new kernel messages. */
static int g_kmsg_fd = -1;

static volatile sig_atomic_t g_signal_received;

#define PASS() do {                                      \
    printf("  [PASS] %s\n", __func__);                   \
    g_passed++;                                          \
    return 0;                                            \
} while (0)

#define FAIL(msg) do {                                   \
    printf("  [FAIL] %s: %s", __func__, msg);            \
    if (errno)                                           \
        printf(" (errno=%d: %s)", errno, strerror(errno)); \
    printf("\n");                                        \
    g_failed++;                                          \
    return -1;                                           \
} while (0)

#define SKIP(msg) do {                                   \
    printf("  [SKIP] %s: %s\n", __func__, msg);          \
    g_skipped++;                                         \
    return 0;                                            \
} while (0)

/* --------------------------------------------------------- */
/* General helpers                                            */
/* --------------------------------------------------------- */

static long long now_ms(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);

    return (long long)ts.tv_sec * 1000LL +
           ts.tv_nsec / 1000000LL;
}

static void sleep_ms(int ms)
{
    struct timespec ts;

    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;

    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

static int read_capacity(size_t *capacity)
{
    FILE *fp;
    unsigned long long value;

    fp = fopen("/sys/module/sbpipe/parameters/capacity", "r");
    if (!fp)
        return -1;

    if (fscanf(fp, "%llu", &value) != 1) {
        fclose(fp);
        return -1;
    }

    fclose(fp);

    if (value == 0 || value > SIZE_MAX)
        return -1;

    *capacity = (size_t)value;
    return 0;
}

static int write_all(int fd, const void *buffer, size_t length)
{
    const unsigned char *p = buffer;
    size_t done = 0;

    while (done < length) {
        ssize_t n = write(fd, p + done, length - done);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (n == 0) {
            errno = EIO;
            return -1;
        }

        done += (size_t)n;
    }

    return 0;
}

static int read_exact(int fd, void *buffer, size_t length)
{
    unsigned char *p = buffer;
    size_t done = 0;

    while (done < length) {
        ssize_t n = read(fd, p + done, length - done);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }

        if (n == 0) {
            errno = EPIPE;
            return -1;
        }

        done += (size_t)n;
    }

    return 0;
}

static void drain_device(const char *path)
{
    unsigned char buffer[4096];
    int fd = open(path, O_RDONLY | O_NONBLOCK);

    if (fd < 0)
        return;

    while (read(fd, buffer, sizeof(buffer)) > 0)
        ;

    close(fd);
}

static int test_selected(const char *name)
{
    return !g_only || strcmp(g_only, name) == 0;
}

static void run_test(const char *name, int (*fn)(void))
{
    if (!test_selected(name))
        return;

    printf("\n[%s]\n", name);
    fn();
}

static void signal_handler(int signo)
{
    (void)signo;
    g_signal_received = 1;
}

/* --------------------------------------------------------- */
/* Packet definitions and integrity helpers                   */
/* --------------------------------------------------------- */

struct packet32 {
    uint32_t magic;
    uint32_t writer;
    uint32_t sequence;
    uint32_t checksum;
    unsigned char payload[16];
};

struct packet64 {
    uint32_t magic;
    uint32_t writer;
    uint32_t sequence;
    uint32_t checksum;
    unsigned char payload[48];
};

_Static_assert(sizeof(struct packet32) == 32,
               "packet32 must be exactly 32 bytes");

_Static_assert(sizeof(struct packet64) == 64,
               "packet64 must be exactly 64 bytes");

static uint32_t checksum32(const struct packet32 *p)
{
    uint32_t value = p->magic ^ p->writer ^ p->sequence;
    size_t i;

    for (i = 0; i < sizeof(p->payload); i++)
        value = (value * 33U) ^ p->payload[i];

    return value;
}

static uint32_t checksum64(const struct packet64 *p)
{
    uint32_t value = p->magic ^ p->writer ^ p->sequence;
    size_t i;

    for (i = 0; i < sizeof(p->payload); i++)
        value = (value * 33U) ^ p->payload[i];

    return value;
}

/* --------------------------------------------------------- */
/* TC-01: Device existence and independence                   */
/* --------------------------------------------------------- */

static int tc01_devices_and_isolation(void)
{
    struct stat st0, st1;
    int fd0, fd1;
    char a = 'A', b = 'B';
    char x = 0, y = 0;

    if (stat(DEV0, &st0) < 0 || stat(DEV1, &st1) < 0)
        FAIL("Device nodes do not exist");

    if (!S_ISCHR(st0.st_mode) || !S_ISCHR(st1.st_mode))
        FAIL("Device nodes are not character devices");

    if (read_capacity(&g_capacity) < 0)
        SKIP("Cannot read module capacity parameter");

    fd0 = open(DEV0, O_RDWR | O_NONBLOCK);
    fd1 = open(DEV1, O_RDWR | O_NONBLOCK);

    if (fd0 < 0 || fd1 < 0)
        FAIL("Cannot open both devices");

    drain_device(DEV0);
    drain_device(DEV1);

    if (write(fd0, &a, 1) != 1 ||
        write(fd1, &b, 1) != 1) {
        close(fd0);
        close(fd1);
        FAIL("Write failed");
    }

    if (read(fd0, &x, 1) != 1 ||
        read(fd1, &y, 1) != 1) {
        close(fd0);
        close(fd1);
        FAIL("Read failed");
    }

    close(fd0);
    close(fd1);

    if (x != a || y != b)
        FAIL("Device data isolation failed");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-02: Stream semantics                                    */
/* --------------------------------------------------------- */

static int tc02_stream_espipe(void)
{
    int fd;
    char c = 0;
    ssize_t n;

    fd = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    errno = 0;
    n = lseek(fd, 0, SEEK_SET);

    if (n != -1 || errno != ESPIPE) {
        close(fd);
        FAIL("lseek() did not return ESPIPE");
    }

    errno = 0;
    n = pread(fd, &c, 1, 0);

    if (n != -1 || errno != ESPIPE) {
        close(fd);
        FAIL("pread() did not return ESPIPE");
    }

    errno = 0;
    n = pwrite(fd, &c, 1, 0);

    if (n != -1 || errno != ESPIPE) {
        close(fd);
        FAIL("pwrite() did not return ESPIPE");
    }

    close(fd);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-03: FIFO and ring-buffer wrap-around                    */
/* --------------------------------------------------------- */

static int tc03_fifo_and_wraparound(void)
{
    int fd;
    unsigned char input[256];
    unsigned char output[256];
    size_t i;

    if (g_capacity < sizeof(input))
        SKIP("Capacity smaller than 256 bytes");

    fd = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    drain_device(DEV0);

    for (i = 0; i < sizeof(input); i++)
        input[i] = (unsigned char)i;

    if (write_all(fd, input, 128) < 0) {
        close(fd);
        FAIL("Initial write failed");
    }

    if (read_exact(fd, output, 73) < 0) {
        close(fd);
        FAIL("Partial read failed");
    }

    if (memcmp(input, output, 73) != 0) {
        close(fd);
        FAIL("FIFO ordering failed");
    }

    if (write_all(fd, input + 128, 128) < 0) {
        close(fd);
        FAIL("Wrap-around write failed");
    }

    if (read_exact(fd, output, 183) < 0) {
        close(fd);
        FAIL("Final read failed");
    }

    if (memcmp(output, input + 73, 183) != 0) {
        close(fd);
        FAIL("Ring-buffer wrap-around corrupted data");
    }

    close(fd);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-04: Blocking read wakeup                                */
/* --------------------------------------------------------- */

struct read_thread_arg {
    int fd;
    ssize_t result;
    char value;
};

static void *blocking_reader(void *arg)
{
    struct read_thread_arg *a = arg;

    a->result = read(a->fd, &a->value, 1);
    return NULL;
}

static int tc04_blocking_read_wakeup(void)
{
    pthread_t thread;
    struct read_thread_arg arg;
    int writer, reader;

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY);
    reader = open(DEV0, O_RDONLY);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    arg.fd = reader;
    arg.result = -1;
    arg.value = 0;

    if (pthread_create(&thread, NULL, blocking_reader, &arg) != 0) {
        close(writer);
        close(reader);
        FAIL("pthread_create failed");
    }

    sleep_ms(150);

    if (write(writer, "R", 1) != 1) {
        close(writer);
        pthread_join(thread, NULL);
        close(reader);
        FAIL("Writer failed");
    }

    pthread_join(thread, NULL);

    close(writer);
    close(reader);

    if (arg.result != 1 || arg.value != 'R')
        FAIL("Blocking reader did not receive expected data");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-05: EOF after last writer closes                        */
/* --------------------------------------------------------- */

static int tc05_read_eof_no_writers(void)
{
    int writer, reader;
    char c;
    ssize_t n;

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY);
    reader = open(DEV0, O_RDONLY | O_NONBLOCK);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    close(writer);
    sleep_ms(50);

    n = read(reader, &c, 1);
    close(reader);

    if (n != 0)
        FAIL("Expected EOF when no writers remain");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-06: Nonblocking write on full buffer                    */
/* --------------------------------------------------------- */

static int tc06_write_max_possible(void)
{
    int fd;
    unsigned char *buffer;
    ssize_t n;

    if (g_capacity == 0)
        SKIP("Invalid capacity");

    fd = open(DEV0, O_WRONLY | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    drain_device(DEV0);

    buffer = malloc(g_capacity);
    if (!buffer) {
        close(fd);
        FAIL("malloc failed");
    }

    memset(buffer, 0x5A, g_capacity);

    n = write(fd, buffer, g_capacity);

    if (n != (ssize_t)g_capacity) {
        free(buffer);
        close(fd);
        FAIL("Could not fill the buffer");
    }

    errno = 0;
    n = write(fd, "X", 1);

    free(buffer);
    close(fd);

    if (n != -1 || errno != EAGAIN)
        FAIL("Write on full buffer did not return EAGAIN");

    drain_device(DEV0);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-07: Blocking write wakeup                               */
/* --------------------------------------------------------- */

struct write_thread_arg {
    int fd;
    ssize_t result;
};

static void *blocking_writer(void *arg)
{
    struct write_thread_arg *a = arg;
    char c = 'W';

    a->result = write(a->fd, &c, 1);
    return NULL;
}

static int tc07_blocking_write_wakeup(void)
{
    pthread_t thread;
    struct write_thread_arg arg;
    int writer, reader;
    unsigned char *buffer;
    char c;

    if (g_capacity < 2)
        SKIP("Capacity too small");

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY);
    reader = open(DEV0, O_RDONLY | O_NONBLOCK);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    buffer = malloc(g_capacity);
    if (!buffer) {
        close(writer);
        close(reader);
        FAIL("malloc failed");
    }

    memset(buffer, 'F', g_capacity);

    if (write_all(writer, buffer, g_capacity) < 0) {
        free(buffer);
        close(writer);
        close(reader);
        FAIL("Could not fill buffer");
    }

    free(buffer);

    arg.fd = writer;
    arg.result = -1;

    if (pthread_create(&thread, NULL, blocking_writer, &arg) != 0) {
        close(writer);
        close(reader);
        FAIL("Cannot create writer thread");
    }

    sleep_ms(150);

    if (read(reader, &c, 1) != 1) {
        pthread_join(thread, NULL);
        close(writer);
        close(reader);
        FAIL("Could not free buffer space");
    }

    pthread_join(thread, NULL);

    close(writer);
    close(reader);

    if (arg.result != 1)
        FAIL("Blocking writer did not complete");

    drain_device(DEV0);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-08: Atomic write of 64 bytes                            */
/* --------------------------------------------------------- */

static int tc08_atomic_64(void)
{
    int writer, reader;
    unsigned char input[64];
    unsigned char output[64];

    if (g_capacity < sizeof(input))
        SKIP("Capacity smaller than atomic write size");

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY | O_NONBLOCK);
    reader = open(DEV0, O_RDONLY | O_NONBLOCK);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    memset(input, 0xA5, sizeof(input));

    if (write(writer, input, sizeof(input)) != 64) {
        close(writer);
        close(reader);
        FAIL("64-byte write failed");
    }

    if (read_exact(reader, output, sizeof(output)) < 0) {
        close(writer);
        close(reader);
        FAIL("Read failed");
    }

    close(writer);
    close(reader);

    if (memcmp(input, output, sizeof(input)) != 0)
        FAIL("Atomic record corrupted");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-09: O_NONBLOCK and EAGAIN                               */
/* --------------------------------------------------------- */

static int tc09_nonblock_eagain(void)
{
    int reader, writer;
    unsigned char *buffer;
    char c;
    ssize_t n;

    drain_device(DEV0);

    reader = open(DEV0, O_RDONLY | O_NONBLOCK);
    writer = open(DEV0, O_WRONLY | O_NONBLOCK);

    if (reader < 0 || writer < 0)
        FAIL("Cannot open device");

    errno = 0;
    n = read(reader, &c, 1);

    if (n != -1 || errno != EAGAIN) {
        close(reader);
        close(writer);
        FAIL("Empty nonblocking read did not return EAGAIN");
    }

    buffer = malloc(g_capacity);
    if (!buffer) {
        close(reader);
        close(writer);
        FAIL("malloc failed");
    }

    memset(buffer, 'N', g_capacity);

    n = write(writer, buffer, g_capacity);

    if (n != (ssize_t)g_capacity) {
        free(buffer);
        close(reader);
        close(writer);
        FAIL("Could not fill buffer");
    }

    errno = 0;
    n = write(writer, "X", 1);

    free(buffer);
    close(reader);
    close(writer);

    if (n != -1 || errno != EAGAIN)
        FAIL("Full nonblocking write did not return EAGAIN");

    drain_device(DEV0);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-10: Signal interruption                                 */
/* --------------------------------------------------------- */

struct signal_thread_arg {
    pthread_t target;
};

static void *send_signal_thread(void *arg)
{
    struct signal_thread_arg *a = arg;

    sleep_ms(150);
    pthread_kill(a->target, SIGUSR1);

    return NULL;
}

static int tc10_signal_interrupt(void)
{
    struct sigaction sa, old_sa;
    struct signal_thread_arg arg;
    pthread_t sender;
    int fd;
    char c;
    ssize_t n;

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = signal_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;

    if (sigaction(SIGUSR1, &sa, &old_sa) < 0)
        FAIL("sigaction failed");

    drain_device(DEV0);

    fd = open(DEV0, O_RDONLY);
    if (fd < 0) {
        sigaction(SIGUSR1, &old_sa, NULL);
        FAIL("Cannot open device");
    }

    g_signal_received = 0;
    arg.target = pthread_self();

    if (pthread_create(&sender, NULL,
                       send_signal_thread, &arg) != 0) {
        close(fd);
        sigaction(SIGUSR1, &old_sa, NULL);
        FAIL("Cannot create signal thread");
    }

    errno = 0;
    n = read(fd, &c, 1);

    pthread_join(sender, NULL);
    close(fd);
    sigaction(SIGUSR1, &old_sa, NULL);

    if (!g_signal_received)
        FAIL("Signal handler was not executed");

    if (n != -1 || errno != EINTR)
        FAIL("Blocking read did not return EINTR");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-11: EFAULT must not consume buffered data               */
/* --------------------------------------------------------- */

static int tc11_efault_buffer_preserved(void)
{
    int fd;
    char input = 'E';
    char output = 0;
    ssize_t n;

    drain_device(DEV0);

    fd = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    if (write(fd, &input, 1) != 1) {
        close(fd);
        FAIL("Initial write failed");
    }

    errno = 0;
    n = read(fd, (void *)(uintptr_t)1, 1);

    if (n != -1 || errno != EFAULT) {
        close(fd);
        FAIL("Invalid read buffer did not return EFAULT");
    }

    if (read(fd, &output, 1) != 1) {
        close(fd);
        FAIL("Data was consumed after EFAULT");
    }

    close(fd);

    if (output != input)
        FAIL("Data corrupted after EFAULT");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-12: poll() readable and writable states                 */
/* --------------------------------------------------------- */

static int tc12_poll_states(void)
{
    int reader, writer;
    struct pollfd pfd;
    char c;

    drain_device(DEV0);

    reader = open(DEV0, O_RDONLY | O_NONBLOCK);
    writer = open(DEV0, O_WRONLY | O_NONBLOCK);

    if (reader < 0 || writer < 0)
        FAIL("Cannot open device");

    pfd.fd = reader;
    pfd.events = POLLIN;
    pfd.revents = 0;

    if (poll(&pfd, 1, 0) != 0) {
        close(reader);
        close(writer);
        FAIL("Empty buffer unexpectedly readable");
    }

    if (write(writer, "P", 1) != 1) {
        close(reader);
        close(writer);
        FAIL("Write failed");
    }

    pfd.revents = 0;

    if (poll(&pfd, 1, 500) <= 0 ||
        !(pfd.revents & POLLIN)) {
        close(reader);
        close(writer);
        FAIL("POLLIN was not reported");
    }

    if (read(reader, &c, 1) != 1) {
        close(reader);
        close(writer);
        FAIL("Read failed");
    }

    pfd.fd = writer;
    pfd.events = POLLOUT;
    pfd.revents = 0;

    if (poll(&pfd, 1, 500) <= 0 ||
        !(pfd.revents & POLLOUT)) {
        close(reader);
        close(writer);
        FAIL("POLLOUT was not reported");
    }

    close(writer);
    close(reader);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-13: Module reference count                              */
/* --------------------------------------------------------- */

static int tc13_module_reference_count(void)
{
    int fd;
    pid_t pid;
    int status;
    struct stat st;

    if (geteuid() != 0)
        SKIP("Requires root privileges");

    if (access("/sys/module/sbpipe", F_OK) < 0)
        SKIP("sbpipe module is not loaded");

    fd = open(DEV0, O_RDONLY | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    pid = fork();

    if (pid < 0) {
        close(fd);
        FAIL("fork failed");
    }

    if (pid == 0) {
        execlp("rmmod", "rmmod", "sbpipe", (char *)NULL);
        _exit(127);
    }

    if (waitpid(pid, &status, 0) < 0) {
        close(fd);
        FAIL("waitpid failed");
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 127) {
        close(fd);
        SKIP("Cannot execute rmmod");
    }

    /*
     * rmmod must fail while the device descriptor is open.
     * Also verify that the module remains present.
     */
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        close(fd);
        FAIL("rmmod succeeded while device was open");
    }

    if (stat("/sys/module/sbpipe", &st) < 0) {
        close(fd);
        FAIL("Module disappeared while descriptor was open");
    }

    close(fd);
    PASS();
}

/* --------------------------------------------------------- */
/* Shared concurrent writer test                              */
/* --------------------------------------------------------- */

struct writer_arg {
    int id;
    int fd;
    int count;
    int record_size;
    int error;
};

static void *record_writer(void *arg)
{
    struct writer_arg *a = arg;
    int i;

    for (i = 0; i < a->count; i++) {
        if (a->record_size == 32) {
            struct packet32 p;
            size_t j;

            p.magic = PKT_MAGIC;
            p.writer = (uint32_t)a->id;
            p.sequence = (uint32_t)i;

            for (j = 0; j < sizeof(p.payload); j++)
                p.payload[j] =
                    (unsigned char)(a->id * 17 + i + (int)j);

            p.checksum = checksum32(&p);

            if (write_all(a->fd, &p, sizeof(p)) < 0) {
                a->error = 1;
                break;
            }
        } else {
            struct packet64 p;
            size_t j;

            p.magic = PKT_MAGIC;
            p.writer = (uint32_t)a->id;
            p.sequence = (uint32_t)i;

            for (j = 0; j < sizeof(p.payload); j++)
                p.payload[j] =
                    (unsigned char)(a->id * 19 + i + (int)j);

            p.checksum = checksum64(&p);

            if (write_all(a->fd, &p, sizeof(p)) < 0) {
                a->error = 1;
                break;
            }
        }
    }

    return NULL;
}

/*
 * Read a byte stream and reconstruct fixed-size records.
 * read() is allowed to return fewer bytes than requested,
 * so record boundaries must never be inferred from read()
 * return values.
 */
static int run_record_stress(int record_size, int count)
{
    pthread_t threads[NUM_WRITERS];
    struct writer_arg args[NUM_WRITERS];
    int fds[NUM_WRITERS];
    int reader;
    int i;
    int total_records = NUM_WRITERS * count;
    int records_seen = 0;
    unsigned char *seen;
    unsigned char staging[4096];
    size_t used = 0;
    size_t expected_size = (size_t)record_size;
    int result = -1;
    int created = 0;

    if (g_capacity < expected_size) {
        errno = EINVAL;
        return -1;
    }

    seen = calloc(NUM_WRITERS, (size_t)count);
    if (!seen)
        return -1;

    drain_device(DEV0);

    /*
     * Open every writer before starting the reader. This keeps
     * writer count nonzero while the reader is waiting.
     */
    for (i = 0; i < NUM_WRITERS; i++) {
        fds[i] = open(DEV0, O_WRONLY);

        if (fds[i] < 0)
            goto cleanup_open;

        args[i].id = i;
        args[i].fd = fds[i];
        args[i].count = count;
        args[i].record_size = record_size;
        args[i].error = 0;
    }

    reader = open(DEV0, O_RDONLY);
    if (reader < 0)
        goto cleanup_open;

    for (i = 0; i < NUM_WRITERS; i++) {
        if (pthread_create(&threads[i], NULL,
                           record_writer, &args[i]) != 0)
            break;

        created++;
    }

    /*
     * If thread creation failed, close unused writer descriptors
     * so the reader can eventually observe EOF.
     */
    for (i = created; i < NUM_WRITERS; i++)
        close(fds[i]);

    while (records_seen < total_records) {
        unsigned char chunk[512];
        ssize_t n = read(reader, chunk, sizeof(chunk));

        if (n < 0) {
            if (errno == EINTR)
                continue;

            goto cleanup_threads;
        }

        if (n == 0)
            break;

        if (used + (size_t)n > sizeof(staging))
            goto cleanup_threads;

        memcpy(staging + used, chunk, (size_t)n);
        used += (size_t)n;

        while (used >= expected_size) {
            uint32_t writer_id;
            uint32_t sequence;
            uint32_t magic;
            uint32_t checksum;
            bool valid = false;

            memcpy(&magic, staging, sizeof(magic));
            memcpy(&writer_id, staging + 4, sizeof(writer_id));
            memcpy(&sequence, staging + 8, sizeof(sequence));
            memcpy(&checksum, staging + 12, sizeof(checksum));

            if (record_size == 32) {
                struct packet32 p;

                memcpy(&p, staging, sizeof(p));

                valid = p.magic == PKT_MAGIC &&
                        p.writer < NUM_WRITERS &&
                        p.sequence < (uint32_t)count &&
                        p.checksum == checksum32(&p);
            } else {
                struct packet64 p;

                memcpy(&p, staging, sizeof(p));

                valid = p.magic == PKT_MAGIC &&
                        p.writer < NUM_WRITERS &&
                        p.sequence < (uint32_t)count &&
                        p.checksum == checksum64(&p);
            }

            (void)magic;
            (void)checksum;

            if (!valid)
                goto cleanup_threads;

            if (seen[(size_t)writer_id * (size_t)count +
                     (size_t)sequence])
                goto cleanup_threads;

            seen[(size_t)writer_id * (size_t)count +
                 (size_t)sequence] = 1;

            records_seen++;

            used -= expected_size;
            memmove(staging, staging + expected_size, used);
        }
    }

    /*
     * Drain until all writer threads have completed. This avoids
     * leaving a writer blocked on a full ring buffer.
     */
    while (records_seen < total_records) {
        unsigned char chunk[512];
        ssize_t n = read(reader, chunk, sizeof(chunk));

        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }

        if (n == 0)
            break;

        if (used + (size_t)n > sizeof(staging))
            break;

        memcpy(staging + used, chunk, (size_t)n);
        used += (size_t)n;

        while (used >= expected_size) {
            uint32_t writer_id, sequence;
            bool valid = false;

            if (record_size == 32) {
                struct packet32 p;

                memcpy(&p, staging, sizeof(p));

                writer_id = p.writer;
                sequence = p.sequence;

                valid = p.magic == PKT_MAGIC &&
                        writer_id < NUM_WRITERS &&
                        sequence < (uint32_t)count &&
                        p.checksum == checksum32(&p);
            } else {
                struct packet64 p;

                memcpy(&p, staging, sizeof(p));

                writer_id = p.writer;
                sequence = p.sequence;

                valid = p.magic == PKT_MAGIC &&
                        writer_id < NUM_WRITERS &&
                        sequence < (uint32_t)count &&
                        p.checksum == checksum64(&p);
            }

            if (!valid)
                break;

            if (seen[(size_t)writer_id * (size_t)count +
                     (size_t)sequence])
                break;

            seen[(size_t)writer_id * (size_t)count +
                 (size_t)sequence] = 1;

            records_seen++;

            used -= expected_size;
            memmove(staging, staging + expected_size, used);
        }
    }

    result = 0;

cleanup_threads:
    /*
     * Keep draining while writers finish if the expected count
     * has not been reached. A writer must not remain blocked
     * because the test stopped reading too early.
     */
    while (created > 0) {
        bool all_done = true;

        for (i = 0; i < created; i++) {
            if (args[i].error)
                all_done = false;
        }

        if (all_done && records_seen >= total_records)
            break;

        if (records_seen >= total_records)
            break;

        {
            unsigned char discard[512];
            ssize_t n = read(reader, discard, sizeof(discard));

            if (n < 0 && errno == EINTR)
                continue;

            if (n <= 0)
                break;

            /*
             * The main validation loop normally consumes all
             * expected data. This path is cleanup-only.
             */
        }

        /*
         * Avoid an infinite cleanup loop if writers have exited
         * but the expected count cannot be reached.
         */
        if (now_ms() > 0)
            break;
    }

    for (i = 0; i < created; i++) {
        pthread_join(threads[i], NULL);
        close(fds[i]);

        if (args[i].error)
            result = -1;
    }

    close(reader);

    if (records_seen != total_records)
        result = -1;

    free(seen);
    return result;

cleanup_open:
    for (i = 0; i < NUM_WRITERS; i++) {
        if (i < NUM_WRITERS && fds[i] >= 0)
            close(fds[i]);
    }

    free(seen);
    return -1;
}

/* --------------------------------------------------------- */
/* TC-14: Concurrent writers, 32-byte records                 */
/* --------------------------------------------------------- */

static int tc14_stress_4w4r(void)
{
    int count = g_quick ? 100 : 1000;

    if (g_skip_stress)
        SKIP("Stress tests disabled");

    if (g_capacity < sizeof(struct packet32))
        SKIP("Capacity smaller than 32-byte record");

    if (run_record_stress(32, count) < 0)
        FAIL("Concurrent 32-byte record stress failed");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-15: sbpipe1 mixed transfer sizes                        */
/* --------------------------------------------------------- */

static int tc15_sbpipe1_mixed_sizes(void)
{
    int fd;
    unsigned char input[257];
    unsigned char output[257];
    size_t i;

    if (g_capacity < sizeof(input))
        SKIP("Capacity smaller than 257 bytes");

    fd = open(DEV1, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open sbpipe1");

    drain_device(DEV1);

    for (i = 0; i < sizeof(input); i++)
        input[i] = (unsigned char)(i * 13U);

    if (write_all(fd, input, 64) < 0 ||
        write_all(fd, input + 64, 63) < 0 ||
        write_all(fd, input + 127, 1) < 0 ||
        write_all(fd, input + 128, 64) < 0 ||
        write_all(fd, input + 192, 65) < 0) {
        close(fd);
        FAIL("Mixed-size writes failed");
    }

    if (read_exact(fd, output, sizeof(output)) < 0) {
        close(fd);
        FAIL("Mixed-size reads failed");
    }

    close(fd);

    if (memcmp(input, output, sizeof(input)) != 0)
        FAIL("Mixed-size transfer corrupted data");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-16: Kernel log inspection                               */
/* --------------------------------------------------------- */

static int tc16_kernel_log(void)
{
    char line[4096];
    bool error_found = false;
    ssize_t n;

    if (g_kmsg_fd < 0)
        SKIP("Cannot monitor /dev/kmsg; check permissions");

    /*
     * /dev/kmsg was opened at program startup. Nonblocking reads
     * here inspect messages generated after that open, rather
     * than scanning the entire historical kernel log.
     */
    for (;;) {
        n = read(g_kmsg_fd, line, sizeof(line) - 1);

        if (n < 0) {
            if (errno == EINTR)
                continue;

            if (errno == EAGAIN)
                break;

            FAIL("Cannot read /dev/kmsg");
        }

        if (n == 0)
            break;

        line[n] = '\0';

        if (strstr(line, "BUG:") ||
            strstr(line, "Oops:") ||
            strstr(line, "WARNING:") ||
            strstr(line, "KASAN:") ||
            strstr(line, "use-after-free") ||
            strstr(line, "slab-out-of-bounds") ||
            strstr(line, "general protection fault") ||
            strstr(line, "possible circular locking") ||
            strstr(line, "sleeping function called from invalid")) {
            printf("  [KERNEL] %s\n", line);
            error_found = true;
        }
    }

    if (error_found)
        FAIL("New kernel warning or error detected");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-17: Zero-length read and write                          */
/* --------------------------------------------------------- */

static int tc17_zero_length(void)
{
    int fd;
    ssize_t r, w;

    fd = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    r = read(fd, NULL, 0);
    w = write(fd, NULL, 0);

    close(fd);

    if (r != 0 || w != 0)
        FAIL("Zero-length operation did not return zero");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-18: Atomic write boundaries                             */
/* --------------------------------------------------------- */

static int tc18_atomic_boundaries(void)
{
    int fd;
    unsigned char input[65];
    unsigned char output[65];
    ssize_t n;

    if (g_capacity < 65)
        SKIP("Capacity smaller than 65 bytes");

    fd = open(DEV0, O_RDWR | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    memset(input, 0xC3, sizeof(input));

    drain_device(DEV0);

    if (write(fd, input, 1) != 1) {
        close(fd);
        FAIL("1-byte write failed");
    }

    drain_device(DEV0);

    if (write(fd, input, 63) != 63) {
        close(fd);
        FAIL("63-byte write failed");
    }

    drain_device(DEV0);

    if (write(fd, input, 64) != 64) {
        close(fd);
        FAIL("64-byte write failed");
    }

    drain_device(DEV0);

    /*
     * A 65-byte write is larger than the atomic limit. With
     * sufficient free capacity, it should be accepted.
     */
    n = write(fd, input, 65);

    if (n != 65) {
        close(fd);
        FAIL("65-byte write did not accept available capacity");
    }

    if (read_exact(fd, output, 65) < 0) {
        close(fd);
        FAIL("Could not read back 65-byte transfer");
    }

    if (memcmp(input, output, 65) != 0) {
        close(fd);
        FAIL("65-byte transfer corrupted data");
    }

    /*
     * Check atomic all-or-nothing behavior:
     * leave only 63 bytes free, then attempt a 64-byte write.
     */
    drain_device(DEV0);

    {
        size_t fill = g_capacity - 63;
        unsigned char *filler = malloc(fill ? fill : 1);

        if (!filler) {
            close(fd);
            FAIL("malloc failed");
        }

        memset(filler, 0x11, fill);

        if (fill && write_all(fd, filler, fill) < 0) {
            free(filler);
            close(fd);
            FAIL("Could not prepare atomic boundary");
        }

        free(filler);
    }

    errno = 0;
    n = write(fd, input, 64);

    if (n != -1 || errno != EAGAIN) {
        close(fd);
        FAIL("64-byte atomic write partially succeeded with only 63 bytes free");
    }

    if (read_exact(fd, output, g_capacity - 63) < 0) {
        close(fd);
        FAIL("Could not verify buffer after failed atomic write");
    }

    close(fd);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-19: Write larger than capacity                          */
/* --------------------------------------------------------- */

static int tc19_write_larger_than_capacity(void)
{
    int fd;
    unsigned char *buffer;
    ssize_t n;

    fd = open(DEV0, O_WRONLY | O_NONBLOCK);
    if (fd < 0)
        FAIL("Cannot open device");

    drain_device(DEV0);

    buffer = malloc(g_capacity + 128);
    if (!buffer) {
        close(fd);
        FAIL("malloc failed");
    }

    memset(buffer, 0x7B, g_capacity + 128);

    n = write(fd, buffer, g_capacity + 128);

    free(buffer);
    close(fd);

    if (n != (ssize_t)g_capacity)
        FAIL("Oversized write did not return available capacity");

    drain_device(DEV0);
    PASS();
}

/* --------------------------------------------------------- */
/* TC-20: Multiple blocking readers                           */
/* --------------------------------------------------------- */

struct multi_reader_arg {
    int fd;
    size_t received;
    int error;
};

static void *multi_reader_thread(void *arg)
{
    struct multi_reader_arg *a = arg;
    unsigned char buffer[256];

    for (;;) {
        ssize_t n = read(a->fd, buffer, sizeof(buffer));

        if (n < 0) {
            if (errno == EINTR)
                continue;

            a->error = 1;
            break;
        }

        if (n == 0)
            break;

        a->received += (size_t)n;
    }

    return NULL;
}

static int tc20_multiple_blocking_readers(void)
{
    pthread_t threads[NUM_READERS];
    struct multi_reader_arg args[NUM_READERS];
    int fds[NUM_READERS];
    int writer;
    int created = 0;
    int i;
    size_t total = 32768;
    size_t received = 0;
    unsigned char buffer[64];

    if (g_capacity < sizeof(buffer))
        SKIP("Capacity smaller than 64 bytes");

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY);
    if (writer < 0)
        FAIL("Cannot open writer");

    for (i = 0; i < NUM_READERS; i++) {
        fds[i] = open(DEV0, O_RDONLY);

        if (fds[i] < 0)
            break;

        args[i].fd = fds[i];
        args[i].received = 0;
        args[i].error = 0;

        if (pthread_create(&threads[i], NULL,
                           multi_reader_thread, &args[i]) != 0) {
            close(fds[i]);
            break;
        }

        created++;
    }

    if (created != NUM_READERS) {
        close(writer);

        for (i = 0; i < created; i++) {
            pthread_join(threads[i], NULL);
            close(fds[i]);
        }

        FAIL("Could not create all reader threads");
    }

    memset(buffer, 0xD4, sizeof(buffer));

    for (size_t sent = 0; sent < total; sent += sizeof(buffer)) {
        if (write_all(writer, buffer, sizeof(buffer)) < 0) {
            close(writer);

            for (i = 0; i < created; i++) {
                pthread_join(threads[i], NULL);
                close(fds[i]);
            }

            FAIL("Writer failed");
        }
    }

    /*
     * Closing the only writer lets every reader finish with EOF.
     */
    close(writer);

    for (i = 0; i < created; i++) {
        pthread_join(threads[i], NULL);
        close(fds[i]);

        if (args[i].error)
            FAIL("Reader thread encountered an error");

        received += args[i].received;
    }

    if (received != total)
        FAIL("Aggregate reader byte count mismatch");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-21: Concurrent atomic 64-byte writers                   */
/* --------------------------------------------------------- */

static int tc21_concurrent_atomic_writers(void)
{
    int count = g_quick ? 100 : 500;

    if (g_skip_stress)
        SKIP("Stress tests disabled");

    if (g_capacity < sizeof(struct packet64))
        SKIP("Capacity smaller than 64-byte record");

    if (run_record_stress(64, count) < 0)
        FAIL("Concurrent atomic writer integrity test failed");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-22: Concurrent open/close stress                        */
/* --------------------------------------------------------- */

struct lifetime_arg {
    int iterations;
    int error;
};

static void *lifetime_worker(void *arg)
{
    struct lifetime_arg *a = arg;
    int i;

    for (i = 0; i < a->iterations; i++) {
        int fd = open(DEV0, O_RDONLY | O_NONBLOCK);

        if (fd < 0) {
            a->error = 1;
            return NULL;
        }

        if (close(fd) < 0) {
            a->error = 1;
            return NULL;
        }
    }

    return NULL;
}

static int tc22_open_close_stress(void)
{
    pthread_t threads[8];
    struct lifetime_arg args[8];
    int created = 0;
    int i;
    int iterations = g_quick ? 100 : 500;

    if (g_skip_stress)
        SKIP("Stress tests disabled");

    for (i = 0; i < 8; i++) {
        args[i].iterations = iterations;
        args[i].error = 0;

        if (pthread_create(&threads[i], NULL,
                           lifetime_worker, &args[i]) != 0)
            break;

        created++;
    }

    for (i = 0; i < created; i++)
        pthread_join(threads[i], NULL);

    if (created != 8)
        FAIL("Could not create all lifetime threads");

    for (i = 0; i < 8; i++) {
        if (args[i].error)
            FAIL("Concurrent open/close failed");
    }

    PASS();
}

/* --------------------------------------------------------- */
/* TC-23: dup() writer descriptor lifetime                    */
/* --------------------------------------------------------- */

static int tc23_dup_writer_lifetime(void)
{
    int writer, duplicate, reader;
    char c;
    ssize_t n;

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY);
    reader = open(DEV0, O_RDONLY | O_NONBLOCK);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    duplicate = dup(writer);

    if (duplicate < 0) {
        close(writer);
        close(reader);
        FAIL("dup failed");
    }

    close(writer);
    sleep_ms(50);

    errno = 0;
    n = read(reader, &c, 1);

    if (n != -1 || errno != EAGAIN) {
        close(duplicate);
        close(reader);
        FAIL("EOF occurred before last duplicate closed");
    }

    close(duplicate);
    sleep_ms(50);

    n = read(reader, &c, 1);

    close(reader);

    if (n != 0)
        FAIL("EOF was not reported after last writer closed");

    PASS();
}

/* --------------------------------------------------------- */
/* TC-24: poll(POLLOUT) wakeup                                */
/* --------------------------------------------------------- */

struct poll_thread_arg {
    int fd;
    int result;
    short revents;
};

static void *poll_writer_thread(void *arg)
{
    struct poll_thread_arg *a = arg;
    struct pollfd pfd;

    pfd.fd = a->fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;

    a->result = poll(&pfd, 1, 3000);
    a->revents = pfd.revents;

    return NULL;
}

static int tc24_pollout_wakeup(void)
{
    pthread_t thread;
    struct poll_thread_arg arg;
    int writer, reader;
    unsigned char *buffer;
    char c;

    if (g_capacity < 2)
        SKIP("Capacity too small");

    drain_device(DEV0);

    writer = open(DEV0, O_WRONLY | O_NONBLOCK);
    reader = open(DEV0, O_RDONLY | O_NONBLOCK);

    if (writer < 0 || reader < 0)
        FAIL("Cannot open device");

    buffer = malloc(g_capacity);
    if (!buffer) {
        close(writer);
        close(reader);
        FAIL("malloc failed");
    }

    memset(buffer, 0xEF, g_capacity);

    if (write_all(writer, buffer, g_capacity) < 0) {
        free(buffer);
        close(writer);
        close(reader);
        FAIL("Cannot fill buffer");
    }

    free(buffer);

    arg.fd = writer;
    arg.result = -1;
    arg.revents = 0;

    if (pthread_create(&thread, NULL,
                       poll_writer_thread, &arg) != 0) {
        close(writer);
        close(reader);
        FAIL("Cannot create poll thread");
    }

    sleep_ms(150);

    if (read(reader, &c, 1) != 1) {
        pthread_join(thread, NULL);
        close(writer);
        close(reader);
        FAIL("Cannot free one byte");
    }

    pthread_join(thread, NULL);

    close(writer);
    close(reader);

    if (arg.result <= 0)
        FAIL("poll() did not wake");

    if (!(arg.revents & POLLOUT))
        FAIL("POLLOUT was not reported after space became available");

    drain_device(DEV0);
    PASS();
}

/* --------------------------------------------------------- */
/* Main                                                       */
/* --------------------------------------------------------- */

static void print_usage(const char *program)
{
    printf("Usage: %s [options]\n", program);
    printf("  --quick          Reduce stress iterations\n");
    printf("  --skip-stress    Skip stress tests\n");
    printf("  --only TC-XX     Run one test case\n");
    printf("  --help           Show this help\n");
}

int main(int argc, char **argv)
{
    int i;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--quick") == 0) {
            g_quick = true;
        } else if (strcmp(argv[i], "--skip-stress") == 0) {
            g_skip_stress = true;
        } else if (strcmp(argv[i], "--only") == 0) {
            if (i + 1 >= argc) {
                print_usage(argv[0]);
                return EXIT_FAILURE;
            }

            g_only = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0) {
            print_usage(argv[0]);
            return EXIT_SUCCESS;
        } else {
            print_usage(argv[0]);
            return EXIT_FAILURE;
        }
    }

    if (read_capacity(&g_capacity) < 0)
        g_capacity = DEFAULT_CAPACITY;

    /*
     * Open /dev/kmsg before tests begin. TC-16 then reads only
     * messages generated after this monitoring descriptor opened.
     */
    g_kmsg_fd = open("/dev/kmsg", O_RDONLY | O_NONBLOCK);

    printf("====================================================\n");
    printf("          SBPIPE CHARACTER DRIVER TEST SUITE\n");
    printf("====================================================\n");
    printf("Device 0 : %s\n", DEV0);
    printf("Device 1 : %s\n", DEV1);
    printf("Capacity : %zu bytes\n", g_capacity);
    printf("Mode     : %s\n", g_quick ? "Quick" : "Normal");
    printf("Stress   : %s\n",
           g_skip_stress ? "Disabled" : "Enabled");
    printf("====================================================\n");

    run_test("TC-01", tc01_devices_and_isolation);
    run_test("TC-02", tc02_stream_espipe);
    run_test("TC-03", tc03_fifo_and_wraparound);
    run_test("TC-04", tc04_blocking_read_wakeup);
    run_test("TC-05", tc05_read_eof_no_writers);
    run_test("TC-06", tc06_write_max_possible);
    run_test("TC-07", tc07_blocking_write_wakeup);
    run_test("TC-08", tc08_atomic_64);
    run_test("TC-09", tc09_nonblock_eagain);
    run_test("TC-10", tc10_signal_interrupt);
    run_test("TC-11", tc11_efault_buffer_preserved);
    run_test("TC-12", tc12_poll_states);
    run_test("TC-13", tc13_module_reference_count);
    run_test("TC-14", tc14_stress_4w4r);
    run_test("TC-15", tc15_sbpipe1_mixed_sizes);
    run_test("TC-16", tc16_kernel_log);
    run_test("TC-17", tc17_zero_length);
    run_test("TC-18", tc18_atomic_boundaries);
    run_test("TC-19", tc19_write_larger_than_capacity);
    run_test("TC-20", tc20_multiple_blocking_readers);
    run_test("TC-21", tc21_concurrent_atomic_writers);
    run_test("TC-22", tc22_open_close_stress);
    run_test("TC-23", tc23_dup_writer_lifetime);
    run_test("TC-24", tc24_pollout_wakeup);

    if (g_kmsg_fd >= 0)
        close(g_kmsg_fd);

    printf("\n====================================================\n");
    printf("                   TEST SUMMARY\n");
    printf("====================================================\n");
    printf("PASSED  : %d\n", g_passed);
    printf("FAILED  : %d\n", g_failed);
    printf("SKIPPED : %d\n", g_skipped);
    printf("TOTAL   : %d\n", g_passed + g_failed + g_skipped);
    printf("====================================================\n");

    return g_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
