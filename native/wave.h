/* The samples for turns_send() of one packet as in tx.h: at 24 MS/s, 10 us after the start, and 500 kHz lower, as the radio's middle is that much
 * above the channel's. As make_single() of ../loopback.py does it. */
#pragma once
#include <stdint.h>

enum { WAVE_MOST = 4096 }; /* pairs, which are 171 us and leave room for frames of 101 bytes */

/* Returns how many pairs, a multiple of 1024, or 0 if the frame takes too long. Call tx_make_tables() before. From one thread at a time. */
int wave_make(const uint8_t *frame, int length, int16_t *iq);
