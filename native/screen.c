/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Adapted from the Falcon mod for tinkerglass (falcon_video_hw.c, falcon_gui_lease.c, falcon_key.c), which has it from
 * tinkerglass-mod-pcdisplay, Copyright (c) 2026 Zuim. Offsets and the order of calls into DJI's libraries are theirs. */
#include "screen.h"

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "falcon_h265_sps.h"

enum { WIDTH = 1920, HEIGHT = 1080, STRIDE = 2048, PLANE = 4, ACQUIRE = 6, ALPHA = 255, KEY_BACK_CODE = 158 };
enum { FRAMES = 8, STREAMS = 8, STREAM_BYTES = 1 << 20, STALL_MS = 400, PLANE_WAIT_MS = 25000 };
enum { FRAME_BYTES_ALL = STRIDE * ((HEIGHT + 15) & ~15) * 3 / 2 + 4096 };

/* DJI's descriptors */
enum { S_SIZE = 0x1c8, S_MEMORY = 0x20, S_WIDTH = 0x30, S_HEIGHT = 0x34, S_BYTES = 0x40, S_PTS = 0x1c0 };
enum { F_SIZE = 0x330, F_MEMORY = 0x20, F_FORMAT = 0x28, F_PTS = 0x30, F_WIDTH = 0x38, F_HEIGHT = 0x3c, F_STRIDE = 0x40, F_LUMA_H = 0x4c,
       F_VALID_A = 0x50, F_UV_STRIDE = 0x5c, F_UV_AT = 0x60, F_UV_H = 0x68, F_VALID_B = 0x6c, F_PLANES = 0xb0, NV12 = 2 };
#define U32(p, o) (*(uint32_t *)((uint8_t *)(p) + (o)))
#define U64(p, o) (*(uint64_t *)((uint8_t *)(p) + (o)))
#define PTR(p, o) (*(void **)((uint8_t *)(p) + (o)))

typedef struct { const char *name; void *attach, *detach, *reserved; } device;
typedef struct __attribute__((packed)) { uint32_t codec, one; void *empty, *start, *full, *error, *user[4]; uint8_t pad[0x50 - 72]; } open_config;
typedef struct { void **frames, **streams; uint32_t frame_count, stream_count; } buffers;
typedef struct __attribute__((packed)) {
    uint64_t zero[2];
    buffers *pool;
    uint32_t scale[2], stride_align, flag;
    uint8_t no_reorder, pad[3];
    uint32_t last;
} start_config;
typedef struct __attribute__((packed)) {
    uint8_t enable, use_alpha, pre_blend, pad;
    uint32_t alpha;
    uint8_t alg, order, pad2[2];
    uint32_t pos;
    int32_t x, y;
} blending;

static struct {
    int (*initialize)(device *);
    int (*open)(const char *, void *, void **);
    int (*start)(void *, void *);
    int (*allocate)(void *, void **, uint32_t, uint32_t, uint32_t, uint32_t);
    int (*map)(void *, void **);
    int (*decode)(void *, void **);
    int (*display_open)(void *, void **, uint8_t);
    int (*acquire)(void *, uint8_t, int8_t *);
    int (*on_shown)(void *, int8_t, int (*)(void *, int8_t, void *, void *), void *);
    int (*show)(void *, int8_t, void *);
    int (*blend)(void *, int8_t, void *);
} hal;

static struct {
    pthread_mutex_t mutex;
    pthread_cond_t stream_free, frame_back;
    void *decoder, *display;
    void *streams[STREAMS], *stream_data[STREAMS], *frames[FRAMES];
    int stream_busy[STREAMS];
    void *back[FRAMES]; /* pictures to give to the decoder again */
    int back_count;
    void *held[FRAMES]; /* pictures the display has, oldest first */
    int held_count;
    buffers pool;
    screen_stats stats;
    int failed, lock, back_pressed;
    char lock_path[256], shown_path[256], busy_path[256];
} s = {.mutex = PTHREAD_MUTEX_INITIALIZER, .stream_free = PTHREAD_COND_INITIALIZER, .frame_back = PTHREAD_COND_INITIALIZER, .lock = -1};

static int fail(const char *what, int code)
{
    fprintf(stderr, "screen: %s", what);
    fprintf(stderr, code ? " (%d)\n" : "\n", code);
    return -1;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

int screen_size(const uint8_t *picture, int bytes, int *width, int *height)
{
    falcon_h265_sps_info_t i;
    if (bytes <= 0 || falcon_h265_find_and_parse_sps(picture, bytes, &i))
        return -1;
    *width = i.width, *height = i.height;
    return 0;
}

/* ---- DJI's menu, which tinkerglass hides as long as we hold a lock on a file ---- */

static int menu_hide(const volatile sig_atomic_t *stop)
{
    const char *root = getenv("TG_RUN_ROOT");
    root = root && *root ? root : "/data/tinkerglass/run";
    snprintf(s.lock_path, sizeof s.lock_path, "%s/display/gui_hide", root);
    snprintf(s.shown_path, sizeof s.shown_path, "%s/display/gui_hidden", root);
    snprintf(s.busy_path, sizeof s.busy_path, "%s/display/ui_busy", root);
    int fd = -1;
    for (int tries = 0; fd < 0; tries++) {
        if (tries == 10)
            return fail("cannot lock the screen", 0);
        if ((fd = open(s.lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0666)) < 0)
            return fail("tinkerglass is not running", errno);
        if (flock(fd, LOCK_EX | LOCK_NB)) {
            close(fd);
            return fail("another program has the screen", 0);
        }
        struct stat a, b; /* tinkerglass removes a file that nobody holds: is it still this one? */
        if (fstat(fd, &a) || stat(s.lock_path, &b) || a.st_ino != b.st_ino || a.st_dev != b.st_dev)
            close(fd), fd = -1;
    }
    char line[64], seen[24];
    memset(line, ' ', sizeof line);
    line[snprintf(line, sizeof line, "%d alpha=%d keys=%d", (int)getpid(), ALPHA, KEY_BACK_CODE)] = ' ';
    line[sizeof line - 1] = '\n';
    int written = !ftruncate(fd, 0) && pwrite(fd, line, sizeof line, 0) == sizeof line;
    for (int i = 0; written && i < 50 && !*stop; i++) {
        int f = open(s.shown_path, O_RDONLY | O_CLOEXEC);
        ssize_t n = f < 0 ? 0 : read(f, seen, sizeof seen);
        if (f >= 0)
            close(f);
        if (n == 10 && !memcmp(seen, "alpha=255\n", 10)) {
            __atomic_store_n(&s.lock, fd, __ATOMIC_RELEASE);
            return 0;
        }
        usleep(20000);
    }
    unlink(s.lock_path);
    close(fd);
    return fail("tinkerglass did not hide the menu", 0);
}

static void menu_show(void)
{
    int fd = __atomic_exchange_n(&s.lock, -1, __ATOMIC_ACQ_REL); /* once only: BACK can end us while another thread gives up */
    if (fd < 0)
        return;
    unlink(s.lock_path);
    close(fd);
}

/* ---- the BACK button ---- */

typedef struct { int64_t seconds, micros; uint16_t type, code; int32_t value; } key_event; /* Linux's, 64 bits */

static void *watch_keys(void *context)
{
    int fd = (int)(intptr_t)context, down = 0;
    struct pollfd p = {.fd = fd, .events = POLLIN};
    for (;;) {
        key_event e;
        if (poll(&p, 1, -1) < 0 && errno != EINTR)
            break;
        ssize_t n = read(fd, &e, sizeof e);
        if (n < 0 && (errno == EINTR || errno == EAGAIN))
            continue;
        if (n != sizeof e)
            break;
        if (e.type != 1 || e.code != KEY_BACK_CODE)
            continue;
        if (!access(s.busy_path, F_OK)) /* tinkerglass's own menu is open: the button is its */
            down = 0;
        else if (e.value == 1)
            down = 1;
        else if (e.value == 0 && down)
            __atomic_store_n(&s.back_pressed, 1, __ATOMIC_RELAXED);
    }
    return NULL;
}

/* ---- the video plane and the decoder ---- */

static int load(void)
{
    void *h = dlopen("libduml_hal.so", RTLD_NOW | RTLD_GLOBAL), *v = h ? dlopen("libduml_vcodec.so", RTLD_NOW | RTLD_GLOBAL) : NULL;
    if (!h || !v)
        return fprintf(stderr, "screen: %s\n", dlerror()), -1;
    const struct { void *to, *from; const char *name; } wanted[] = {
        {&hal.initialize, h, "duss_hal_initialize"},
        {&hal.open, h, "duss_hal_device_open"},
        {&hal.start, h, "duss_hal_device_start"},
        {&hal.allocate, h, "duss_hal_mem_alloc"},
        {&hal.map, h, "duss_hal_mem_map"},
        {&hal.decode, v, "duss_hal_vdec_decstrm"},
        {&hal.display_open, h, "duss_hal_display_open"},
        {&hal.acquire, h, "duss_hal_display_aquire_plane"},
        {&hal.on_shown, h, "duss_hal_display_register_frame_cycle_callback"},
        {&hal.show, h, "duss_hal_display_push_frame"},
        {&hal.blend, h, "duss_hal_display_plane_blending_set"},
    };
    for (unsigned i = 0; i < sizeof wanted / sizeof *wanted; i++)
        if (!(*(void **)wanted[i].to = dlsym(wanted[i].from, wanted[i].name)))
            return fail(wanted[i].name, 0);
    static device devices[4];
    devices[0] = (device){"/dev/vdec0", dlsym(v, "duss_hal_attach_vdec"), dlsym(v, "duss_hal_detach_vdec"), NULL};
    devices[1] = (device){"/dev/ion0", dlsym(h, "duss_hal_attach_ion_mem"), dlsym(h, "duss_hal_detach_ion_mem"), NULL};
    devices[2] = (device){"/dev/dji_display", dlsym(h, "duss_hal_attach_disp"), dlsym(h, "duss_hal_detach_disp"), NULL};
    for (int i = 0; i < 3; i++)
        if (!devices[i].attach || !devices[i].detach)
            return fail(devices[i].name, 0);
    int r = hal.initialize(devices);
    return r ? fail("duss_hal_initialize", r) : 0;
}

/* With the mutex held */
static void give_back(void *frame)
{
    s.back[s.back_count++] = frame;
    pthread_cond_signal(&s.frame_back);
}

/* The display is done with a picture, and so with all it got before: those it skipped are not mentioned. */
static int on_shown(void *instance, int8_t plane, void *frame, void *user)
{
    (void)instance, (void)plane, (void)user;
    pthread_mutex_lock(&s.mutex);
    int n = 0;
    while (n < s.held_count && s.held[n] != frame)
        n++;
    if (n < s.held_count) {
        for (int i = 0; i <= n; i++)
            give_back(s.held[i]);
        s.held_count -= n + 1;
        memmove(s.held, s.held + n + 1, s.held_count * sizeof *s.held);
    }
    pthread_mutex_unlock(&s.mutex);
    return 0;
}

static int on_empty(void *user, void *stream)
{
    (void)user;
    pthread_mutex_lock(&s.mutex);
    for (int i = 0; i < STREAMS; i++)
        if (s.streams[i] == stream)
            s.stream_busy[i] = 0;
    pthread_cond_signal(&s.stream_free);
    pthread_mutex_unlock(&s.mutex);
    return 0;
}

static int on_start(void *user, void *frame) { (void)user, (void)frame; return 0; }

static int on_error(void *user, void *what, uint32_t event)
{
    (void)user, (void)what;
    pthread_mutex_lock(&s.mutex);
    if (s.stats.errors++ < 20)
        fprintf(stderr, "screen: decoder event %u\n", event);
    pthread_mutex_unlock(&s.mutex);
    return 0;
}

static int on_picture(void *user, void *frame)
{
    (void)user;
    int64_t stride = U32(frame, F_STRIDE), uv = U32(frame, F_UV_AT);
    int filled = U32(frame, F_VALID_A) && U32(frame, F_VALID_B);
    int fits = U32(frame, F_FORMAT) == NV12 && U32(frame, F_PLANES) == 2 && U32(frame, F_WIDTH) == WIDTH && U32(frame, F_HEIGHT) == HEIGHT &&
               stride >= WIDTH && uv >= stride * HEIGHT && uv + stride * HEIGHT / 2 <= FRAME_BYTES_ALL;
    pthread_mutex_lock(&s.mutex);
    s.stats.decoded += filled;
    s.stats.errors += filled && !fits;
    int show = filled && fits && s.held_count < FRAMES;
    if (show)
        s.held[s.held_count++] = frame; /* before it is shown: on_shown may come at once */
    else
        give_back(frame);
    pthread_mutex_unlock(&s.mutex);
    if (!show)
        return 0;
    U64(frame, F_PTS) = 0; /* now */
    int r = hal.show(s.display, PLANE, frame);
    if (r == -1001) { /* its queue is full for the moment */
        usleep(1000);
        r = hal.show(s.display, PLANE, frame);
    }
    pthread_mutex_lock(&s.mutex);
    *(r ? &s.stats.errors : &s.stats.shown) += 1;
    for (int i = 0; r && i < s.held_count; i++)
        if (s.held[i] == frame) {
            memmove(s.held + i, s.held + i + 1, (--s.held_count - i) * sizeof *s.held);
            give_back(frame);
            break;
        }
    pthread_mutex_unlock(&s.mutex);
    return 0;
}

/* The decoder must not be called from its own callbacks. */
static void *return_frames(void *unused)
{
    (void)unused;
    for (;;) {
        pthread_mutex_lock(&s.mutex);
        while (!s.back_count)
            pthread_cond_wait(&s.frame_back, &s.mutex);
        void *request[2] = {s.back[--s.back_count], NULL};
        pthread_mutex_unlock(&s.mutex);
        int r = hal.decode(s.decoder, request);
        if (r)
            fail("giving a picture back to the decoder", r);
    }
    return NULL;
}

static int take_plane(const volatile sig_atomic_t *stop)
{
    uint32_t zero = 0;
    void *dev;
    int r = hal.open("/dev/dji_display", &zero, &dev);
    if (r || (r = hal.display_open(dev, &s.display, 0)))
        return fail("no display", r);
    /* DJI's own video keeps the plane for some seconds after its link is gone. */
    double until = now() + PLANE_WAIT_MS * 1e-3;
    int8_t plane;
    while ((plane = PLANE, r = hal.acquire(s.display, ACQUIRE, &plane))) {
        if (*stop || screen_back_pressed())
            return fail("stopped while waiting for the video plane", 0);
        if (now() > until)
            return fail("DJI's video does not free the video plane", r);
        for (int i = 0; i < 4 && !*stop && !screen_back_pressed(); i++)
            usleep(50000);
    }
    if (plane != PLANE)
        return fail("got another plane", plane);
    blending b = {.enable = 1, .use_alpha = 1, .alpha = 255};
    if ((r = hal.blend(s.display, PLANE, &b)) || (r = hal.on_shown(s.display, PLANE, on_shown, NULL)))
        return fail("setting up the video plane", r);
    return 0;
}

static void *descriptor(void *memory, int size, int memory_at, uint32_t bytes, void **data)
{
    void *d = calloc(1, size);
    return d && !hal.allocate(memory, &PTR(d, memory_at), bytes, 0x80, 0, 0) && !hal.map(PTR(d, memory_at), data) && *data ? d : NULL;
}

static int start_decoder(void)
{
    uint32_t zero = 0;
    void *memory, *unused;
    int r = hal.open("/dev/ion0", &zero, &memory);
    if (r || (r = hal.start(memory, &zero)))
        return fail("no video memory", r);
    open_config o = {.codec = 1, .one = 1, .empty = on_empty, .start = on_start, .full = on_picture, .error = on_error, .user = {&s, &s, &s, &s}};
    if ((r = hal.open("/dev/vdec0", &o, &s.decoder)))
        return fail("no decoder", r);
    for (int i = 0; i < STREAMS; i++) {
        void *d = s.streams[i] = descriptor(memory, S_SIZE, S_MEMORY, STREAM_BYTES, &s.stream_data[i]);
        if (!d)
            return fail("not enough video memory", 0);
        U32(d, S_WIDTH) = WIDTH, U32(d, S_HEIGHT) = HEIGHT;
    }
    for (int i = 0; i < FRAMES; i++) {
        void *d = s.frames[i] = descriptor(memory, F_SIZE, F_MEMORY, FRAME_BYTES_ALL, &unused);
        if (!d)
            return fail("not enough video memory", 0);
        U32(d, F_FORMAT) = NV12, U32(d, F_PLANES) = 2;
        U32(d, F_WIDTH) = WIDTH, U32(d, F_HEIGHT) = U32(d, F_LUMA_H) = HEIGHT;
        U32(d, F_STRIDE) = U32(d, F_UV_STRIDE) = STRIDE;
        U32(d, F_UV_AT) = STRIDE * HEIGHT, U32(d, F_UV_H) = HEIGHT / 2;
    }
    s.pool = (buffers){s.frames, s.streams, FRAMES, STREAMS};
    start_config c = {.pool = &s.pool, .stride_align = 256, .no_reorder = 1};
    if ((r = hal.start(s.decoder, &c)))
        return fail("the decoder does not start", r);
    for (int i = 0; i < FRAMES; i++) {
        void *request[2] = {s.frames[i], NULL};
        if ((r = hal.decode(s.decoder, request)))
            return fail("the decoder takes no buffers", r);
    }
    return 0;
}

int screen_open(int width, int height, const volatile sig_atomic_t *stop)
{
    if (width != WIDTH || height != HEIGHT) {
        fprintf(stderr, "screen: the video is %dx%d; only %dx%d can be shown\n", width, height, WIDTH, HEIGHT);
        return -1;
    }
    if (menu_hide(stop))
        return -1;
    pthread_t t;
    /* From now on BACK is ours, and it can take long until the plane is free. */
    char path[256];
    const char *folder = getenv("LIVEVIDEO_INPUT");
    snprintf(path, sizeof path, "%s/event0", folder ? folder : "/dev/input");
    int keys = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (keys < 0 || pthread_create(&t, NULL, watch_keys, (void *)(intptr_t)keys))
        fail("the BACK button cannot be read", errno);
    if (load() || take_plane(stop) || start_decoder() || pthread_create(&t, NULL, return_frames, NULL)) {
        menu_show();
        return -1;
    }
    return 0;
}

int screen_picture(const uint8_t *data, int bytes, uint64_t pts_us)
{
    if (bytes <= 0 || bytes > STREAM_BYTES)
        return fail("a picture is too big", bytes);
    struct timespec until;
    clock_gettime(CLOCK_REALTIME, &until);
    until.tv_nsec += STALL_MS * 1000000L;
    until.tv_sec += until.tv_nsec / 1000000000, until.tv_nsec %= 1000000000;
    int i = STREAMS;
    pthread_mutex_lock(&s.mutex);
    for (int late = 0; !s.failed; late = pthread_cond_timedwait(&s.stream_free, &s.mutex, &until)) {
        for (i = 0; i < STREAMS && s.stream_busy[i]; i++)
            ;
        if (i < STREAMS)
            break;
        s.failed = late == ETIMEDOUT;
    }
    int failed = s.failed;
    if (!failed)
        s.stream_busy[i] = 1;
    pthread_mutex_unlock(&s.mutex);
    if (failed)
        return fail("the decoder has stopped", 0);

    memcpy(s.stream_data[i], data, bytes);
    U32(s.streams[i], S_BYTES) = bytes;
    U64(s.streams[i], S_PTS) = pts_us;
    void *request[2] = {NULL, s.streams[i]};
    int r = hal.decode(s.decoder, request);
    pthread_mutex_lock(&s.mutex);
    if (r)
        s.stream_busy[i] = 0, s.failed = 1;
    else
        s.stats.submitted++;
    pthread_mutex_unlock(&s.mutex);
    return r ? fail("the decoder refused a picture", r) : 0;
}

int screen_back_pressed(void) { return __atomic_load_n(&s.back_pressed, __ATOMIC_RELAXED); }

screen_stats screen_get_stats(void)
{
    pthread_mutex_lock(&s.mutex);
    screen_stats r = s.stats;
    pthread_mutex_unlock(&s.mutex);
    return r;
}

void screen_close(void) { menu_show(); }
