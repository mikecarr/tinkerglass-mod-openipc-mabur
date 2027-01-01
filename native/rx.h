/* Finds and decodes 802.11n (HT-mixed, 20 MHz) packets in a stream of samples. Follows ht/receiver.py. */
#pragma once
#include <stdint.h>

enum { RX_GOOD, RX_BAD_CHECKSUM, RX_UNSUPPORTED, RX_CUT_SHORT };
enum { RX_RESAMPLE, RX_FIND, RX_DEMODULATE, RX_LDPC, RX_STAGES };

typedef struct {
    int64_t start; /* sample (20 MS/s) of the first long training symbol */
    int64_t end;   /* where the search goes on */
    float cfo_hz;
    int mcs, length, ldpc, stbc, status;
    const uint8_t *psdu; /* length bytes, valid during the callback; NULL if not decoded */
} rx_packet;

typedef struct rx rx;
typedef struct rx_job rx_job;   /* a packet found, still to be decoded */
typedef struct rx_work rx_work; /* what decoding needs */

/* `offset_hz` is where the signal's centre lies in the samples, `raw_rate` 30.72, 27 or 22.4 MS/s, or 0 for rx_push_20m.
 * Without `hand_over` every packet is decoded and goes to on_packet. With it, on_packet only gets those that cannot be;
 * the others go to hand_over as jobs for rx_do, on any thread, and it returns another job to fill. A job must not be
 * used after rx_free. Call rx_new from one thread at a time; after that each rx may have its own. */
rx *rx_new(double offset_hz, int raw_rate, void (*on_packet)(void *, const rx_packet *),
           rx_job *(*hand_over)(void *, rx_job *), void *context);
void rx_free(rx *);
void rx_push_raw(rx *, const int8_t *iq, int samples, int shift); /* as in .iqp frames */
void rx_push_silence(rx *, int samples);                          /* lost raw samples */
void rx_push_20m(rx *, const float *iq, int samples);
void rx_finish(rx *); /* no more samples */

rx_job *rx_job_new(void);
void rx_job_free(rx_job *);
rx_packet *rx_job_packet(rx_job *);
rx_work *rx_work_new(void); /* one for each thread */
void rx_work_free(rx_work *);
void rx_do(rx_work *, rx_job *); /* completes the job's packet; its psdu is in the rx_work */

/* For speed tests. */
void rx_set_min_rounds(rx *, int rounds);
typedef struct { double seconds[RX_STAGES]; long candidates, headers, codewords, rounds, blocks, open; } rx_stats; /* open: blocks searched, of all */
rx_stats rx_get_stats(const rx *);
const rx_stats *rx_work_stats(const rx_work *);
void rx_add_stats(rx_stats *sum, const rx_stats *);
