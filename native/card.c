/* SPDX-License-Identifier: GPL-2.0-or-later
 * Listens to the mabur drone with a USB Wi-Fi card, and counts its packets. It only receives.
 *
 *   card [-t SECONDS] [-w SECONDS] [-c CHANNEL[,CHANNEL...]] [-s SECONDS] [-o FILE]
 *     -t: how long after the card is ready, -w: how long to wait for the card, -c: where the drone may be, -s: how long to listen on
 *     each channel until it is heard, -o: writes the packets there, for `livevideo packets`
 *
 * It goes on when the cable to the computer is pulled, as the card needs the goggles' only socket. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "card.h"

enum { MAX_SECONDS = 120, MAX_WAIT = 300, MAX_CHANNELS = 16, MAX_FILE = 24 << 20 };
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00}; /* the sender's address in mabur's packets */

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

static struct {
    pthread_mutex_t mutex; /* for all that follows */
    long good, bad, missing, others, video, bytes, written, strengths;
    long rates[28];        /* MCS 0 to 15 are 12 to 27; all others in 0 */
    double strength[2];
    int any, last_number, gone, ended, full;
    double begin;
    FILE *file;
} s = {.mutex = PTHREAD_MUTEX_INITIALIZER};

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

/* With the mutex held. The same form as live20s.packets: see play_packets() in livevideo.c */
static void record(int number, const uint8_t *body, int bytes)
{
    struct __attribute__((packed)) { uint32_t bytes; uint64_t us; uint16_t number; } h = {bytes, 1e6 * (now() - s.begin) + 1, number};
    if (!s.file || s.full)
        return;
    if (s.written + (long)sizeof h + bytes > MAX_FILE) { /* /tmp on the goggles has 32 MB */
        s.full = 1;
        return;
    }
    s.full = fwrite(&h, sizeof h, 1, s.file) != 1 || fwrite(body, 1, bytes, s.file) != (size_t)bytes;
    s.written += sizeof h + bytes;
}

static void on_frame(void *unused, const card_frame *f)
{
    (void)unused;
    const uint8_t *d = f->data;
    pthread_mutex_lock(&s.mutex);
    int head = f->bytes > 0 && d[0] == 0x88 ? 26 : 24; /* video; the OSD and the drone's status come in frames of another kind (0x40) */
    if (f->bad) {
        s.bad++; /* of anybody: the address may be wrong as well */
    } else if (f->bytes < head + 4 || (d[0] != 0x88 && d[0] != 0x40) || memcmp(d + 10, DRONE, 6)) {
        s.others++;
    } else {
        int number = (d[22] | d[23] << 8) >> 4, step = s.any ? (number - s.last_number) & 4095 : 1;
        if (step < 2048) { /* now and then one comes a little late */
            s.missing += step ? step - 1 : 0;
            s.last_number = number;
        } else if (s.missing) {
            s.missing--;
        }
        if (f->strength[0] || f->strength[1]) { /* not with every packet */
            s.strengths++;
            for (int i = 0; i < 2; i++)
                s.strength[i] += (f->strength[i] - s.strength[i]) / (s.strengths < 100 ? s.strengths : 100);
        }
        s.any = 1;
        s.good++;
        s.video += d[0] == 0x88;
        s.bytes += f->bytes;
        s.rates[f->rate >= 12 && f->rate < 28 ? f->rate : 0]++;
        record(number, d + head, f->bytes - head - 4);
    }
    pthread_mutex_unlock(&s.mutex);
}

static void *listen_to_card(void *unused)
{
    (void)unused;
    int r = card_listen(on_frame, NULL);
    pthread_mutex_lock(&s.mutex);
    s.gone = r != 0;
    s.ended = 1;
    pthread_mutex_unlock(&s.mutex);
    return NULL;
}

static void say(double t, int channel)
{
    pthread_mutex_lock(&s.mutex);
    printf("%5.1f s: channel %d; %ld good, %ld missing, %ld bad, %ld of others; %ld kB; strength %.0f, %.0f\n", t, channel, s.good, s.missing,
           s.bad, s.others, s.bytes / 1000, s.strength[0], s.strength[1]);
    pthread_mutex_unlock(&s.mutex);
    fflush(stdout);
}

static int read_channels(const char *text, int *channels)
{
    int count = 0;
    for (char *end;; text = end + 1) {
        long c = strtol(text, &end, 10);
        if (end == text || c < 1 || c > 177 || count == MAX_CHANNELS || (*end && *end != ','))
            return 0;
        channels[count++] = c;
        if (!*end)
            return count;
    }
}

int main(int argc, char **argv)
{
    int seconds = 20, wait = 120, channels[MAX_CHANNELS], count = read_channels("144,136,112,64", channels), at = 0, c, r;
    double each = 2;
    const char *file = NULL;
    while ((c = getopt(argc, argv, "t:w:c:s:o:")) != -1)
        switch (c) {
        case 't': seconds = atoi(optarg); break;
        case 'w': wait = atoi(optarg); break;
        case 'c': count = read_channels(optarg, channels); break;
        case 's': each = atof(optarg); break;
        case 'o': file = optarg; break;
        default: count = 0;
        }
    if (optind != argc || !count || seconds < 1 || seconds > MAX_SECONDS || wait < 0 || wait > MAX_WAIT || each <= 0)
        return fprintf(stderr, "card [-t SECONDS] [-w SECONDS] [-c CHANNEL,...] [-s SECONDS] [-o FILE]\n"), 2;
    signal(SIGHUP, SIG_IGN), signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, stop), signal(SIGINT, stop);
    alarm(wait + seconds + 60); /* whatever hangs */

    char why[200] = "", folder[512];
    snprintf(folder, sizeof folder, "%s", argv[0]);
    char *slash = strrchr(folder, '/');
    strcpy(slash ? slash : folder, slash ? "" : ".");
    double start = now();
    while ((r = card_open(folder, channels[0], why, sizeof why)) == 1 && !stopped && now() - start < wait)
        usleep(200000);
    if (r)
        return printf("%s\n", why), 1;
    printf("the card is ready after %.1f s\n", now() - start);
    fflush(stdout);
    if (file && !(s.file = fopen(file, "wb")))
        perror(file);

    pthread_t thread;
    s.begin = now();
    if (pthread_create(&thread, NULL, listen_to_card, NULL))
        return card_close(), 1;
    double tuned = s.begin, next = s.begin + 1, t;
    int ended = 0, heard = 0;
    while (!stopped && !ended && (t = now()) < s.begin + seconds) {
        usleep(20000);
        pthread_mutex_lock(&s.mutex);
        ended = s.ended, heard = s.good > 0;
        pthread_mutex_unlock(&s.mutex);
        if (t >= next) {
            say(t - s.begin, channels[at]);
            next += 1;
        }
        if (!heard && !ended && count > 1 && t - tuned >= each) {
            at = (at + 1) % count;
            if (card_tune(channels[at]))
                printf("could not go to channel %d\n", channels[at]);
            tuned = now();
        }
    }
    double end = now();
    card_stop();
    pthread_join(thread, NULL);
    card_close();
    if (s.file && fclose(s.file))
        s.full = 1;
    if (s.gone)
        printf("the card is gone\n");
    if (s.full)
        printf("not all packets are in the file\n");
    printf("speeds:");
    for (int i = 12; i < 28; i++)
        if (s.rates[i])
            printf(" MCS%d %ld", i - 12, s.rates[i]);
    printf(", other %ld\ngood=%ld video=%ld missing=%ld bad=%ld others=%ld kbit_s=%.0f strength_a=%.0f strength_b=%.0f channel=%d\n", s.rates[0],
           s.good, s.video, s.missing, s.bad, s.others, s.bytes * 8e-3 / (end - s.begin), s.strength[0], s.strength[1], channels[at]);
    fflush(stdout);
    return s.gone || !s.good;
}
