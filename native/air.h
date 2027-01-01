/* What both.c and radio.c share: from the blocks of turns.h to the decoder, and what they show. For one radio, and only from its thread. */
#pragma once
#include <stdint.h>

#include "pool.h"

enum { AIR_FIRST_GAIN = 24 };
enum { AIR_OTHER, AIR_DRONE, AIR_US };

/* Gives a block to the decoder in 8 bits; what it got is in `head` and `given` until the next call. `now`: the sample after the block.
 * Returns the highest value in it, without the constant that the radio adds. */
int air_give(pool *, const int16_t *iq, int lost, int64_t now, frame_header *head, const int8_t **given);
int64_t air_loud_at(void); /* the end of the last block with something at least a quarter as high as the highest of the last 50 ms: it may be the drone, unreadable */
int air_gain(int steps, int peak); /* looks for a gain and leaves it: the next one, in steps as in turns.h. After each block */
int air_sender(const rx_packet *); /* any thread */
