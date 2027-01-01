#include "frames.h"

#include <arm_neon.h>
#include <string.h>

enum { IQ44_30M = 6, IQ66_27M = 9, IQ88_30M = 12, IQ88_22M = 13 /* not OpenOFDM's: from our own firmware, turns.h */ };

int frame_rate(const frame_header *h)
{
    int format = h->format & 15;
    return format == IQ88_22M ? 22400000 : format == IQ66_27M ? 27000000 : format == IQ44_30M || format == IQ88_30M ? 30720000 : 0;
}

int frame_bytes(const frame_header *h)
{
    int format = h->format & 15;
    return format == IQ66_27M ? (h->samples + 1) / 2 * 3 : format >= IQ88_30M ? 2 * h->samples : h->samples;
}

void frame_unpack(const frame_header *h, const uint8_t *data, int8_t *iq)
{
    int format = h->format & 15, bytes = frame_bytes(h), at = 0;
    if (format == IQ88_30M || format == IQ88_22M) {
        memcpy(iq, data, bytes);
    } else if (format == IQ44_30M) { /* I in the high half */
        for (; at + 16 <= bytes; at += 16, iq += 32) {
            int8x16_t x = vreinterpretq_s8_u8(vld1q_u8(data + at));
            vst2q_s8(iq, ((int8x16x2_t){{vshrq_n_s8(x, 4), vshrq_n_s8(vshlq_n_s8(x, 4), 4)}}));
        }
        for (; at < bytes; at++, iq += 2)
            iq[0] = (int8_t)data[at] >> 4, iq[1] = (int8_t)(data[at] << 4) >> 4;
    } else { /* I and Q of two samples in 24 bits, the lowest first */
        for (; at + 48 <= bytes; at += 48, iq += 64) {
            uint8x16x3_t b = vld3q_u8(data + at);
            uint8x16_t i0 = vshlq_n_u8(b.val[0], 2), q0 = vorrq_u8(vshlq_n_u8(b.val[1], 4), vandq_u8(vshrq_n_u8(b.val[0], 4), vdupq_n_u8(12)));
            uint8x16_t i1 = vorrq_u8(vshlq_n_u8(b.val[2], 6), vandq_u8(vshrq_n_u8(b.val[1], 2), vdupq_n_u8(60))), q1 = b.val[2];
            vst4q_s8(iq, ((int8x16x4_t){{vshrq_n_s8(vreinterpretq_s8_u8(i0), 2), vshrq_n_s8(vreinterpretq_s8_u8(q0), 2),
                                         vshrq_n_s8(vreinterpretq_s8_u8(i1), 2), vshrq_n_s8(vreinterpretq_s8_u8(q1), 2)}}));
        }
        for (; at + 3 <= bytes; at += 3) {
            uint32_t v = data[at] | data[at + 1] << 8 | (uint32_t)data[at + 2] << 16;
            for (int k = 0; k < 4; k++, v >>= 6)
                *iq++ = (int8_t)(v << 2) >> 2;
        }
    }
}
