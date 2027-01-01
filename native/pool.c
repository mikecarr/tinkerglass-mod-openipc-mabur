#include "pool.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum {
    DECODERS = 8,
    PACKETS = 32,       /* found and not reported yet, at most */
    PATIENCE = POOL_FRAMES / 4, /* with more frames waiting than this, packets are given up rather than waited for */
    LONGEST_GAP = 2000, /* frames; if more seem to be missing the stream has started again */
};

typedef struct { frame_header head; int64_t lost; } entry; /* lost: samples missing before it */
typedef struct {
    rx_job *job;        /* to be decoded, or NULL */
    rx_packet packet;
    uint8_t psdu[8192];
    int done;
} place;

struct pool {
    void (*on_packet)(void *, const rx_packet *);
    void *context;
    pthread_mutex_t mutex, out;     /* `out` is for reporting; never taken with `mutex` held */
    pthread_cond_t frame, found, room;
    int finished, all_found, taking; /* taking: the next frame has a place in `data` */
    uint8_t (*data)[FRAME_BYTES], *spare;
    entry entries[POOL_FRAMES];
    int64_t head, tail;              /* frames: the next to come, the oldest not finished with */
    int next_seq, last_samples;
    pool_stats stats;

    place places[PACKETS];
    int64_t filled, taken, reported; /* packets: found, taken by a decoder, reported */
    rx_job *spare_jobs[PACKETS + DECODERS + 1];
    int spare_count;

    rx *rx;
    int decoders, finder_runs, decoders_run;
    pthread_t finder, threads[DECODERS];
    rx_work *work[DECODERS];
    int8_t iq[2 * FRAME_SAMPLES + 128];
};

/* Report what is done, up to the first packet that is not. */
static void report(pool *p)
{
    pthread_mutex_lock(&p->out);
    for (;;) {
        pthread_mutex_lock(&p->mutex);
        place *next = &p->places[p->reported % PACKETS];
        int ready = p->reported < p->filled && next->done;
        pthread_mutex_unlock(&p->mutex);
        if (!ready)
            break;
        p->on_packet(p->context, &next->packet);
        pthread_mutex_lock(&p->mutex);
        next->done = 0;
        p->reported++;
        pthread_cond_signal(&p->room);
        pthread_mutex_unlock(&p->mutex);
    }
    pthread_mutex_unlock(&p->out);
}

/* The finder's place for the next packet, or NULL if it has to be given up. Leaves the mutex held. */
static place *next_place(pool *p)
{
    pthread_mutex_lock(&p->mutex);
    while (p->filled - p->reported == PACKETS && (p->finished || p->head - p->tail <= PATIENCE))
        pthread_cond_wait(&p->room, &p->mutex);
    if (p->filled - p->reported == PACKETS)
        return p->stats.given_up++, NULL;
    return &p->places[p->filled % PACKETS];
}

static rx_job *on_job(void *context, rx_job *job)
{
    pool *p = context;
    place *q = next_place(p);
    if (q) {
        q->job = job;
        p->filled++;
        job = p->spare_jobs[--p->spare_count];
        pthread_cond_signal(&p->found);
    }
    pthread_mutex_unlock(&p->mutex);
    return job;
}

/* One that cannot be decoded. */
static void on_other(void *context, const rx_packet *packet)
{
    pool *p = context;
    place *q = next_place(p);
    if (q)
        q->job = NULL, q->packet = *packet, q->done = 1, p->filled++;
    pthread_mutex_unlock(&p->mutex);
    report(p);
}

static void *find(void *argument)
{
    pool *p = argument;
    for (;;) {
        pthread_mutex_lock(&p->mutex);
        while (p->tail == p->head && !p->finished)
            pthread_cond_wait(&p->frame, &p->mutex);
        int end = p->tail == p->head;
        entry e = p->entries[p->tail % POOL_FRAMES];
        pthread_mutex_unlock(&p->mutex);
        if (end)
            break;
        for (int64_t left = e.lost; left > 0; left -= 1 << 30)
            rx_push_silence(p->rx, left < 1 << 30 ? left : 1 << 30);
        frame_unpack(&e.head, p->data[p->tail % POOL_FRAMES], p->iq);
        rx_push_raw(p->rx, p->iq, e.head.samples, e.head.shift);
        rx_stats s = rx_get_stats(p->rx);
        pthread_mutex_lock(&p->mutex);
        p->stats.blocks = s.blocks, p->stats.open = s.open, p->stats.searching = s.seconds[RX_RESAMPLE] + s.seconds[RX_FIND];
        p->tail++;
        pthread_mutex_unlock(&p->mutex);
    }
    rx_finish(p->rx);
    pthread_mutex_lock(&p->mutex);
    p->all_found = 1;
    pthread_cond_broadcast(&p->found);
    pthread_mutex_unlock(&p->mutex);
    return NULL;
}

typedef struct { pool *pool; rx_work *work; } decoder;

static void *decode(void *argument)
{
    decoder d = *(decoder *)argument;
    pool *p = d.pool;
    free(argument);
    for (;;) {
        pthread_mutex_lock(&p->mutex);
        place *q = NULL;
        while (!q) {
            if (p->taken < p->reported) /* those that need no decoding may be gone already, and their places used again */
                p->taken = p->reported;
            while (p->taken < p->filled && !p->places[p->taken % PACKETS].job)
                p->taken++;
            if (p->taken < p->filled)
                q = &p->places[p->taken++ % PACKETS];
            else if (p->all_found)
                break;
            else
                pthread_cond_wait(&p->found, &p->mutex);
        }
        pthread_mutex_unlock(&p->mutex);
        if (!q)
            return NULL;

        rx_do(d.work, q->job);
        q->packet = *rx_job_packet(q->job);
        memcpy(q->psdu, q->packet.psdu, q->packet.length);
        q->packet.psdu = q->psdu;

        pthread_mutex_lock(&p->mutex);
        p->spare_jobs[p->spare_count++] = q->job;
        q->job = NULL, q->done = 1;
        pthread_mutex_unlock(&p->mutex);
        report(p);
    }
}

/* Ends the threads and frees everything. */
static rx_stats end(pool *p)
{
    rx_stats sum = {0};
    pthread_mutex_lock(&p->mutex);
    p->finished = 1;
    p->all_found = !p->finder_runs;
    pthread_cond_broadcast(&p->frame), pthread_cond_broadcast(&p->found), pthread_cond_broadcast(&p->room);
    pthread_mutex_unlock(&p->mutex);
    if (p->finder_runs)
        pthread_join(p->finder, NULL);
    for (int i = 0; i < p->decoders_run; i++)
        pthread_join(p->threads[i], NULL);
    if (p->rx)
        sum = rx_get_stats(p->rx);
    for (int i = 0; i < p->decoders; i++) {
        if (p->work[i])
            rx_add_stats(&sum, rx_work_stats(p->work[i]));
        rx_work_free(p->work[i]);
    }
    while (p->spare_count)
        rx_job_free(p->spare_jobs[--p->spare_count]);
    rx_free(p->rx);
    pthread_mutex_destroy(&p->mutex), pthread_mutex_destroy(&p->out);
    pthread_cond_destroy(&p->frame), pthread_cond_destroy(&p->found), pthread_cond_destroy(&p->room);
    free(p->data), free(p->spare), free(p);
    return sum;
}

pool *pool_new(double offset_hz, int raw_rate, int decoders, void (*on_packet)(void *, const rx_packet *), void *context)
{
    pool *p = calloc(1, sizeof *p);
    if (!p)
        return NULL;
    p->on_packet = on_packet, p->context = context, p->next_seq = -1;
    p->data = malloc(sizeof *p->data * POOL_FRAMES), p->spare = malloc(FRAME_BYTES);
    pthread_mutex_init(&p->mutex, NULL), pthread_mutex_init(&p->out, NULL);
    pthread_cond_init(&p->frame, NULL), pthread_cond_init(&p->found, NULL), pthread_cond_init(&p->room, NULL);
    p->decoders = decoders < 1 ? 1 : decoders > DECODERS ? DECODERS : decoders;
    p->rx = raw_rate ? rx_new(offset_hz, raw_rate, on_other, on_job, p) : NULL;
    int ok = p->data && p->spare && p->rx;
    for (int i = 0; ok && i < PACKETS + p->decoders; i++) /* their memory is only used as far as packets fill it */
        ok = (p->spare_jobs[i] = rx_job_new()) && ++p->spare_count;
    for (int i = 0; ok && i < p->decoders; i++)
        ok = (p->work[i] = rx_work_new()) != NULL;
    for (int i = 0; ok && i < p->decoders; i++) {
        decoder *d = malloc(sizeof *d);
        if ((ok = d != NULL)) {
            *d = (decoder){p, p->work[i]};
            ok = pthread_create(&p->threads[i], NULL, decode, d) == 0;
            p->decoders_run += ok;
            if (!ok)
                free(d);
        }
    }
    ok = ok && pthread_create(&p->finder, NULL, find, p) == 0;
    p->finder_runs = ok;
    return ok ? p : (end(p), NULL);
}

uint8_t *pool_room(pool *p)
{
    pthread_mutex_lock(&p->mutex);
    p->taking = p->head - p->tail < POOL_FRAMES;
    uint8_t *room = p->taking ? p->data[p->head % POOL_FRAMES] : p->spare;
    pthread_mutex_unlock(&p->mutex);
    return room;
}

void pool_frame(pool *p, const frame_header *h)
{
    pthread_mutex_lock(&p->mutex);
    /* A frame dropped here or by the sender shows as a gap in the numbers before the next one taken. */
    if (p->taking) {
        int missing = p->next_seq < 0 ? 0 : (uint16_t)(h->seq - p->next_seq);
        if (missing > LONGEST_GAP)
            missing = 0, p->stats.restarts++;
        int64_t dropped = (int64_t)missing * p->last_samples;
        p->stats.dropped += dropped;
        p->stats.radio_lost += h->lost;
        p->stats.samples += h->samples;
        p->entries[p->head++ % POOL_FRAMES] = (entry){*h, dropped + h->lost};
        p->last_samples = h->samples, p->next_seq = (uint16_t)(h->seq + 1);
        if (p->head - p->tail > p->stats.most_waiting)
            p->stats.most_waiting = p->head - p->tail;
        pthread_cond_signal(&p->frame);
        pthread_cond_signal(&p->room); /* the finder may have waited long enough */
    }
    pthread_mutex_unlock(&p->mutex);
}

pool_stats pool_get_stats(pool *p)
{
    pthread_mutex_lock(&p->mutex);
    pool_stats s = p->stats;
    s.waiting = p->head - p->tail;
    pthread_mutex_unlock(&p->mutex);
    return s;
}

rx_stats pool_finish(pool *p) { return end(p); }
