/* The goggles' own radio as a two-way link to the mabur drone, with fpvOS's firmware (own.h, turns.h): on channel 161 and with -4 dBm only (power.h).
 * It sends between the drone's pictures, and only while it hears the drone. */
#pragma once
#include <stdint.h>

#include "rx.h"

typedef struct {
    long heard, others;           /* whole packets of the drone's, and the rest */
    long sent, late, withdrawn;   /* as in turns.h */
    long too_old, too_long;       /* packets that found no pause in time, and those that are too long for the radio */
    long lost;                    /* samples the radio lost */
    long long dropped;            /* samples the decoder was too slow for */
    int gain, pause_ms;           /* the shortest of the last pauses between pictures */
    double seconds, receiving;    /* since the first sample; of a core, for taking the samples and sending */
    double decoding[RX_STAGES];   /* and for the decoder, as in rx.h: after radio_close() */
} radio_stats;

/* Takes the radio from DJI's software, which takes some seconds. on_packet: the drone's whole packets, from any thread but never two at once.
 * 0, or -1 and says why. radio_close() has to follow in any case. Once in a program. */
int radio_open(void (*on_packet)(void *, const rx_packet *), void *context);
int radio_send(const uint8_t *frame, int length); /* without its checksum; it goes out in the next pause. -1: it cannot */
int radio_running(void);
radio_stats radio_get_stats(void);
int radio_close(void); /* 0: DJI's radio is back */
int radio_stock(void); /* the same for another program, which did not do so itself */
