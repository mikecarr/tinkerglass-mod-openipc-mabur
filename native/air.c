#include "air.h"

#include <arm_neon.h>
#include <math.h>
#include <string.h>

#include "turns.h"

enum { REMEMBER = 100 /* blocks */, MOST_DOWN = 40, TOO_LOUD = 1500 /* the radio is overdriven from about 1800 */, TOO_QUIET = 400, SETTLE = 40, WINDOW = 200, PATIENCE = 5 };
static const uint8_t DRONE[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00};
static int64_t loud_at;
_Static_assert(TURNS_BLOCK % 8 == 0, "the loops below take 8 samples at a time");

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
static const int16_t *without_constant(const int16_t *iq, int *peak)
{
    static int16_t out[2 * TURNS_BLOCK];
    static float constant[2];
    static int known;
    int64x2_t sums[2] = {vdupq_n_s64(0), vdupq_n_s64(0)};
    for (int i = 0; i < 2 * TURNS_BLOCK; i += 16) {
        int16x8x2_t x = vld2q_s16(iq + i);
        for (int k = 0; k < 2; k++)
            sums[k] = vpadalq_s32(sums[k], vpaddlq_s16(x.val[k]));
    }
    for (int k = 0; k < 2; k++)
        constant[k] += (vaddvq_s64(sums[k]) / (float)TURNS_BLOCK - constant[k]) / (known ? 4 : 1);
    known = 1;
    int16x8_t less = vdupq_n_s16(lrintf(constant[0])), most = vdupq_n_s16(0), least = most;
    less = vtrn1q_s16(less, vdupq_n_s16(lrintf(constant[1])));
    for (int i = 0; i < 2 * TURNS_BLOCK; i += 8) {
        int16x8_t x = vqsubq_s16(vld1q_s16(iq + i), less);
        most = vmaxq_s16(most, x), least = vminq_s16(least, x);
        vst1q_s16(out + i, x);
    }
    *peak = vmaxvq_s16(most) > -vminvq_s16(least) ? vmaxvq_s16(most) : -vminvq_s16(least);
    return out;
}

/* The decoder takes 8 bits: as few as possible are cut off, by the loudest of the last blocks */
int air_give(pool *decoder, const int16_t *iq, int lost, int64_t now, frame_header *head, const int8_t **given)
{
    static int peaks[REMEMBER], at;
    static uint16_t number;
    int peak = 0, most = 0, shift = 0;
    iq = without_constant(iq, &peak);
    peaks[at++ % REMEMBER] = peak;
    for (int i = 0; i < REMEMBER; i++)
        most = peaks[i] > most ? peaks[i] : most;
    if (peak > most / 4)
        loud_at = now;
    while (most >> shift > 127)
        shift++;
    int8_t *out = (int8_t *)pool_room(decoder);
    for (int i = 0; i < 2 * TURNS_BLOCK; i += 16)
        vst1q_s8(out + i, vcombine_s8(vmovn_s16(vshlq_s16(vld1q_s16(iq + i), vdupq_n_s16(-shift))), vmovn_s16(vshlq_s16(vld1q_s16(iq + i + 8), vdupq_n_s16(-shift)))));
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
