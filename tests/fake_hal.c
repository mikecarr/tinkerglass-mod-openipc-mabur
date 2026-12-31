/* Stand-in for DJI's libduml_hal.so and libduml_vcodec.so. Writes what is called to $FAKE_LOG, and the pictures decoded to
 * $FAKE_VIDEO. $FAKE_BUSY: seconds during which the plane is taken. $FAKE_PTS: the times too. $FAKE_STALL: the decoder stops after so many pictures. */
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EXPORT __attribute__((visibility("default")))
#define AT(type, p, o) (*(type *)((char *)(p) + (o)))
typedef int (*done_callback)(void *, void *);
typedef struct __attribute__((packed)) { uint32_t codec, one; done_callback empty, start, full; void *error, *user[4]; } open_config;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static open_config codec;
static void *frames[64], *shown;
static int frame_count, decoded;
static int (*popped)(void *, int8_t, void *, void *);
static void *popped_user;
static double began;

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + 1e-9 * t.tv_nsec; }
static double setting(const char *name) { const char *s = getenv(name); return s ? atof(s) : 0; }
static void say(const char *format, ...)
{
    FILE *f = fopen(getenv("FAKE_LOG"), "a");
    va_list a;
    va_start(a, format), vfprintf(f, format, a), va_end(a);
    fputc('\n', f), fclose(f);
}

EXPORT int duss_hal_initialize(void *devices) { (void)devices; began = now(); say("initialize"); return 0; }
EXPORT int duss_hal_attach_vdec(void) { return 0; }
EXPORT int duss_hal_detach_vdec(void) { return 0; }
EXPORT int duss_hal_attach_ion_mem(void) { return 0; }
EXPORT int duss_hal_detach_ion_mem(void) { return 0; }
EXPORT int duss_hal_attach_disp(void) { return 0; }
EXPORT int duss_hal_detach_disp(void) { return 0; }
EXPORT int duss_hal_device_open(const char *name, void *config, void **h)
{
    say("open %s", name);
    if (!strcmp(name, "/dev/vdec0"))
        codec = *(open_config *)config;
    *h = strdup(name);
    return 0;
}
EXPORT int duss_hal_device_start(void *h, void *config) { (void)config; say("start %s", (char *)h); return 0; }
EXPORT int duss_hal_device_stop(void *h, void *config) { (void)config; say("stop %s", (char *)h); return 0; }
EXPORT int duss_hal_device_close(void *h) { say("close %s", (char *)h); return 0; }
EXPORT int duss_hal_mem_alloc(void *ion, void **m, uint32_t size, uint32_t a, uint32_t b, uint32_t c)
{
    (void)ion, (void)a, (void)b, (void)c;
    say("memory %u", size);
    return !(*m = calloc(1, size));
}
EXPORT int duss_hal_mem_map(void *m, void **p) { *p = m; return 0; }
EXPORT int duss_hal_mem_sync(void *m, uint32_t direction) { (void)m, (void)direction; return 0; }
EXPORT int duss_hal_mem_free(void *m) { free(m); return 0; }
EXPORT int duss_hal_display_open(void *d, void **h, uint8_t which) { (void)d; say("display %d", which); *h = &codec; return 0; }
EXPORT int duss_hal_display_close(void *d, void **h) { (void)d, (void)h; say("display closed"); return 0; }
EXPORT int duss_hal_display_aquire_plane(void *d, uint8_t mode, int8_t *plane)
{
    (void)d;
    if (now() - began < setting("FAKE_BUSY"))
        return -1;
    say("plane %d mode %d", *plane, mode);
    return 0;
}
EXPORT int duss_hal_display_release_plane(void *d, int8_t plane) { (void)d; say("release %d", plane); return 0; }
EXPORT int duss_hal_display_plane_blending_set(void *d, int8_t plane, void *b)
{
    (void)d;
    say("blending %d enable %d alpha %u", plane, *(uint8_t *)b, AT(uint32_t, b, 4));
    return 0;
}
EXPORT int duss_hal_display_register_frame_cycle_callback(void *d, int8_t plane, void *callback, void *user)
{
    (void)d, (void)plane;
    popped = (int (*)(void *, int8_t, void *, void *))callback, popped_user = user;
    return 0;
}
EXPORT int duss_hal_display_push_frame(void *d, int8_t plane, void *frame)
{
    (void)d;
    usleep(setting("FAKE_SLOW") * 1000);
    void *before = shown;
    shown = frame;
    if (before)
        popped(NULL, plane, before, popped_user);
    return 0;
}
EXPORT int duss_hal_vdec_decstrm(void *h, void **request)
{
    (void)h;
    pthread_mutex_lock(&mutex);
    if (request[0]) {
        frames[frame_count++] = request[0];
        pthread_mutex_unlock(&mutex);
        return 0;
    }
    void *stream = request[1];
    int stall = setting("FAKE_STALL");
    while (!frame_count) { /* all on their way to the screen: wait for one */
        pthread_mutex_unlock(&mutex);
        usleep(500);
        pthread_mutex_lock(&mutex);
    }
    void *frame = frame_count && !(stall && decoded >= stall) ? frames[--frame_count] : NULL;
    decoded += !!frame;
    pthread_mutex_unlock(&mutex);
    if (!frame)
        return 0; /* the stream buffer stays in use */
    FILE *f = fopen(getenv("FAKE_VIDEO"), "ab");
    fwrite(AT(void *, stream, 0x20), 1, AT(uint32_t, stream, 0x40), f), fclose(f);
    AT(uint32_t, frame, 0x50) = AT(uint32_t, frame, 0x6c) = 1;
    AT(uint64_t, frame, 0x30) = AT(uint64_t, stream, 0x1c0);
    if (getenv("FAKE_PTS"))
        say("pts %llu", (unsigned long long)AT(uint64_t, stream, 0x1c0));
    codec.empty(codec.user[0], stream);
    codec.full(codec.user[2], frame);
    return 0;
}
