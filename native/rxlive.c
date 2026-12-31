/* Receives live on the goggles and counts packets: rxlive [-t SECONDS] [-w THREADS] [-g GAIN_DB] [-o PACKETS] [-p PORT]
 *
 * OpenOFDM's "IQ stream" page must be open: OpenOFDM starts the radio, sends its samples to this program over the goggles'
 * own loopback, and gives the radio back to DJI's software when the page is closed. See stream.h. */
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "stream.h"

enum { MAX_SECONDS = 120, MAX_FILE = 8 << 20 }; /* the goggles' temporary memory is small */
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00}; /* the sender's address in mabur's packets */

typedef struct {
    pthread_mutex_t mutex;
    long good, bad, other, drone, missing;
    int last_number;
    FILE *out;
    long written;
} counts;

static volatile sig_atomic_t stopped;
static void stop(int signal) { (void)signal; stopped = 1; }

static void on_packet(void *context, const rx_packet *p)
{
    counts *c = context;
    pthread_mutex_lock(&c->mutex);
    if (p->status != RX_GOOD) {
        *(p->status == RX_BAD_CHECKSUM ? &c->bad : &c->other) += 1;
    } else {
        c->good++;
        if (p->length >= 28 && !memcmp(p->psdu + 10, DRONE, 6)) {
            int number = (p->psdu[22] | p->psdu[23] << 8) >> 4;
            int step = c->drone++ ? (number - c->last_number) & 4095 : 1;
            if (step < 2048) { /* now and then one comes a little late */
                c->missing += step ? step - 1 : 0;
                c->last_number = number;
            } else if (c->missing) {
                c->missing--;
            }
        }
        struct __attribute__((packed)) { uint64_t start; float cfo; uint16_t length; uint8_t mcs, ldpc, stbc, status, pad[2]; }
            head = {p->start, p->cfo_hz, p->length, p->mcs, p->ldpc, p->stbc, p->status, {0}};
        if (c->out && c->written + (long)sizeof head + p->length <= MAX_FILE) {
            fwrite(&head, sizeof head, 1, c->out);
            fwrite(p->psdu, 1, p->length, c->out);
            c->written += sizeof head + p->length;
        }
    }
    pthread_mutex_unlock(&c->mutex);
}

static void each_second(void *context, const stream_status *s)
{
    counts *c = context;
    pthread_mutex_lock(&c->mutex);
    printf("%5.1f s: %.2f MS/s, %ld good, %ld bad, %ld missing; dropped %lld, given up %d; waiting %d of %d; "
           "cores %.2f, all programs %.2f; %ld MB free; gain %d, peak %u\n",
           s->seconds, s->rate / 1e6, c->good, c->bad, c->missing, (long long)s->pool.dropped, s->pool.given_up, s->pool.most_waiting,
           POOL_FRAMES, s->cores, s->all, stream_free_megabytes(), s->gain, s->peak);
    pthread_mutex_unlock(&c->mutex);
    fflush(stdout);
}

int main(int argc, char **argv)
{
    int seconds = 20, threads = 2, gain = STREAM_KEEP_GAIN, port = STREAM_PORT, c;
    static counts count = {.mutex = PTHREAD_MUTEX_INITIALIZER};
    while ((c = getopt(argc, argv, "t:w:g:o:p:")) != -1)
        switch (c) {
        case 't': seconds = atoi(optarg); break;
        case 'w': threads = atoi(optarg); break;
        case 'g': gain = atoi(optarg); break;
        case 'p': port = atoi(optarg); break;
        case 'o':
            if (!(count.out = fopen(optarg, "wb")))
                return perror(optarg), 1;
            break;
        default: return 2;
        }
    seconds = seconds < 1 ? 1 : seconds > MAX_SECONDS ? MAX_SECONDS : seconds;
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, stop), signal(SIGTERM, stop), signal(SIGHUP, stop);
    alarm(seconds + 20); /* whatever happens */

    stream_plan plan = {.port = port, .seconds = seconds, .threads = threads, .gain = gain, .offset_hz = -0.5e6, .stopped = &stopped,
                        .on_packet = on_packet, .each_second = each_second, .context = &count};
    stream_result r;
    int result = stream_run(&plan, &r) != 0;
    if (r.started) {
        const rx_stats *x = &r.rx;
        printf("cores: resample %.2f, find %.2f, demodulate %.2f, ldpc %.2f; %ld looks, %ld headers\n", x->seconds[RX_RESAMPLE] / r.seconds,
               x->seconds[RX_FIND] / r.seconds, x->seconds[RX_DEMODULATE] / r.seconds, x->seconds[RX_LDPC] / r.seconds, x->candidates, x->headers);
        printf("seconds=%.1f good=%ld bad=%ld other=%ld drone=%ld missing=%ld radio_lost=%lld dropped=%lld given_up=%d restarts=%d "
               "waiting=%d cores=%.2f all=%.2f\n",
               r.seconds, count.good, count.bad, count.other, count.drone, count.missing, (long long)r.pool.radio_lost,
               (long long)r.pool.dropped, r.pool.given_up, r.pool.restarts, r.pool.most_waiting, r.cores, r.most);
    }
    if (count.out && fclose(count.out))
        perror("writing packets"), result = 1;
    return result;
}
