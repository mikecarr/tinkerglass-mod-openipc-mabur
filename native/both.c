/* Receives the drone with the goggles' own radio and our own firmware, and sends between its pictures. A trial: no video.
 *
 *   both SECONDS[:GAIN,...]  only receives: nothing is sent. 40 s at most
 *   both SECONDS[:GAIN,...] WAVE...  sends these as well (loopback.py single), in turns, as soon as the drone, and all else that is nearly as loud, has been quiet for 3 ms;
 *                                  30 at most, 5 a second
 *
 * GAIN: steps of 2 dB down from the most, 0 to 40; of several, up to 8, each gets an equal part of the time, and
 *       16 ms of what is received with it, from a packet on, go to out.0 (pairs of 16 bits). Without, this program looks for one and then
 *       leaves it: the radio's own choice never rests, and with each change the constant in its samples jumps.
 * Without GAINs, out.0 gets what the decoder was given in the 200 ms around when it first fell behind by 100 ms, if it did: for rxtest.
 * With WAVEs, out.1 gets what the decoder was given around each packet that was sent: 13 ms, from about 3 ms before it, each like out.0 for rxtest.
 * Channel 161 and -4 dBm (power.h), the firmware in the current folder, and DJI's back in the end, as with send. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

#include "own.h"
#include "pool.h"
#include "power.h"
#include "turns.h"

enum { MOST_WAVES = 4, MOST_GAINS = 8, MOST_DOWN = 40, MOST_SECONDS = 40, ANTENNA = 2, MOST_SENT = 30, QUIET = 67200 /* 3 ms */, LONG = 448000 /* 20 ms */, BETWEEN = TURNS_RATE / 5, REMEMBER = 100, KEEP = 32 /* blocks */,
       FIRST_GAIN = 24, TOO_LOUD = 1500 /* the radio is overdriven from about 1800 */, TOO_QUIET = 400, SETTLE = 40, WINDOW = 200, PATIENCE = 5 };
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00};

static struct { int16_t iq[2 * TURNS_MOST]; size_t count; } waves[MOST_WAVES];
static int wave_count, asked, gains[MOST_GAINS], gain_count, gain_now = -1, loudest;
static pool *decoder;
static int64_t loud_at; /* the end of the last block with something at least a quarter as high as the highest of the last 50 ms: it may be the drone, unreadable */
static int64_t limit, last_asked = -BETWEEN, next_line = TURNS_RATE;

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* for these: */
static long good, bad, other, drone, own, missing;
static int last_number;
static int64_t quiet_since = -1; /* in the radio's samples: the end of the drone's last packet */

static long heard;

/* mabur's status message, once a second (T_TELEM of its rc_proto.cpp): what the drone heard since the last one */
static void read_status(const uint8_t *b, int length, int64_t at)
{
    if (length < 57 || memcmp(b, "CR\x14\x04", 4))
        return;
    int ours = b[41] | b[42] << 8, others = b[43] | b[44] << 8;
    heard += ours;
    if (ours || wave_count)
        printf("status %d at sample %lld: the drone heard %d of ours (%d and %d dBm) and %d of others\n", b[5] | b[6] << 8, (long long)at, ours, b[34] - 110, b[35] - 110, others);
}

/* Feedback, search and requests for repeats (T_RCF, T_DISC, T_NACK) go to the drone only. We have the same sender address and hear ourselves at times */
static int is_ours(const uint8_t *b, int length)
{
    return length >= 4 && !memcmp(b, "CR\x14", 3) && (b[3] == 1 || b[3] == 2 || b[3] == 7);
}

static void on_packet(void *unused, const rx_packet *p)
{
    (void)unused;
    pthread_mutex_lock(&mutex);
    good += p->status == RX_GOOD, bad += p->status == RX_BAD_CHECKSUM, other += p->status != RX_GOOD && p->status != RX_BAD_CHECKSUM;
    if (p->status == RX_GOOD && p->length >= 28 && !memcmp(p->psdu + 10, DRONE, 6) && is_ours(p->psdu + 24, p->length - 28)) {
        own++;
    } else if (p->status == RX_GOOD && p->length >= 28 && !memcmp(p->psdu + 10, DRONE, 6)) {
        int number = (p->psdu[22] | p->psdu[23] << 8) >> 4, step = drone++ ? (number - last_number) & 4095 : 1;
        if (step && step < 2048)
            missing += step - 1, last_number = number;
        quiet_since = p->end * 28 / 25;
        read_status(p->psdu + 24, p->length - 28, quiet_since);
    }
    pthread_mutex_unlock(&mutex);
}

static int16_t (*kept)[KEEP][2 * TURNS_BLOCK]; /* for each gain */
static int64_t kept_from[MOST_GAINS];
static int kept_blocks[MOST_GAINS];

/* From the first loud block in the second quarter of the gain's time, or else from the middle of it */
static void keep(int part, const int16_t *iq, int64_t first, int peak)
{
    static int most;
    int64_t whole = limit / gain_count, in = first - part * whole;
    if (in < whole / 4)
        most = in < whole / 8 ? 0 : peak > most ? peak : most;
    else if (kept_blocks[part] < KEEP && (kept_blocks[part] || peak > most / 2 || in > whole / 2)) {
        if (!kept_blocks[part])
            kept_from[part] = first;
        memcpy(kept[part][kept_blocks[part]++], iq, sizeof kept[0][0]);
    }
}

static void write_kept(void)
{
    FILE *f = fopen("out.0", "wb");
    for (int i = 0; f && i < gain_count; i++) {
        fwrite(kept[i], sizeof kept[0], 1, f);
        printf("kept %d ms from sample %lld with gain %d\n", kept_blocks[i] / 2, (long long)kept_from[i], gains[i]);
    }
    if (!f || fclose(f))
        printf("could not write out.0\n");
}

/* The radio adds a constant to I and to Q that depends on the gain and drifts, up to half as large as the signal. Without it: the average of about
 * the last 4 blocks goes. */
static const int16_t *without_constant(const int16_t *iq)
{
    static int16_t out[2 * TURNS_BLOCK];
    static float constant[2];
    static int known;
    int64_t sum[2] = {0};
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        sum[i & 1] += iq[i];
    for (int k = 0; k < 2; k++)
        constant[k] += (sum[k] / (float)TURNS_BLOCK - constant[k]) / (known ? 4 : 1);
    known = 1;
    int less[2] = {lrintf(constant[0]), lrintf(constant[1])};
    for (int i = 0; i < 2 * TURNS_BLOCK; i++) {
        int x = iq[i] - less[i & 1];
        out[i] = x > INT16_MAX ? INT16_MAX : x < INT16_MIN ? INT16_MIN : x;
    }
    return out;
}

typedef struct { frame_header head; int8_t iq[2 * TURNS_BLOCK]; } given;
enum { GIVEN = 400 };
#ifndef BEHIND
#define BEHIND 200 /* frames */
#endif
static given *last;            /* what the decoder was given, a ring */
static int last_at, last_left = -1; /* so many more are to come, once it has fallen behind */
static int64_t behind_at;

static void remember(const frame_header *h, const int8_t *iq, int64_t now)
{
    if (!last || !last_left)
        return;
    last[last_at].head = *h;
    memcpy(last[last_at].iq, iq, sizeof last->iq);
    last_at = (last_at + 1) % GIVEN;
    if (last_left > 0)
        last_left--;
    else if (now > GIVEN * TURNS_BLOCK && pool_get_stats(decoder).waiting > BEHIND)
        last_left = 20, behind_at = now;
}

/* Around each packet that is sent. Straight into the file, which is in memory on the goggles: there is little of it */
enum { AROUND = 26 };
static given (*around)[AROUND];
static int64_t around_from[MOST_SENT], sent_for[MOST_SENT];
static int around_at = AROUND;

static int make_around(void)
{
    FILE *f = fopen("out.1", "w+b");
    size_t size = MOST_SENT * sizeof *around;
    if (!f || ftruncate(fileno(f), size) || (around = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fileno(f), 0)) == MAP_FAILED)
        return perror("out.1"), -1;
    fclose(f);
    memset(around, 0, size); /* so that it is there when it is needed */
    return 0;
}

static void keep_around(const frame_header *h, const int8_t *iq, int64_t now)
{
    if (!asked || around_at == AROUND)
        return;
    given *g = &around[asked - 1][around_at];
    if (!around_at++)
        around_from[asked - 1] = now - TURNS_BLOCK;
    g->head = *h;
    memcpy(g->iq, iq, sizeof g->iq);
}

static void finish_around(void)
{
    for (int i = 0; i < asked; i++)
        printf("packet %d for sample %lld, kept 13 ms from sample %lld\n", i, (long long)sent_for[i], (long long)around_from[i]);
    if (around && truncate("out.1", asked * sizeof *around))
        perror("out.1");
}

static void write_remembered(void)
{
    FILE *f = last && behind_at ? fopen("out.0", "wb") : NULL;
    if (!f)
        return;
    fwrite(last + last_at, sizeof *last, GIVEN - last_at, f);
    fwrite(last, sizeof *last, last_at, f);
    printf("the decoder fell behind at sample %lld: %s\n", (long long)behind_at, fclose(f) ? "could not write out.0" : "kept 200 ms");
}

/* The decoder takes 8 bits: as few as possible are cut off, by the loudest of the last blocks */
static int give_to_decoder(const int16_t *iq, int lost, int64_t now)
{
    static int peaks[REMEMBER], at;
    static uint16_t number;
    int peak = 0, most = 0, shift = 0;
    iq = without_constant(iq);
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        peak = abs(iq[i]) > peak ? abs(iq[i]) : peak;
    peaks[at++ % REMEMBER] = peak;
    loudest = peak > loudest ? peak : loudest;
    for (int i = 0; i < REMEMBER; i++)
        most = peaks[i] > most ? peaks[i] : most;
    if (peak > most / 4)
        loud_at = now;
    while (most >> shift > 127)
        shift++;
    int8_t *out = (int8_t *)pool_room(decoder);
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        out[i] = iq[i] >> shift;
    frame_header h = {FRAME_MAGIC, number++, 13, shift, TURNS_BLOCK, most >> shift, lost};
    remember(&h, out, now);
    keep_around(&h, out, now);
    pool_frame(decoder, &h);
    return peak;
}

/* Too loud is changed after 0.1 s (WINDOW blocks), too quiet only after PATIENCE times that. After a change the first SETTLE blocks do not count. */
static int look_for_gain(int steps, int peak)
{
    static int blocks = -SETTLE, most, quiet_windows;
    if (++blocks <= 0)
        return steps;
    most = peak > most ? peak : most;
    if (blocks < WINDOW)
        return steps;
    int next = steps;
    quiet_windows = most < TOO_QUIET ? quiet_windows + 1 : 0;
    if (most > TOO_LOUD)
        next = steps + 3;
    else if (quiet_windows == PATIENCE)
        next = steps - 2, quiet_windows = 0;
    next = next < 0 ? 0 : next > MOST_DOWN ? MOST_DOWN : next;
    blocks = next == steps ? 0 : -SETTLE, most = 0;
    return next;
}

static void on_samples(void *context, turns *t, const int16_t *iq, int64_t first, int lost)
{
    (void)context;
    static long lost_before;
    int64_t now = first + TURNS_BLOCK;
    int part = gain_count ? now * gain_count / limit : -1;
    static int steps = FIRST_GAIN, changed;
    if (part != gain_now && part < gain_count)
        turns_gain(t, gains[gain_now = part]), changed++;
    int peak = give_to_decoder(iq, lost, now), better = gain_count ? steps : look_for_gain(steps, peak);
    if (better != steps)
        turns_gain(t, steps = better), changed++;
    if (part >= 0 && part < gain_count)
        keep(part, iq, first, peak);
    pthread_mutex_lock(&mutex);
    int64_t quiet = quiet_since < 0 ? 0 : now - quiet_since;
    if (now >= next_line) {
        turns_stats s = turns_so_far(t);
        pool_stats p = pool_get_stats(decoder);
        static pool_stats before;
        printf("%2d s: %ld good, %ld bad, %ld other; drone %ld, %ld missing, %ld our own; asked to send %d; searched %.0f %% with %.0f %% of a core, gain %d (changed %d times), loudest %d, %ld lost, %lld skipped\n", (int)(now / TURNS_RATE), good, bad, other,
               drone, missing, own, asked, 100.0 * (p.open - before.open) / (p.blocks - before.blocks + 1e-9), 100 * (p.searching - before.searching), s.gain[ANTENNA], changed, loudest, s.lost - lost_before, (long long)(p.dropped - before.dropped));
        lost_before = s.lost, loudest = 0, before = p;
        next_line += TURNS_RATE;
    }
    pthread_mutex_unlock(&mutex);
    if (wave_count && asked < MOST_SENT && quiet > QUIET && quiet < LONG && now - loud_at > QUIET && now - last_asked >= BETWEEN &&
        !turns_send(t, waves[asked % wave_count].iq, waves[asked % wave_count].count, now + TURNS_AHEAD + 2 * TURNS_BLOCK))
        sent_for[asked++] = now + TURNS_AHEAD + 2 * TURNS_BLOCK, last_asked = now, around_at = 0;
    if (now >= limit)
        own_stopped = 2;
}

int main(int argc, char **argv)
{
    char *end = "x";
    long seconds = argc > 1 ? strtol(argv[1], &end, 10) : 0;
    setvbuf(stdout, NULL, _IOLBF, 0);
    wave_count = argc - 2;
    if (*end == ':')
        do {
            char *from = end + 1;
            long g = strtol(from, &end, 10);
            if (end == from || g < 0 || g > MOST_DOWN || gain_count == MOST_GAINS)
                return fprintf(stderr, "both: up to %d gains of 0 to %d\n", MOST_GAINS, MOST_DOWN), 2;
            gains[gain_count++] = g;
        } while (*end == ',');
    if (*end || seconds < 1 || seconds > MOST_SECONDS || wave_count > MOST_WAVES)
        return fprintf(stderr, "both SECONDS[:GAIN,...] [WAVE...]: %d seconds and %d waves at most\n", MOST_SECONDS, MOST_WAVES), 2;
    for (int i = 0; i < wave_count; i++)
        if (!(waves[i].count = own_read_samples(argv[2 + i], waves[i].iq, TURNS_MOST)))
            return 2;
    if (own_read_firmware() || (wave_count && make_around()))
        return 2;
    if (gain_count) {
        if (!(kept = malloc(gain_count * sizeof *kept)))
            return perror("both"), 2;
        memset(kept, 0, gain_count * sizeof *kept); /* so that it is there when it is needed */
    }
    if (!gain_count) {
        if (!(last = malloc(GIVEN * sizeof *last)))
            return perror("both"), 2;
        memset(last, 0, GIVEN * sizeof *last);
    }
    limit = seconds * TURNS_RATE;
    turns_stats s = {0};
    /* The decoder's threads inherit this. fpvOS's has the same: DJI's programs take more than a core, and what the finder does not get to in time is lost */
    int bad_end = own_take() || own_set_power();
    if (!bad_end && setpriority(PRIO_PROCESS, 0, -15))
        printf("no priority for decoding\n");
    bad_end = bad_end || !(decoder = pool_new(-0.5e6, TURNS_RATE, 2, on_packet, NULL));
    if (!bad_end) {
        turns_plan plan = {.antenna = ANTENNA, .gain = FIRST_GAIN, .stopped = &own_stopped, .on_samples = on_samples, .context = &s};
        bad_end = turns_run(&plan, &s);
        pool_stats p = pool_get_stats(decoder);
        rx_stats w = pool_finish(decoder);
        double air = (s.blocks + 1e-9) * TURNS_BLOCK / TURNS_RATE;
        printf("searched %.0f %% of the time outside packets; cores: resample %.2f, find %.2f, demodulate %.2f, ldpc %.2f\n", 100.0 * w.open / (w.blocks + 1e-9),
               w.seconds[RX_RESAMPLE] / air, w.seconds[RX_FIND] / air, w.seconds[RX_DEMODULATE] / air, w.seconds[RX_LDPC] / air);
        printf("good=%ld bad=%ld other=%ld drone=%ld own=%ld missing=%ld lost=%ld dropped=%lld given_up=%d gain=%d,%d,%d,%d\n", good, bad, other, drone, own, missing, s.lost,
               (long long)p.dropped, p.given_up, s.gain[0], s.gain[1], s.gain[2], s.gain[3]);
    }
    if (!bad_end && gain_count)
        write_kept();
    write_remembered();
    finish_around();
    printf("%ld packets sent, %ld too late, %ld withdrawn; the drone heard %ld in all\n", s.sent, s.late, s.withdrawn, heard);
    int early = own_stopped != 2;
    if (!early)
        own_stopped = 0;
    return own_give_back() || bad_end || early;
}
