#include "air.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "turns.h"

enum { REMEMBER = 100 /* blocks */, MOST_DOWN = 40, TOO_LOUD = 1500 /* the radio is overdriven from about 1800 */, TOO_QUIET = 400, SETTLE = 40, WINDOW = 200, PATIENCE = 5 };
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00};
static int64_t loud_at;

int64_t air_loud_at(void) { return loud_at; }

/* Feedback, search and requests for repeats (T_RCF, T_DISC, T_NACK) go to the drone only. We have the same sender address and hear ourselves at times */
static int is_ours(const uint8_t *b, int length)
{
    return length >= 4 && !memcmp(b, "CR\x14", 3) && (b[3] == 1 || b[3] == 2 || b[3] == 7);
}

int air_sender(const rx_packet *p)
{
    if (p->status != RX_GOOD || p->length < 28 || memcmp(p->psdu + 10, DRONE, 6))
        return AIR_OTHER;
    return is_ours(p->psdu + 24, p->length - 28) ? AIR_US : AIR_DRONE;
}

/* The radio adds a constant to I and to Q that depends on the gain and drifts, up to half as large as the signal. Without it: the average of about
 * the last 4 blocks goes. */
static const int16_t *without_constant(const int16_t *iq)
{
    static int16_t out[2 * TURNS_BLOCK];
    static float constant[2];
    static int known;
    int64_t sum[2] = {0};
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        sum[i & 1] += iq[i];
    for (int k = 0; k < 2; k++)
        constant[k] += (sum[k] / (float)TURNS_BLOCK - constant[k]) / (known ? 4 : 1);
    known = 1;
    int less[2] = {lrintf(constant[0]), lrintf(constant[1])};
    for (int i = 0; i < 2 * TURNS_BLOCK; i++) {
        int x = iq[i] - less[i & 1];
        out[i] = x > INT16_MAX ? INT16_MAX : x < INT16_MIN ? INT16_MIN : x;
    }
    return out;
}

/* The decoder takes 8 bits: as few as possible are cut off, by the loudest of the last blocks */
int air_give(pool *decoder, const int16_t *iq, int lost, int64_t now, frame_header *head, const int8_t **given)
{
    static int peaks[REMEMBER], at;
    static uint16_t number;
    int peak = 0, most = 0, shift = 0;
    iq = without_constant(iq);
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        peak = abs(iq[i]) > peak ? abs(iq[i]) : peak;
    peaks[at++ % REMEMBER] = peak;
    for (int i = 0; i < REMEMBER; i++)
        most = peaks[i] > most ? peaks[i] : most;
    if (peak > most / 4)
        loud_at = now;
    while (most >> shift > 127)
        shift++;
    int8_t *out = (int8_t *)pool_room(decoder);
    for (int i = 0; i < 2 * TURNS_BLOCK; i++)
        out[i] = iq[i] >> shift;
    frame_header h = {FRAME_MAGIC, number++, 13, shift, TURNS_BLOCK, most >> shift, lost};
    *head = h, *given = out; /* until the next call */
    pool_frame(decoder, &h);
    return peak;
}

/* Too loud is changed after 0.1 s (WINDOW blocks), too quiet only after PATIENCE times that. After a change the first SETTLE blocks do not count. */
int air_gain(int steps, int peak)
{
    static int blocks = -SETTLE, most, quiet_windows;
    if (++blocks <= 0)
        return steps;
    most = peak > most ? peak : most;
    if (blocks < WINDOW)
        return steps;
    int next = steps;
    quiet_windows = most < TOO_QUIET ? quiet_windows + 1 : 0;
    if (most > TOO_LOUD)
        next = steps + 3;
    else if (quiet_windows == PATIENCE)
        next = steps - 2, quiet_windows = 0;
    next = next < 0 ? 0 : next > MOST_DOWN ? MOST_DOWN : next;
    blocks = next == steps ? 0 : -SETTLE, most = 0;
    return next;
}
