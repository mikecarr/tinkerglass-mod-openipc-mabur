#include "stream.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "ring.h"

enum { HELLO = 1, IQ_FRAME = 3, STAT = 4, SET_GAIN = 6, BYE = 10, QUIET = 18 };
enum { NO_SAMPLES = 1, NO_LOG = 2 };

typedef struct __attribute__((packed)) { uint32_t magic; uint16_t type, flags; uint32_t length; } message;
typedef struct { uint32_t version, mode, rate, format, mhz; int32_t gain; } info;
typedef struct { uint64_t frames, samples, bytes, radio_lost, dropped; uint32_t power[4]; int32_t gain; uint32_t peak; } radio_state;

static double earliest; /* when sample 0 would have arrived, by the sample that took least time */

double stream_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

double stream_delay(int64_t end)
{
    double e;
    __atomic_load(&earliest, &e, __ATOMIC_RELAXED);
    return stream_now() - e - end / 20e6;
}

long stream_free_megabytes(void)
{
    char line[128];
    long kb = -1024;
    const char *path = getenv("LIVEVIDEO_MEMINFO");
    FILE *f = fopen(path ? path : "/proc/meminfo", "r");
    while (f && fgets(line, sizeof line, f) && sscanf(line, "MemAvailable: %ld", &kb) != 1)
        ;
    if (f)
        fclose(f);
    return kb / 1024;
}

/* 1, 0 when told to stop, or -1 with a message */
static int receive(const stream_plan *plan, int s, void *data, size_t bytes, double until)
{
    for (size_t got = 0; got < bytes;) {
        if (*plan->stopped || stream_now() > until || (plan->tick && plan->tick(plan->context)))
            return 0;
        ssize_t n = recv(s, (char *)data + got, bytes - got, 0);
        if (n == 0)
            return fprintf(stderr, "OpenOFDM closed the connection\n"), -1;
        if (n < 0 && errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK)
            return perror("receiving"), -1;
        got += n > 0 ? n : 0;
    }
    return 1;
}

static int tell(int s, int type, const void *data, int bytes)
{
    struct __attribute__((packed)) { message m; uint8_t data[8]; } packet = {{0x51494754, type, 0, bytes}, {0}};
    if (bytes)
        memcpy(packet.data, data, bytes);
    return send(s, &packet, sizeof packet.m + bytes, 0) == (ssize_t)sizeof packet.m + bytes ? 0 : -1;
}

double stream_cpu_seconds(void)
{
    struct rusage u;
    getrusage(RUSAGE_SELF, &u);
    return u.ru_utime.tv_sec + u.ru_stime.tv_sec + 1e-6 * (u.ru_utime.tv_usec + u.ru_stime.tv_usec);
}

double stream_cores_busy(void)
{
    static double busy_before, at;
    double v[8] = {0}, busy, result, t = stream_now();
    FILE *f = fopen("/proc/stat", "r");
    int n = f ? fscanf(f, "cpu %lf %lf %lf %lf %lf %lf %lf %lf", v, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, v + 7) : 0;
    if (f)
        fclose(f);
    if (n < 8)
        return -1;
    busy = (v[0] + v[1] + v[2] + v[5] + v[6] + v[7]) / sysconf(_SC_CLK_TCK);
    result = at ? (busy - busy_before) / (t - at) : -1;
    busy_before = busy, at = t;
    return result;
}

/* Which programs use the processor: looked at twice only, as reading all of /proc takes a while. */
typedef struct { int pid; char name[32]; double ticks; } program;
typedef struct { double at; int count; program list[1024]; } programs; /* [0]: interrupts */

static programs *look_at_programs(void)
{
    const char *root = getenv("LIVEVIDEO_PROC"); /* for tests */
    char path[600], line[1024];
    root = root ? root : "/proc";
    DIR *d = opendir(root);
    programs *p = d ? calloc(1, sizeof *p) : NULL;
    if (p) {
        p->at = stream_now(), p->count = 1;
        strcpy(p->list[0].name, "interrupts");
        for (struct dirent *e; p->count < 1024 && (e = readdir(d));) {
            int all = !strcmp(e->d_name, "stat");
            if (!all && !atoi(e->d_name))
                continue;
            snprintf(path, sizeof path, all ? "%s/%s" : "%s/%s/stat", root, e->d_name);
            FILE *f = fopen(path, "r");
            char *got = f ? fgets(line, sizeof line, f) : NULL, *open, *close;
            double a, b;
            if (f)
                fclose(f);
            if (!got)
                continue;
            if (all) {
                if (sscanf(line, "cpu %*f %*f %*f %*f %*f %lf %lf", &a, &b) == 2)
                    p->list[0].ticks = a + b;
            } else if ((open = strchr(line, '(')) && (close = strrchr(line, ')')) && close > open && /* a name may hold anything */
                       sscanf(close + 1, " %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %lf %lf", &a, &b) == 2) {
                program *q = &p->list[p->count++];
                q->pid = atoi(e->d_name), q->ticks = a + b;
                snprintf(q->name, sizeof q->name, "%.*s", (int)(close - open - 1), open + 1);
            }
        }
    }
    if (d)
        closedir(d);
    return p;
}

static int busier(const void *a, const void *b)
{
    double x = ((const program *)a)->ticks, y = ((const program *)b)->ticks;
    return (x < y) - (x > y);
}

/* Prints the cores each of the busiest has used since `before`. Frees that. */
void stream_tell_busiest(void *looked)
{
    programs *before = looked, *p = before ? look_at_programs() : NULL;
    if (p) {
        double each = 1 / ((p->at - before->at) * sysconf(_SC_CLK_TCK));
        for (int i = 0; i < p->count; i++)
            for (int j = 0; j < before->count; j++)
                if (p->list[i].pid == before->list[j].pid) {
                    p->list[i].ticks -= before->list[j].ticks;
                    break;
                }
        qsort(p->list, p->count, sizeof *p->list, busier);
        for (int i = 0; i < 12 && i < p->count && p->list[i].ticks * each >= 0.01; i++)
            printf("%s%s %.2f", i ? ", " : "busiest: ", p->list[i].name, p->list[i].ticks * each);
        printf("\n");
    }
    free(p), free(before);
}

static int connect_to(const stream_plan *plan)
{
    struct sockaddr_in to = {.sin_family = AF_INET, .sin_port = htons(plan->port), .sin_addr = {htonl(INADDR_LOOPBACK)}};
    struct timeval wait = {.tv_usec = 200000};
    int size = 1 << 20;
    for (double until = stream_now() + plan->connect_seconds;;) {
        int s = socket(AF_INET, SOCK_STREAM, 0);
        setsockopt(s, SOL_SOCKET, SO_RCVBUF, &size, sizeof size);
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
        if (s >= 0 && !connect(s, (struct sockaddr *)&to, sizeof to))
            return s;
        int error = errno;
        if (s >= 0)
            close(s);
        if (*plan->stopped || stream_now() > until || (plan->tick && plan->tick(plan->context))) {
            fprintf(stderr, "no connection to OpenOFDM (%s). Is its IQ stream page open?\n", strerror(error));
            return -1;
        }
        usleep(100000);
    }
}

/* The ring of the radio program, or NULL: it has none, or is not ours */
static ring_head *open_ring(size_t *bytes)
{
    const char *number = getenv("LIVEVIDEO_RING");
    struct stat st;
    if (!number || fstat(atoi(number), &st) || st.st_size <= RING_HEAD)
        return NULL;
    *bytes = st.st_size;
    ring_head *h = mmap(NULL, *bytes, PROT_READ, MAP_SHARED, atoi(number), 0);
    if (h == MAP_FAILED)
        return NULL;
    if (__atomic_load_n(&h->magic, __ATOMIC_ACQUIRE) == RING_MAGIC && h->places && h->size > 4 + sizeof(frame_header) &&
        h->size <= 4 + sizeof(frame_header) + FRAME_BYTES && RING_HEAD + (uint64_t)h->size * h->places <= *bytes)
        return h;
    munmap(h, *bytes);
    return NULL;
}

/* What is there from the first samples on */
typedef struct {
    const stream_plan *plan;
    pool *pool;
    int rate, known, looking;
    double begin, until, cpu, line, line_cpu, heard;
    pool_stats stats;
    pthread_t looker;
} run;

static void *look(void *unused) { return (void)unused, look_at_programs(); }
void *stream_look_at_programs(void) { return look_at_programs(); }

/* Before a frame's samples are taken: whether we can read it. The first one starts everything. */
static int can_take(run *x, const frame_header *h, int bytes)
{
    if (h->magic != FRAME_MAGIC || !frame_rate(h) || frame_bytes(h) > bytes || (x->rate && frame_rate(h) != x->rate))
        return fprintf(stderr, "cannot read samples of format %d\n", h->format & 15), 0;
    if (x->pool)
        return 1;
    x->rate = frame_rate(h);
    if (!(x->pool = pool_new(x->plan->offset_hz, x->rate, x->plan->threads, x->plan->on_packet, x->plan->context)))
        return fprintf(stderr, "out of memory\n"), 0;
    printf("format %d, %.2f MS/s, a finder and %d decoders\n", h->format & 15, x->rate / 1e6, x->plan->threads);
    x->begin = x->line = stream_now(), x->until = x->begin + x->plan->seconds, x->cpu = x->line_cpu = stream_cpu_seconds();
    x->looking = !pthread_create(&x->looker, NULL, look, NULL); /* it takes long, and more samples are coming */
    return 1;
}

static void taken(run *x, const frame_header *h)
{
    pool_frame(x->pool, h);
    x->heard = stream_now();
    x->stats = pool_get_stats(x->pool);
    double zero = x->heard - (double)(x->stats.samples + x->stats.radio_lost + x->stats.dropped) / x->rate;
    if (!x->known || zero < earliest)
        __atomic_store(&earliest, &zero, __ATOMIC_RELAXED), x->known = 1;
}

/* Takes what is new in the ring. `next` is the next frame to read. */
static int take_from_ring(run *x, const ring_head *ring, uint32_t *next)
{
    uint32_t written;
    while (*next != (written = __atomic_load_n(&ring->written, __ATOMIC_ACQUIRE))) {
        if (written - *next >= ring->places - 1) /* overtaken: the pool sees the gap by the frames' numbers */
            *next = written - ring->places / 2;
        const uint8_t *place = (const uint8_t *)ring + RING_HEAD + (size_t)(*next % ring->places) * ring->size;
        uint32_t length;
        frame_header h;
        memcpy(&length, place, 4), memcpy(&h, place + 4, sizeof h);
        int torn = length < sizeof h || length > ring->size - 4;
        if (!torn && h.magic == FRAME_MAGIC && frame_bytes(&h) <= (int)(length - sizeof h)) {
            if (!can_take(x, &h, length - sizeof h))
                return -1;
            memcpy(pool_room(x->pool), place + 4 + sizeof h, frame_bytes(&h));
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        torn |= __atomic_load_n(&ring->written, __ATOMIC_RELAXED) - *next >= ring->places - 1; /* 1: a frame may show before its number does */
        ++*next;
        if (torn)
            continue;
        if (!can_take(x, &h, length - sizeof h))
            return -1;
        taken(x, &h);
    }
    return 1;
}

int stream_run(const stream_plan *plan, stream_result *result)
{
    *result = (stream_result){0};
    int s = connect_to(plan);
    if (s < 0)
        return -1;
    size_t ring_bytes = 0;
    ring_head *ring = open_ring(&ring_bytes);
    uint32_t next = ring ? __atomic_load_n(&ring->written, __ATOMIC_ACQUIRE) : 0;
    int32_t set_gain[2] = {plan->gain, 0}, quiet = ring ? NO_LOG | NO_SAMPLES : NO_LOG;
    int failed = plan->gain != STREAM_KEEP_GAIN && tell(s, SET_GAIN, set_gain, 8);
    radio_state last_stat = {0};
    run x = {.plan = plan, .until = stream_now() + 8, .heard = stream_now()};
    double most = 0;
    int64_t line_samples = 0;
    int r = 1, first = 1;
    stream_cores_busy();
    while (!failed) {
        message m;
        uint8_t small[4096];
        struct pollfd wait = {.fd = s, .events = POLLIN};
        if (ring && (r = take_from_ring(&x, ring, &next)) <= 0)
            break;
        if (ring && poll(&wait, 1, 2) <= 0) { /* some 3 frames */
            if (*plan->stopped || stream_now() > x.until || (plan->tick && plan->tick(plan->context))) {
                r = 0;
                break;
            }
        } else if ((r = receive(plan, s, &m, sizeof m, x.until)) <= 0) {
            break;
        } else if (m.magic != 0x51494754 || m.length > FRAME_BYTES + sizeof(frame_header)) {
            fprintf(stderr, "unexpected data from OpenOFDM\n"), r = -1;
            break;
        } else if (m.type == IQ_FRAME && m.length >= sizeof(frame_header) && !first) {
            frame_header h;
            if ((r = receive(plan, s, &h, sizeof h, x.until)) <= 0)
                break;
            if (!can_take(&x, &h, m.length - sizeof h)) {
                r = -1;
                break;
            }
            if ((r = receive(plan, s, pool_room(x.pool), m.length - sizeof h, x.until)) <= 0)
                break;
            taken(&x, &h);
        } else {
            if (m.type == IQ_FRAME) /* OpenOFDM sends the first one without having filled it in */
                first = 0;
            for (uint32_t left = m.length; left && r > 0;) {
                uint32_t n = left < sizeof small ? left : sizeof small;
                if ((r = receive(plan, s, small, n, x.until)) <= 0)
                    break;
                left -= n;
                if (m.type == HELLO && m.length >= sizeof(info) && n == m.length) {
                    info i;
                    memcpy(&i, small, sizeof i);
                    printf("%u MHz, mode %u, gain %d dB%s\n", i.mhz, i.mode, i.gain, ring ? ", shared memory" : "");
                    failed = tell(s, QUIET, &quiet, 4);
                } else if (m.type == STAT && m.length >= sizeof(radio_state) && n == m.length) {
                    memcpy(&last_stat, small, sizeof last_stat);
                }
            }
            if (r <= 0)
                break;
        }
        double t = stream_now();
        if (x.pool && t - x.heard > 3) {
            fprintf(stderr, "no samples for 3 s\n"), r = -1;
            break;
        }
        if (x.pool && t - x.line >= 1) {
            pool_stats ps = pool_get_stats(x.pool);
            double all = stream_cores_busy(), used = stream_cpu_seconds();
            most = all > most ? all : most;
            if (plan->each_second) {
                stream_status now = {t - x.begin, (ps.samples - line_samples) / (t - x.line), ps, (used - x.line_cpu) / (t - x.line), all,
                                     last_stat.gain, last_stat.peak};
                plan->each_second(plan->context, &now);
            }
            x.line = t, x.line_cpu = used, line_samples = ps.samples;
        }
    }
    double took = stream_now() - x.begin, used = stream_cpu_seconds() - x.cpu;
    tell(s, BYE, NULL, 0);
    close(s);
    if (x.looking) {
        void *before = NULL;
        pthread_join(x.looker, &before);
        stream_tell_busiest(before);
    }
    if (ring)
        munmap(ring, ring_bytes);
    if (failed)
        fprintf(stderr, "could not ask OpenOFDM for samples\n");
    else if (r == 0 && !x.pool)
        fprintf(stderr, "OpenOFDM sent no samples\n");
    if (x.pool) {
        pool_stats ps = pool_get_stats(x.pool);
        *result = (stream_result){1, took, used / took, most, ps, pool_finish(x.pool)};
    }
    return failed || r < 0 || !x.pool ? -1 : 0;
}
