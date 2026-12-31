/* SPDX-License-Identifier: GPL-2.0-or-later
 * The USB Wi-Fi card, for card.c. card_usb.cpp has the real one, tests/fake_card.c one for the tests. */
#pragma once
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const uint8_t *data; /* the frame from its header to its checksum */
    int bytes, bad;      /* bad: the checksum is wrong */
    int rate;            /* as the card gives it: 12 to 27 are MCS 0 to 15 */
    int strength[2];     /* of the two antennas, as the card gives it: more is better */
} card_frame;

/* 0: ready, 1: no card there, -1: there is one, but it does not work; `why` says more. Sends nothing. */
int card_open(const char *lock_folder, int channel, char *why, int size);
int card_listen(void (*on_frame)(void *, const card_frame *), void *context); /* until card_stop(): 0; -1: the card is gone */
int card_tune(int channel); /* while it listens; 0: done */
void card_stop(void);
void card_close(void);      /* after card_listen() has returned */

#ifdef __cplusplus
}
#endif
