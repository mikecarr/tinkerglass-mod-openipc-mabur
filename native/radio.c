#include "radio.h"

#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

#include "air.h"
#include "own.h"
#include "power.h"
#include "tx.h"
#include "turns.h"
#include "wave.h"

#define MS(x) ((int64_t)(x) * (TURNS_RATE / 1000))
enum { ANTENNA = 2, QUEUE = 8, PAUSES = 4, AHEAD = TURNS_AHEAD + 2 * TURNS_BLOCK };
static const int64_t QUIET = MS(3), BETWEEN = MS(10), OLD = MS(100), URGENT = MS(50), SHORT = MS(1), /* a pause is thought to be this long at least, and at first: */ LEAST = MS(10), USUAL = MS(20),
    SILENT = MS(50) /* then the drone sends no pictures */, GONE = MS(2000) /* then there is no drone */;

static void (*receiver)(void *, const rx_packet *);
static void *receiver_context;
static pool *decoder;
static pthread_t thread;
static int taken, started;
static volatile sig_atomic_t ending;
static atomic_int running;
static atomic_llong drone_at = -1; /* the end of its last whole packet, in the radio's samples */

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* for these: */
static struct { int16_t iq[2 * WAVE_MOST]; int count; int64_t since; } queue[QUEUE];
static int first, waiting;
static int64_t now_at;
static radio_stats stats;

static void on_packet(void *unused, const rx_packet *p)
{
    (void)unused;
    int sender = air_sender(p);
    pthread_mutex_lock(&mutex);
    stats.heard += sender == AIR_DRONE, stats.others += sender == AIR_OTHER;
    pthread_mutex_unlock(&mutex);
    if (sender != AIR_DRONE)
        return;
    atomic_store(&drone_at, p->end * 28 / 25);
    receiver(receiver_context, p);
}

/* The shortest of the last pauses between the drone's pictures: so long it will be quiet again. */
static int64_t usual_pause(int64_t now, int64_t loud)
{
    static int64_t pauses[PAUSES] = {USUAL, USUAL, USUAL, USUAL}, last_loud;
    static int at;
    if (loud == now && last_loud && now - last_loud > QUIET && now - last_loud < SILENT)
        pauses[at++ % PAUSES] = now - TURNS_BLOCK - last_loud;
    if (loud == now)
        last_loud = now;
    int64_t least = pauses[0];
    for (int i = 1; i < PAUSES; i++)
        least = pauses[i] < least ? pauses[i] : least;
    return least > LEAST ? least : LEAST;
}

static void on_samples(void *context, turns *t, const int16_t *iq, int64_t from, int lost)
{
    (void)context;
    static int steps = AIR_FIRST_GAIN;
    static int64_t last_sent = -MS(10);
    frame_header head;
    const int8_t *given;
    int64_t now = from + TURNS_BLOCK;
    int better = air_gain(steps, air_give(decoder, iq, lost, now, &head, &given));
    if (better != steps)
        turns_gain(t, steps = better);
    int64_t loud = air_loud_at(), quiet = now - loud, pause = usual_pause(now, loud), drone = atomic_load(&drone_at);
    turns_stats s = turns_so_far(t);
    static struct timespec used;
    if (from / TURNS_BLOCK % 200 == 0)
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &used);

    pthread_mutex_lock(&mutex);
    now_at = now;
    stats.receiving = used.tv_sec + 1e-9 * used.tv_nsec, stats.seconds = now / (double)TURNS_RATE;
    stats.sent = s.sent, stats.late = s.late, stats.withdrawn = s.withdrawn, stats.lost = s.lost, stats.gain = s.gain[ANTENNA], stats.pause_ms = pause / MS(1);
    for (; waiting && now - queue[first].since > OLD; waiting--)
        first = (first + 1) % QUEUE, stats.too_old++;
    /* Early in a pause, so that it is over before the next picture; or whenever there are no pictures. At 60 pictures a second the pauses can be too
     * short for that: what has waited for long goes as soon as it may be one, as the drone would hear nothing at all else. */
    int fits = quiet > QUIET && (quiet + AHEAD + MS(1) < pause || quiet > SILENT);
    fits |= waiting && now - queue[first].since > URGENT && quiet > SHORT;
    if (waiting && fits && drone >= 0 && now - drone < GONE && now - last_sent >= BETWEEN && !turns_send(t, queue[first].iq, queue[first].count, now + AHEAD))
        first = (first + 1) % QUEUE, waiting--, last_sent = now;
    pthread_mutex_unlock(&mutex);
}

static void *receive(void *unused)
{
    turns_stats s;
    turns_plan plan = {.antenna = ANTENNA, .gain = AIR_FIRST_GAIN, .stopped = &ending, .on_samples = on_samples};
    if (turns_run(&plan, &s))
        printf("the radio has stopped\n");
    atomic_store(&running, 0);
    return unused;
}

int radio_open(void (*to)(void *, const rx_packet *), void *context)
{
    static const int signals[] = {SIGINT, SIGTERM, SIGHUP, SIGALRM};
    struct sigaction before[4];
    if (taken || own_read_firmware())
        return -1;
    receiver = to, receiver_context = context;
    tx_make_tables();
    /* While the radio is taken own.c has the signals. After that they are our program's again, and there is no limit of a minute. */
    for (int i = 0; i < 4; i++)
        sigaction(signals[i], NULL, &before[i]);
    taken = 1;
    int bad = own_take() || own_set_power();
    alarm(0);
    for (int i = 0; i < 4; i++)
        sigaction(signals[i], &before[i], NULL);
    if (own_stopped)
        return raise(SIGTERM), -1;
    if (bad)
        return -1;
    if (setpriority(PRIO_PROCESS, 0, -15)) /* the decoder's threads inherit it */
        printf("no priority for decoding\n");
    if (!(decoder = pool_new(-0.5e6, TURNS_RATE, 2, on_packet, NULL)))
        return printf("no memory for the decoder\n"), -1;
    atomic_store(&running, 1);
    started = !pthread_create(&thread, NULL, receive, NULL);
    if (!started)
        atomic_store(&running, 0);
    return started ? 0 : -1;
}

int radio_send(const uint8_t *frame, int length)
{
    static int16_t iq[2 * WAVE_MOST];
    int count = atomic_load(&running) ? wave_make(frame, length, iq) : 0, r = -1;
    pthread_mutex_lock(&mutex);
    if (!count) {
        stats.too_long++;
    } else {
        if (waiting == QUEUE) /* the oldest is worth least */
            first = (first + 1) % QUEUE, waiting--, stats.too_old++;
        int at = (first + waiting++) % QUEUE;
        memcpy(queue[at].iq, iq, 4 * count);
        queue[at].count = count, queue[at].since = now_at, r = 0;
    }
    pthread_mutex_unlock(&mutex);
    return r;
}

int radio_running(void) { return atomic_load(&running); }

radio_stats radio_get_stats(void)
{
    long long dropped = started ? pool_get_stats(decoder).dropped : 0;
    pthread_mutex_lock(&mutex);
    radio_stats s = stats;
    pthread_mutex_unlock(&mutex);
    s.dropped = dropped;
    return s;
}

int radio_close(void)
{
    static int back;
    ending = 1;
    if (started)
        pthread_join(thread, NULL), started = 0;
    if (decoder) {
        rx_stats s = pool_finish(decoder);
        memcpy(stats.decoding, s.seconds, sizeof stats.decoding), decoder = NULL;
    }
    if (taken && !back) {
        own_stopped = 0;
        back = own_give_back() ? -1 : 1;
    }
    return back < 0 ? -1 : 0;
}

int radio_stock(void) { return own_give_back(); }
