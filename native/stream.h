/* Takes the goggles' radio samples from OpenOFDM's IQ server (TGIQ, OpenOFDM's view/iq_capture.h) and decodes them.
 * Only a client: it opens no device and transmits nothing. It takes the samples in the mode the server starts with: asking
 * for another one made the goggles' radio stop. */
#pragma once
#include <signal.h>
#include <stdint.h>

#include "pool.h"

enum { STREAM_PORT = 47820, STREAM_KEEP_GAIN = 1000 };

typedef struct {
    double seconds, rate; /* since the first samples; samples a second lately */
    pool_stats pool;
    double cores, all;    /* used lately by this program, and by all (-1: unknown) */
    int gain;
    unsigned peak;
} stream_status;

typedef struct {
    int port, seconds, connect_seconds, threads, gain; /* connect_seconds: how long to wait for the server to be there */
    double offset_hz;
    const volatile sig_atomic_t *stopped;
    void (*on_packet)(void *, const rx_packet *);         /* on any thread, never two at once */
    void (*each_second)(void *, const stream_status *);   /* may be NULL, as the next */
    int (*tick)(void *);                                  /* at least five times a second; not 0: end */
    void *context;
} stream_plan;

typedef struct {
    int started; /* there were samples; the rest is only then filled in */
    double seconds, cores, most; /* most: cores busy with all programs, in the worst second */
    pool_stats pool;
    rx_stats rx;
} stream_result;

int stream_run(const stream_plan *, stream_result *); /* 0, or -1 with a message */
double stream_delay(int64_t end); /* seconds since the sample rx_packet.end arrived */
double stream_now(void);
long stream_free_megabytes(void); /* -1: unknown */
double stream_cpu_seconds(void);  /* used by this program so far */
double stream_cores_busy(void);   /* with all programs, since the last call; -1: unknown */
void *stream_look_at_programs(void); /* takes a while; NULL: cannot */
void stream_tell_busiest(void *);    /* prints the cores each program has used since that look, and frees it */
