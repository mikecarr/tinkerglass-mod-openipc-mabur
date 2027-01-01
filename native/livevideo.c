/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Shows the mabur drone's video on the goggles' screen, until BACK is pressed or the time is up.
 *
 *   livevideo live [-t SECONDS] [-n] [-O] [-f MHZ] [-o OFFSET_KHZ] [-g GAIN_DB] [-w DECODERS] [-p PORT]    -n: not on the screen, -O: no OSD
 *   livevideo card [-t SECONDS] [-n] [-O] [-c CHANNEL] [-P POWER] [-W SECONDS] [-R]    both ways, with a USB Wi-Fi card: see link.cpp
 *       -R: no recording to the SD card (record.h)
 *   livevideo own [-t SECONDS] [-n] [-O] [-R]    both ways with the goggles' own radio, on channel 161 and with the lowest power only: see radio.h
 *       From the goggles' menu (../mod/start.c) 0 seconds, until BACK, is possible too, and normal.
 *       channel, power, seconds and record can also be in openipc.toml on the SD card (link.h); the options go first
 *   livevideo packets FILE [-t SECONDS] [-n]                 recorded packets, at their speed
 *   livevideo clip FILE.h265 [-t SECONDS] [-r PICTURES_PER_SECOND]    a recorded video, again and again
 *
 * It starts itself a second time for the picture, and for `live` the program `radio` next to it (OpenOFDM's, see
 * radio.patch), for `card` the program `link`, for `own` `link_own`; this first one opens neither screen nor radio but sees to it that DJI's software gets both back. */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <unistd.h>

#include "gate.h"
#include "link.h"
#include "osd.h"
#include "record.h"
#include "screen.h"
#include "stream.h"
#include "supervise.h"

enum { MAX_CELLS = 4096, MAX_SECONDS = 120, LEAST_MEMORY = 60, RADIO_START = 60, SD_PATIENCE = 10 };
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00}; /* the sender's address in mabur's packets */

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

typedef struct {
    const char *mode, *file;
    int own, seconds, given, no_screen, no_osd, no_record, mhz, gain, decoders, port, wait;
    const char *channel, *power; /* for link */
    double offset_khz, rate;
} options;

/* Only there BACK works from the beginning, so only there a run may last until it is pressed. */
static int from_menu(void) { return getenv("LIVEVIDEO_SCREEN") != NULL; }

static int read_options(int argc, char **argv, options *o)
{
    int c;
    *o = (options){.seconds = 20, .mhz = 5806, .gain = -18, .decoders = 2, .port = STREAM_PORT, .wait = 60, .channel = "64", .power = "10", .offset_khz = -500, .rate = 15};
    if (from_menu())
        o->seconds = 0;
    if (argc < 2)
        return -1;
    o->mode = argv[1];
    o->own = !strcmp(o->mode, "own");
    int live = !strcmp(o->mode, "live") || !strcmp(o->mode, "card") || o->own;
    if (!live) {
        if ((strcmp(o->mode, "clip") && strcmp(o->mode, "packets")) || argc < 3)
            return -1;
        o->file = argv[2];
    }
    optind = live ? 2 : 3;
    while ((c = getopt(argc, argv, "t:nORf:o:g:w:p:r:c:P:W:")) != -1)
        switch (c) {
        case 't': o->seconds = atoi(optarg), o->given |= 1; break;
        case 'n': o->no_screen = 1; break;
        case 'O': o->no_osd = 1; break;
        case 'R': o->no_record = 1; break;
        case 'f': o->mhz = atoi(optarg); break;
        case 'o': o->offset_khz = atof(optarg); break;
        case 'g': o->gain = atoi(optarg); break;
        case 'w': o->decoders = atoi(optarg); break;
        case 'p': o->port = atoi(optarg); break;
        case 'r': o->rate = atof(optarg); break;
        case 'c': o->channel = optarg, o->given |= 2; break;
        case 'P': o->power = optarg, o->given |= 4; break;
        case 'W': o->wait = atoi(optarg); break;
        default: return -1;
        }
    o->seconds = o->seconds < 1 ? !from_menu() : o->seconds > MAX_SECONDS ? MAX_SECONDS : o->seconds;
    if (o->own && o->given & 6)
        return fprintf(stderr, "the goggles' own radio has one channel and one power only\n"), -1;
    char *end;
    long power = strtol(o->power, &end, 10);
    return optind == argc && o->rate > 0 && end != o->power && !*end && power >= 0 && power <= LINK_MAX_POWER && o->wait >= 0 && o->wait <= 300 ? 0 : -1;
}

static const char *setting(const char *name, const char *normal)
{
    const char *v = getenv(name);
    return v ? v : normal;
}
static const char *thermal_folder(void) { return setting("LIVEVIDEO_THERMAL", "/sys/class/thermal"); }
static const char *dji_log(void) { return setting("LIVEVIDEO_LOG", "/blackbox/system/system.log"); }

/* ---- the picture program ---- */

enum { CLOSED, OPENING, OPEN };

static struct {
    options o;
    int alive;                 /* where to tell the supervisor that we are */
    double alive_at, begin, ending;
    pthread_mutex_t mutex;     /* for all that follows */
    video *video;
    gate gate, record;
    int screen, width, height, failed;
    double showing_since;      /* in the call that gives a picture to the decoder; 0: not */
    uint64_t us;               /* of the last packet */
    double heard;              /* when it came */
    int64_t packet_end;        /* its last sample, live */
    double shown_at, pause, decoder; /* when the last picture went to the decoder; the longest time between two, and in the decoder's call */
    /* For the side thread, which does all that can wait for the goggles' flash memory: drawing the OSD, and the report with the
     * temperature from DJI's log. The video must not wait for it. */
    pthread_cond_t wake;
    int osd_new, osd_rows, osd_cols, reports, begun, side_stop, side_ended;
    uint16_t cells[MAX_CELLS];
    char stats[256];           /* two lines about the link, and when they came */
    double stats_at;
    /* only for that thread, and after it */
    double osd_took, report_took, cores, all, most, cpu, cpu_at;
    int osd;                   /* 0: not open yet, 1: open, -1: does not work */
    const char *fonts;
    long good, bad, missing, pictures, damaged, osds;
    int last_number, any;
    double delay, most_delay;
    double say_at;
} s = {.mutex = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER, .alive = -1};

/* With the mutex held; tick() looks at it without */
static void failed_if(int failed)
{
    if (failed)
        __atomic_store_n(&s.failed, 1, __ATOMIC_RELAXED);
}

/* The menu's program (../mod/start.c) has a message on the screen until we ask for it, with a byte to the first file number in
 * $LIVEVIDEO_SCREEN. A byte from the second one says that the message is gone. */
static void ask_for_screen(void)
{
    const char *ends = getenv("LIVEVIDEO_SCREEN");
    int ask, answer;
    char b;
    if (!ends || sscanf(ends, "%d,%d", &ask, &answer) != 2 || write(ask, "", 1) != 1)
        return;
    struct pollfd p = {.fd = answer, .events = POLLIN};
    for (int i = 0; i < 50 && !stopped; i++) /* 5 s, then we try without */
        if (poll(&p, 1, 100) > 0) {
            (void)!read(answer, &b, 1);
            return;
        }
}

static void *open_screen(void *unused)
{
    (void)unused;
    ask_for_screen();
    int r = screen_open(s.width, s.height, &stopped);
    pthread_mutex_lock(&s.mutex);
    failed_if(r && !stopped && !screen_back_pressed());
    s.gate = (gate){.held = s.gate.held}; /* the pictures since then are lost: wait for the next full one */
    s.screen = r ? OPENING : OPEN;
    pthread_mutex_unlock(&s.mutex);
    return NULL;
}

/* With the mutex held */
static void on_picture(void *unused, const picture *p)
{
    (void)unused;
    s.pictures++;
    s.damaged += !p->whole;
    int open = s.gate.open, last = s.gate.last_number, pass = gate_pass(&s.gate, p);
    if (open && !s.gate.open)
        printf("waiting for a key picture: %u came after %d%s\n", p->number, last, p->whole ? "" : ", damaged");
    if (gate_pass(&s.record, p)) /* its own: the other one starts again when the screen has opened */
        record_picture(p);
    if (!pass || s.o.no_screen || s.failed || stopped)
        return;
    if (s.screen == CLOSED && !screen_size(p->data, p->bytes, &s.width, &s.height)) {
        pthread_t t; /* it can take many seconds */
        s.screen = OPENING;
        if (pthread_create(&t, NULL, open_screen, NULL))
            failed_if(1);
        else
            pthread_detach(t);
    } else if (s.screen == OPEN) {
        double t = stream_now();
        __atomic_store(&s.showing_since, &t, __ATOMIC_RELAXED);
        failed_if(screen_picture(p->data, p->bytes, p->pts_us) != 0);
        double done = stream_now(), none = 0;
        __atomic_store(&s.showing_since, &none, __ATOMIC_RELAXED);
        s.decoder = done - t > s.decoder ? done - t : s.decoder;
        if (s.shown_at && t - s.shown_at > s.pause)
            s.pause = t - s.shown_at;
        s.shown_at = t;
        if (s.packet_end) {
            s.delay = stream_delay(s.packet_end);
            s.most_delay = s.delay > s.most_delay ? s.delay : s.most_delay;
        }
    }
}

/* With the mutex held */
static void on_osd(void *unused, int rows, int cols, const uint16_t *cells)
{
    (void)unused;
    s.osds++;
    if (s.o.no_osd || s.screen != OPEN || stopped || rows < 0 || cols < 0 || rows * cols > MAX_CELLS)
        return;
    memcpy(s.cells, cells, 2 * rows * cols);
    s.osd_rows = rows, s.osd_cols = cols, s.osd_new = 1;
    pthread_cond_signal(&s.wake);
}

/* In the side thread, without the mutex. The video goes on without the OSD. */
static void draw_osd(int rows, int cols, const uint16_t *cells)
{
    double t = stream_now();
    const char *test = getenv("LIVEVIDEO_OSD_WAITS"); /* seconds */
    if (s.osd < 0)
        return;
    if (test)
        usleep(1e6 * atof(test));
    if (!s.osd)
        s.osd = osd_open(s.fonts) ? -1 : 1;
    if (s.osd > 0 && osd_show(rows, cols, cells))
        s.osd = -1;
    t = stream_now() - t;
    s.osd_took = t > s.osd_took ? t : s.osd_took;
}

/* With the mutex held */
static void take_packet(uint64_t us, int number, const uint8_t *body, int bytes)
{
    int step = s.any ? (number - s.last_number) & 4095 : 1;
    int restarted = s.any && us > s.us + 1000000;
    s.any = 1;
    if (restarted || step < 2048) { /* now and then one comes a little late */
        s.missing += !restarted && step ? step - 1 : 0;
        s.last_number = number;
    } else if (s.missing) {
        s.missing--;
    }
    s.good++;
    s.us = us > s.us ? us : s.us;
    s.heard = stream_now();
    video_packet(s.video, s.us, number, body, bytes);
}

static void on_packet(void *unused, const rx_packet *p)
{
    (void)unused;
    pthread_mutex_lock(&s.mutex);
    if (p->status == RX_BAD_CHECKSUM)
        s.bad++;
    int head = p->psdu && p->psdu[0] == 0x88 ? 26 : 24; /* video; the OSD and the drone's status come in frames of another kind (0x40) */
    if (p->status == RX_GOOD && p->length >= head + 4 && (p->psdu[0] == 0x88 || p->psdu[0] == 0x40) && !memcmp(p->psdu + 10, DRONE, 6)) {
        s.packet_end = p->end;
        take_packet(p->start / 20 + 1, (p->psdu[22] | p->psdu[23] << 8) >> 4, p->psdu + head, p->length - head - 4);
    }
    pthread_mutex_unlock(&s.mutex);
}

static void still_alive(void)
{
    if (s.alive >= 0)
        (void)!write(s.alive, "", 1);
}

/* At least five times a second. Not 0: it is time to end */
static int tick(void *unused)
{
    (void)unused;
    double t = stream_now(), showing;
    if (t - s.alive_at >= 0.1) {
        s.alive_at = t;
        __atomic_load(&s.showing_since, &showing, __ATOMIC_RELAXED);
        if (s.alive >= 0 && !(showing > 0 && t - showing > 1))
            (void)!write(s.alive, "", 1);
        /* Locked only if free: the decoder must not be able to hang us as well. */
        if (!pthread_mutex_trylock(&s.mutex)) {
            if (s.any && t - s.heard > 0.1)
                video_poll(s.video, s.us + (uint64_t)((t - s.heard) * 1e6));
            pthread_mutex_unlock(&s.mutex);
        }
    }
    return stopped || __atomic_load_n(&s.failed, __ATOMIC_RELAXED) || screen_back_pressed() || (s.ending && t > s.ending);
}

static void say_status(void *unused, const stream_status *w)
{
    (void)unused;
    double t = stream_now();
    screen_stats c = screen_get_stats();
    if (!s.begin)
        s.begin = t;
    pthread_mutex_lock(&s.mutex);
    printf("%5.1f s:", t - s.begin);
    if (w)
        printf(" %.2f MS/s, dropped %lld, given up %d, waiting %d of %d, gain %d, peak %u;", w->rate / 1e6, (long long)w->pool.dropped,
               w->pool.given_up, w->pool.most_waiting, POOL_FRAMES, w->gain, w->peak);
    printf(" packets %ld good, %ld bad, %ld missing; pictures %ld, %ld damaged, %ld held, %ld shown, %ld errors; %.0f ms;", s.good, s.bad,
           s.missing, s.pictures, s.damaged, s.gate.held, c.shown, c.errors, 1e3 * s.delay);
    pthread_mutex_unlock(&s.mutex);
    if (w || s.reports)
        printf(" cores %.2f, all %.2f;", w ? w->cores : s.cores, w ? w->all : s.all);
    printf(" %ld MB free, %d degrees\n", stream_free_megabytes(), hottest(thermal_folder(), dji_log()));
    if (fflush(stdout)) /* nobody listens any more: the cable was pulled */
        stopped = 1;
}

static void *work_aside(void *unused)
{
    static uint16_t cells[MAX_CELLS];
    char stats[sizeof s.stats] = "";
    const char *sign = getenv("LIVEVIDEO_REC"); /* this file is there while DJI's recorder runs: ../mod/record.c */
    int rec = 0;
    void *programs = NULL;
    double next = stream_now();
    s.cpu = stream_cpu_seconds(), s.cpu_at = next;
    stream_cores_busy();
    pthread_mutex_lock(&s.mutex);
    while (!s.side_stop) {
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_nsec += 50000000;
        until.tv_sec += until.tv_nsec / 1000000000, until.tv_nsec %= 1000000000;
        if (!s.osd_new)
            pthread_cond_timedwait(&s.wake, &s.mutex, &until);
        int was = rec, can = !s.o.no_osd && s.screen == OPEN && !stopped;
        rec = sign && can && !access(sign, F_OK);
        int told = *stats != 0, fresh = can && *s.stats && stream_now() - s.stats_at < 3; /* better none than old ones */
        strcpy(stats, fresh ? s.stats : "");
        if ((rec || fresh) && !s.osd_rows)
            s.osd_rows = 20, s.osd_cols = 53; /* the drone sends no OSD */
        int rows = s.osd_rows, cols = s.osd_cols, osd = (s.osd_new || rec != was || fresh != told) && !s.side_stop, look = s.reports && s.begun && !programs;
        if (osd)
            memcpy(cells, s.cells, 2 * rows * cols);
        s.osd_new = 0;
        pthread_mutex_unlock(&s.mutex);
        if (look)
            programs = stream_look_at_programs();
        if (osd && rec)
            osd_rec(rows, cols, cells);
        if (osd)
            osd_bar(stats);
        if (osd)
            draw_osd(rows, cols, cells);
        double t = stream_now();
        if (s.reports && t >= next) {
            double cpu = stream_cpu_seconds();
            if (t - s.cpu_at > 0.5) {
                s.cores = (cpu - s.cpu) / (t - s.cpu_at), s.all = stream_cores_busy();
                s.most = s.all > s.most ? s.all : s.most;
                s.cpu = cpu, s.cpu_at = t;
            }
            next = t + 1;
            say_status(unused, NULL);
            t = stream_now() - t;
            s.report_took = t > s.report_took ? t : s.report_took;
        }
        pthread_mutex_lock(&s.mutex);
    }
    pthread_mutex_unlock(&s.mutex);
    if (programs)
        stream_tell_busiest(programs);
    __atomic_store_n(&s.side_ended, 1, __ATOMIC_RELEASE);
    return NULL;
}

/* Waits until `t`, or returns 1 if it is time to end. Reports once a second. */
static int wait_until(double t)
{
    for (;;) {
        double now = stream_now();
        if (tick(NULL))
            return 1;
        if (now >= s.say_at) {
            s.say_at = now + 1;
            say_status(NULL, NULL);
        }
        if (now >= t)
            return 0;
        usleep(1e6 * (t - now < 0.05 ? t - now : 0.05));
    }
}

static int screen_state(void)
{
    pthread_mutex_lock(&s.mutex);
    int state = s.screen;
    pthread_mutex_unlock(&s.mutex);
    return state;
}

/* Where the next picture starts, after the one at `at` */
static long next_picture(const uint8_t *b, long at, long n)
{
    int slices = 0; /* seen in this one */
    for (long i = at; i + 6 < n; i++) {
        if (b[i] || b[i + 1] || b[i + 2] != 1)
            continue;
        int type = b[i + 3] >> 1 & 63, first = type < 32 && b[i + 5] & 128;
        if (slices && (first || (type >= 32 && type <= 35)))
            return i > at && !b[i - 1] ? i - 1 : i;
        slices += type < 32;
    }
    return n;
}

static int is_key(const uint8_t *b, long n)
{
    for (long i = 0; i + 3 < n; i++)
        if (!b[i] && !b[i + 1] && b[i + 2] == 1 && (b[i + 3] >> 1 & 63) >= 16 && (b[i + 3] >> 1 & 63) <= 21)
            return 1;
    return 0;
}

static int play_clip(FILE *f)
{
    static uint8_t b[8 << 20];
    long n = fread(b, 1, sizeof b, f), number = 0;
    for (double t = stream_now(); n > 0;)
        for (long at = 0, end; at < n; at = end, t += 1 / s.o.rate) {
            /* The first picture is only to open the screen. */
            while (screen_state() == OPENING) {
                if (wait_until(stream_now() + 0.05))
                    return 0;
                at = 0, t = stream_now();
            }
            if (wait_until(t))
                return 0;
            end = next_picture(b, at, n);
            picture p = {.data = b + at, .bytes = end - at, .whole = 1, .number = number++ & 65535, .pts_us = (uint32_t)(uint64_t)(1e6 * t)};
            p.key = is_key(p.data, p.bytes);
            pthread_mutex_lock(&s.mutex);
            on_picture(NULL, &p);
            pthread_mutex_unlock(&s.mutex);
        }
    return fprintf(stderr, "no video in the file\n"), 1;
}

static int play_packets(FILE *f)
{
    struct __attribute__((packed)) { uint32_t bytes; uint64_t us; uint16_t number; } h;
    static uint8_t body[4096];
    double zero = 0;
    while (fread(&h, sizeof h, 1, f) == 1) {
        if (h.bytes > sizeof body || fread(body, 1, h.bytes, f) != h.bytes)
            return fprintf(stderr, "damaged file\n"), 1;
        zero = zero ? zero : stream_now() - 1e-6 * h.us;
        if (wait_until(zero + 1e-6 * h.us))
            return 0;
        pthread_mutex_lock(&s.mutex);
        take_packet(h.us, h.number, body, h.bytes);
        pthread_mutex_unlock(&s.mutex);
    }
    wait_until(stream_now() + 0.3);
    return 0;
}

/* Reads exactly `n` bytes from `link`. Not 0: it is time to end */
static int get(int fd, void *data, size_t n)
{
    for (uint8_t *b = data; n;) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        if (tick(NULL))
            return 1;
        if (poll(&p, 1, 50) <= 0)
            continue;
        ssize_t got = read(fd, b, n);
        if (!got || (got < 0 && errno != EINTR && errno != EAGAIN))
            return 1; /* the supervisor knows why */
        if (got > 0)
            b += got, n -= got;
    }
    return 0;
}

static int show_link(double *cores)
{
    const char *ends = getenv("LIVEVIDEO_LINK");
    int theirs, fd, size = 0;
    double asked = 0, cpu = 0, began = 0;
    uint64_t pts = 0;
    uint8_t *b = NULL;
    link_head h;
    if (!ends || sscanf(ends, "%d,%d", &theirs, &fd) != 2)
        return fprintf(stderr, "no link\n"), 1;
    close(theirs);
    while (!get(fd, &h, sizeof h)) {
        if (h.bytes > LINK_LARGEST)
            return fprintf(stderr, "damaged link\n"), 1;
        if ((int)h.bytes > size && !(b = realloc(b, size = h.bytes)))
            return perror("link"), 1;
        if (get(fd, b, h.bytes))
            break;
        if (!began) {
            cpu = stream_cpu_seconds(), began = stream_now();
            s.ending = s.o.seconds ? began + s.o.seconds : 0;
        }
        pthread_mutex_lock(&s.mutex);
        s.begun = 1;
        if (h.kind == LINK_PICTURE) {
            pts = pts ? pts + (int32_t)(h.pts_us - (uint32_t)pts) : h.pts_us | 1ull << 32; /* the drone's clock starts again every 71 minutes */
            picture p = {.data = b, .bytes = h.bytes, .key = is_key(b, h.bytes), .whole = h.whole, .extra = h.extra, .pts_us = pts, .number = h.number};
            on_picture(NULL, &p);
        } else if (h.kind == LINK_OSD && h.bytes == 2u * h.rows * h.cols) {
            on_osd(NULL, h.rows, h.cols, (const uint16_t *)b);
        } else if (h.kind == LINK_STATS && h.bytes < sizeof s.stats && strcmp(setting("LIVEVIDEO_STATS", "1"), "0")) {
            char *to = s.stats, *end = s.stats + sizeof s.stats - 8;
            for (uint32_t i = 0; i < h.bytes && to < end; i++)
                if (b[i] == LINK_SIZE) /* only we know how large the pictures are */
                    to += sprintf(to, s.height ? "%dp" : "--", s.height % 10000);
                else
                    *to++ = b[i];
            *to = 0, s.stats_at = stream_now(), s.osd_new |= s.screen == OPEN && !s.o.no_osd;
            pthread_cond_signal(&s.wake);
        }
        int waiting = !s.gate.open && s.screen != OPENING && !s.o.no_screen;
        pthread_mutex_unlock(&s.mutex);
        if (waiting && stream_now() - asked > 0.3) {
            asked = stream_now();
            (void)!write(fd, "", 1);
        }
    }
    *cores = began ? (stream_cpu_seconds() - cpu) / (stream_now() - began) : 0;
    return 0;
}

static int show_pictures(void)
{
    const char *config = getenv("LIVEVIDEO_CONFIG"), *alive = getenv("LIVEVIDEO_ALIVE");
    const options *o = &s.o;
    int r;
    stream_result w = {0};
    s.alive = alive ? atoi(alive) : -1;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop), signal(SIGINT, stop);
    if (s.alive >= 0)
        fcntl(s.alive, F_SETFD, FD_CLOEXEC);
    int card = o->own || !strcmp(o->mode, "card");
    if (!card && !(s.video = video_new(config ? config : "maburgs.toml", on_picture, NULL)))
        return 1;
    const char *fonts = getenv("LIVEVIDEO_FONTS");
    s.fonts = fonts ? fonts : ".";
    if (!card && !o->no_osd)
        video_on_osd(s.video, on_osd, NULL);
    s.reports = card;
    pthread_t side;
    if (pthread_create(&side, NULL, work_aside, NULL))
        return perror("livevideo"), 1;
    pthread_detach(side); /* it may hang */
    if (card && !o->no_record)
        record_start(setting("LIVEVIDEO_SD", LINK_SD));
    if (card) {
        r = show_link(&w.cores);
    } else if (o->file) {
        FILE *f = fopen(o->file, "rb");
        if (!f)
            return perror(o->file), 1;
        s.ending = stream_now() + o->seconds;
        r = !strcmp(o->mode, "clip") ? play_clip(f) : play_packets(f);
    } else {
        stream_plan plan = {.port = o->port, .seconds = o->seconds, .connect_seconds = RADIO_START, .threads = o->decoders, .gain = o->gain,
                            .offset_hz = 1e3 * o->offset_khz, .stopped = &stopped, .on_packet = on_packet, .each_second = say_status, .tick = tick};
        r = stream_run(&plan, &w) && !stopped && !screen_back_pressed();
    }
    r |= __atomic_load_n(&s.failed, __ATOMIC_RELAXED);
    if (screen_back_pressed())
        printf("BACK was pressed\n");
    pthread_mutex_lock(&s.mutex);
    s.side_stop = 1;
    pthread_cond_signal(&s.wake);
    pthread_mutex_unlock(&s.mutex);
    int ended = 0;
    for (int i = 0; i < 100 && !(ended = __atomic_load_n(&s.side_ended, __ATOMIC_ACQUIRE)); i++)
        usleep(10000);
    if (!ended)
        printf("the OSD or the report hangs\n");
    record_stop(stopped ? 0.7 : 3, still_alive); /* told to stop, we have 2 s for everything */
    if (card)
        w.most = s.most;
    screen_stats c = screen_get_stats();
    pthread_mutex_lock(&s.mutex); /* the screen may still be opening */
    printf("cores: resample %.2f, find %.2f, demodulate %.2f, ldpc %.2f\n", w.started ? w.rx.seconds[RX_RESAMPLE] / w.seconds : 0,
           w.started ? w.rx.seconds[RX_FIND] / w.seconds : 0, w.started ? w.rx.seconds[RX_DEMODULATE] / w.seconds : 0,
           w.started ? w.rx.seconds[RX_LDPC] / w.seconds : 0);
    printf("good=%ld bad=%ld missing=%ld dropped=%lld given_up=%d radio_lost=%lld waiting=%d pictures=%ld damaged=%ld held=%ld shown=%ld "
           "errors=%ld osd=%ld delay_ms=%.0f cores=%.2f all=%.2f pause_ms=%.0f decoder_ms=%.1f osd_ms=%.1f report_ms=%.1f\n",
           s.good, s.bad, s.missing, (long long)w.pool.dropped, w.pool.given_up, (long long)w.pool.radio_lost, w.pool.most_waiting,
           s.pictures, s.damaged, s.gate.held, c.shown, c.errors, s.osds, 1e3 * s.most_delay, w.cores, w.most,
           1e3 * s.pause, 1e3 * s.decoder, 1e3 * s.osd_took, 1e3 * s.report_took);
    pthread_mutex_unlock(&s.mutex);
    fflush(stdout);
    if (ended && s.osd) /* else the first program does it */
        osd_clean();
    screen_close();
    return r;
}

/* ---- the first program ---- */

/* Keeps OpenOFDM from starting while we have the radio, and us while it runs. */
static int lock_openofdm(int needed)
{
    char path[256];
    const char *root = getenv("TG_RUN_ROOT");
    snprintf(path, sizeof path, "%s/open_ofdm/view.lock", root && *root ? root : "/data/tinkerglass/run");
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0666);
    if (fd < 0 && !needed && errno == ENOENT)
        return 0;
    if (fd < 0)
        return fprintf(stderr, "OpenOFDM is not installed: %s: %s\n", path, strerror(errno)), -1;
    for (int i = 0; flock(fd, LOCK_EX | LOCK_NB); i++) { /* its menu looks at the lock for a moment now and then */
        if (i == 60)
            return fprintf(stderr, "OpenOFDM is running: close it with BACK first\n"), -1;
        usleep(5000);
    }
    return 0;
}

/* Another mod that uses the radio, by the lock it holds */
static const char *other_mod(void)
{
    static const struct { const char *name, *lock; } mods[] = {{"fpvOS", "fpvos/view.lock"}, {"Raven", "twotoz_analog/view.lock"}, {"Raven", "/data/raven/run/session.lock"}};
    for (size_t i = 0; i < sizeof mods / sizeof *mods; i++) {
        char path[300];
        snprintf(path, sizeof path, "%s%s%s", *mods[i].lock == '/' ? "" : setting("TG_RUN_ROOT", "/data/tinkerglass/run"), *mods[i].lock == '/' ? "" : "/", mods[i].lock);
        int fd = open(path, O_RDONLY | O_CLOEXEC), held = fd >= 0 && flock(fd, LOCK_SH | LOCK_NB);
        if (fd >= 0)
            close(fd);
        if (held)
            return mods[i].name;
    }
    return NULL;
}

/* The Analog mod uses the radio, or could not restore it since the goggles were switched on: see OpenOFDM's src/analog.h. */
static int analog_has_radio(void)
{
    char path[256], mark[64], boot[64];
    const char *folder = getenv("LIVEVIDEO_ANALOG"), *id = getenv("LIVEVIDEO_BOOT_ID");
    folder = folder ? folder : "/data/tinkerglass/data/analog";
    snprintf(path, sizeof path, "%s/service.lock", folder);
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0 ? errno != ENOENT : flock(fd, LOCK_SH | LOCK_NB))
        return 1;
    if (fd >= 0)
        close(fd);
    snprintf(path, sizeof path, "%s/radio", folder);
    if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
        return errno != ENOENT;
    ssize_t n = read(fd, mark, sizeof mark);
    close(fd);
    if ((fd = open(id ? id : "/proc/sys/kernel/random/boot_id", O_RDONLY | O_CLOEXEC)) < 0)
        return 1;
    ssize_t k = read(fd, boot, sizeof boot);
    close(fd);
    return n <= 0 || n != k || !memcmp(mark, boot, n);
}

/* The file for the samples (ring.h), in memory as our folder is. Without it they come through the socket. */
static void make_ring(const char *folder)
{
    char path[600], number[16];
    snprintf(path, sizeof path, "%s/ring", folder);
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd < 0)
        return;
    unlink(path);
    snprintf(number, sizeof number, "%d", fd);
    setenv("LIVEVIDEO_RING", number, 1);
}

static int is_channel(long c) /* 20 MHz wide */
{
    return (c >= 1 && c <= 13) || (c >= 36 && c <= 64 && c % 4 == 0) || (c >= 100 && c <= 144 && c % 4 == 0) || (c >= 149 && c <= 177 && c % 4 == 1);
}

static int wifi_card_is_in(void)
{
    glob_t g;
    char pattern[300], text[8];
    int found = 0;
    snprintf(pattern, sizeof pattern, "%s/*/idVendor", setting("LIVEVIDEO_USB", "/sys/bus/usb/devices"));
    if (glob(pattern, 0, NULL, &g))
        return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        FILE *f = fopen(g.gl_pathv[i], "r");
        found |= f && fgets(text, sizeof text, f) && !strncmp(text, "0bda", 4);
        if (f)
            fclose(f);
    }
    globfree(&g);
    return found;
}

/* The goggles lend their SD card to a computer on the USB cable, and have it themselves again some time after the cable has gone. */
static void wait_for_sd(int seconds)
{
    const char *folder = setting("LIVEVIDEO_SD", LINK_SD), *device = setting("LIVEVIDEO_SD_DEVICE", "/dev/block/vold/sdcard0");
    double begin = stream_now(), in = 0;
    if (access(device, F_OK) || record_has_card(folder))
        return;
    printf("waiting for the SD card, which the computer has\n");
    fflush(stdout);
    while (!record_has_card(folder)) {
        double t = stream_now();
        in = !wifi_card_is_in() ? 0 : in ? in : t;
        if ((in && t - in > SD_PATIENCE) || t - begin > seconds) {
            printf("the goggles did not get the SD card back\n");
            return;
        }
        usleep(200000);
    }
    printf("the SD card is there after %.1f s\n", stream_now() - begin);
}

/* openipc.toml on the SD card: lines "channel = 64", "power = 10", "seconds = 60", "record = false", and comments. With a mistake none of it is used. */
static void read_sd(options *o)
{
    static char channel[16], power[16];
    const char *folder = setting("LIVEVIDEO_SD", LINK_SD);
    char path[600], line[1000], name[32], word[8], rest[2];
    int no_record = o->no_record;
    long value, wanted[3] = {o->seconds, atol(o->channel), atol(o->power)};
    snprintf(path, sizeof path, "%s/openipc.toml", folder);
    FILE *f = fopen(path, "r");
    if (!f) {
        if (errno != ENOENT)
            printf("%s: %s\n", path, strerror(errno));
        return;
    }
    for (int n = 1; fgets(line, sizeof line, f); n++) {
        line[strcspn(line, "#")] = 0;
        if (!line[strspn(line, " \t\r\n")])
            continue;
        if (sscanf(line, " record = %7[a-z] %1s", word, rest) == 1 && (!strcmp(word, "true") || !strcmp(word, "false"))) {
            no_record |= *word == 'f';
            continue;
        }
        int which = sscanf(line, " %31[a-z] = %ld %1s", name, &value, rest) != 2 ? -1 : !strcmp(name, "seconds") ? 0 : !strcmp(name, "channel") ? 1 : !strcmp(name, "power") ? 2 : -1;
        if (which < 0 || (which == 0 && (value < 0 || value > MAX_SECONDS)) || (which == 1 && !is_channel(value)) || (which == 2 && (value < 0 || value > LINK_MAX_POWER))) {
            printf("openipc.toml, line %d: not understood or not possible, so nothing in this file is used\n", n);
            fclose(f);
            return;
        }
        if (!(o->given & 1 << which))
            wanted[which] = value;
    }
    fclose(f);
    o->seconds = wanted[0] || from_menu() ? wanted[0] : MAX_SECONDS;
    snprintf(channel, sizeof channel, "%ld", wanted[1]), snprintf(power, sizeof power, "%ld", wanted[2]);
    o->channel = channel, o->power = power, o->no_record = no_record;
    char time[20] = "until BACK";
    if (o->seconds)
        snprintf(time, sizeof time, "%d s", o->seconds);
    if (o->own)
        printf("openipc.toml: %s%s; its channel and power are for the card\n", time, no_record ? ", no recording" : "");
    else
        printf("openipc.toml: channel %s, power %s, %s%s\n", channel, power, time, no_record ? ", no recording" : "");
}

/* The socket between `link` and the picture program (link.h) */
static int make_link(void)
{
    int ends[2], size = 1 << 20;
    char numbers[32];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, ends))
        return perror("link"), -1;
    setsockopt(ends[0], SOL_SOCKET, SO_SNDBUF, &size, sizeof size);
    snprintf(numbers, sizeof numbers, "%d,%d", ends[0], ends[1]);
    setenv("LIVEVIDEO_LINK", numbers, 1);
    return 0;
}

int main(int argc, char **argv)
{
    int second = argc > 1 && !strcmp(argv[1], "--picture");
    if (second)
        argv[1] = argv[0], argc--, argv++;
    if (read_options(argc, argv, &s.o))
        return fprintf(stderr, "livevideo live | card | own | packets FILE | clip FILE   [-t SECONDS] [-n] ...\n"), 2;
    if (second)
        _exit(show_pictures()); /* without DJI's libraries' own endings, as they expect the decoder to be stopped */

    long memory = stream_free_megabytes();
    if (memory >= 0 && memory < LEAST_MEMORY)
        return fprintf(stderr, "only %ld MB of memory are free, %d are needed\n", memory, LEAST_MEMORY), 1;
    int live = !strcmp(s.o.mode, "live"), own = s.o.own, card = own || !strcmp(s.o.mode, "card");
    if ((live || own) && lock_openofdm(live))
        return 1;
    if ((live || own) && analog_has_radio())
        return fprintf(stderr, "the Analog mod has the radio: close it, or switch the goggles off and on\n"), 1;
    const char *other = own ? other_mod() : NULL;
    if (other)
        return fprintf(stderr, "%s has the radio: close it first\n", other), 1;
    if (card) /* with our own radio a computer may well stay connected, and keep the SD card */
        wait_for_sd(own && s.o.wait > SD_PATIENCE ? SD_PATIENCE : s.o.wait), read_sd(&s.o);
    fflush(stdout);
    char folder[512], time[16], radio[600], link[600], wait[16], mhz[16], gain[16], *slash;
    if (!realpath(argv[0], folder) || !(slash = strrchr(folder, '/')))
        return perror(argv[0]), 1;
    char self[512], *picture[32] = {self, "--picture"};
    strcpy(self, folder);
    *slash = 0;
    int count = 2;
    for (int i = 1; i < argc && count < 26; i++)
        picture[count++] = argv[i];
    if (card) {
        snprintf(time, sizeof time, "%d", s.o.seconds);
        picture[count++] = "-t", picture[count++] = time;
        if (s.o.no_record)
            picture[count++] = "-R";
    }
    if ((!s.o.seconds || s.o.seconds > BLIND_SECONDS) && hottest(thermal_folder(), dji_log()) < 0) { /* the supervisor says so */
        s.o.seconds = BLIND_SECONDS;
        picture[count++] = "-t", picture[count++] = "30";
    }
    snprintf(radio, sizeof radio, "%s/radio", folder);
    snprintf(mhz, sizeof mhz, "%d", s.o.mhz), snprintf(gain, sizeof gain, "%d", s.o.gain);
    char *receive[] = {radio, "--iq-capture", "-f", mhz, "--gain", gain, NULL}, *restore[] = {radio, "stock", NULL};
    snprintf(link, sizeof link, "%s/link%s", folder, own ? "_own" : "");
    snprintf(wait, sizeof wait, "%d", s.o.wait);
    char *both[] = {link, "-c", (char *)s.o.channel, "-P", (char *)s.o.power, "-W", wait, NULL};
    char *own_link[] = {link, "-c", "161", NULL}, *own_restore[] = {link, "stock", NULL};
    if (own && chdir(folder)) /* where the radio's firmware is */
        return perror(folder), 1;
    if (card && make_link())
        return 1;
    setenv("LIVEVIDEO_NO_SCREEN", "1", 1);
    if (live)
        make_ring(folder);
    setenv("TG_RUN_DIR", folder, 1);
    run_plan plan = {.radio = live ? receive : own ? own_link : card ? both : NULL, .picture = picture, .restore = live ? restore : own ? own_restore : NULL,
                     .start_seconds = live || own ? RADIO_START + 30 : card ? s.o.wait + 30 : 30,
                     .seconds = s.o.seconds, .temperature = thermal_folder(), .log = dji_log()};
    int result = supervise(&plan);
    if (!s.o.no_screen && !s.o.no_osd)
        osd_clean(); /* if it could not do so itself */
    return result;
}
