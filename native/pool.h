/* Decodes frames of samples on several threads: one finds the packets, the others each decode a whole one. Packets come
 * out in order. */
#pragma once
#include "frames.h"
#include "rx.h"

typedef struct {
    int64_t samples, radio_lost, dropped; /* raw: received; lost before us; not taken, as the finder was behind */
    int waiting;                          /* frames */
    int restarts, most_waiting;           /* most frames waiting at once, of POOL_FRAMES */
    int given_up;                         /* packets found but not decoded, as the decoders were behind */
    long blocks, open;                    /* the finder's, as in rx_stats */
    double searching;                     /* seconds of a core it had for it */
} pool_stats;

enum { POOL_FRAMES = 256 };

typedef struct pool pool;

/* `decoders` threads and the finder. on_packet runs on any of them, never on two at once. NULL if out of memory or the
 * rate is not supported. */
pool *pool_new(double offset_hz, int raw_rate, int decoders, void (*on_packet)(void *, const rx_packet *), void *context);
uint8_t *pool_room(pool *);                    /* where to put the next frame's samples, FRAME_BYTES; never waits */
void pool_frame(pool *, const frame_header *); /* they are there */
pool_stats pool_get_stats(pool *);
rx_stats pool_finish(pool *); /* decodes what is left and frees everything */
