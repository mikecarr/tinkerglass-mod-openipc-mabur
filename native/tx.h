/* Makes one 802.11n (HT-mixed, 20 MHz) packet as mabur's ground station sends its replies: MCS 0 with LDPC, but from one antenna, so
 * without STBC. Follows tests/ht_tx.py. Only the samples: it knows nothing of a radio. */
#pragma once
#include <stdint.h>

#ifndef TX_LIMIT /* the simulated drone of the tests sends longer ones */
#define TX_LIMIT 896
#endif
enum { TX_MOST = TX_LIMIT, TX_MOST_SAMPLES = 26 * TX_MOST + 2000 }; /* bytes of a frame; the samples it takes are fewer */

void tx_make_tables(void); /* once, before anything else */

/* `frame`: the 802.11 header and what follows, without the checksum, which is added. `iq` gets pairs of samples at 20 MS/s, `level` is
 * their root mean square. Returns how many pairs, or 0 if the frame is empty or too long. */
int tx_packet(const uint8_t *frame, int length, float level, int16_t *iq);
