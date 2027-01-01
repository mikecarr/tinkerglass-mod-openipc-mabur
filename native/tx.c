#include "tx.h"

#include <math.h>
#include <string.h>

#include "ldpc.h"

enum { NFFT = 64, CP = 16, BITS = 52 /* in a symbol */, MOST_SYMBOLS = TX_MOST / 3, SEED = 0x5d };

typedef struct { float re, im; } cf;
typedef struct { cf tone[NFFT]; int used; } spectrum;

static const int8_t L_LTF[53] = { /* tones -26 to 26 */
    1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 0,
    1, -1, -1, 1, 1, -1, 1, -1, 1, -1, -1, -1, -1, -1, 1, 1, -1, -1, 1, -1, 1, -1, 1, 1, 1, 1};
static const int8_t STF[12] = {1, -1, 1, -1, -1, 1, -1, -1, 1, 1, 1, 1}; /* tones -24 to 24 in steps of 4, without 0 */
static const int8_t PILOTS[4] = {-21, -7, 7, 21}, PILOT_SIGNS[4] = {1, 1, 1, -1};

static cf turn[NFFT];
static int8_t polarity[127];
static uint32_t crc_table[256];

/* The scrambler's next bit */
static int scramble(int *state)
{
    int bit = (*state >> 6 ^ *state >> 3) & 1;
    *state = (*state << 1 | bit) & 127;
    return bit;
}

void tx_make_tables(void)
{
    ldpc_make_tables();
    for (int i = 0; i < NFFT; i++)
        turn[i] = (cf){cos(2 * M_PI * i / NFFT), sin(2 * M_PI * i / NFFT)};
    for (int i = 0, state = 127; i < 127; i++)
        polarity[i] = scramble(&state) ? -1 : 1;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t v = i;
        for (int k = 0; k < 8; k++)
            v = v >> 1 ^ (v & 1 ? 0xedb88320 : 0);
        crc_table[i] = v;
    }
}

static void set(spectrum *s, int tone, float re, float im) { s->tone[tone & (NFFT - 1)] = (cf){re, im}, s->used++; }

/* Writes `count` samples, from `before` samples before the symbol's start on; it repeats itself. */
static int16_t *play(const spectrum *s, int before, int count, float level, int16_t *out)
{
    cf wave[NFFT];
    level /= sqrtf(s->used);
    for (int i = 0; i < NFFT; i++) {
        cf sum = {0, 0};
        for (int k = 0; k < NFFT; k++) {
            cf t = turn[i * k % NFFT], v = s->tone[k];
            sum.re += v.re * t.re - v.im * t.im;
            sum.im += v.re * t.im + v.im * t.re;
        }
        wave[i] = sum;
    }
    for (int i = 0; i < count; i++) {
        cf v = wave[(i - before) & (NFFT - 1)];
        *out++ = lrintf(fmaxf(-32767, fminf(32767, v.re * level)));
        *out++ = lrintf(fmaxf(-32767, fminf(32767, v.im * level)));
    }
    return out;
}

static void pilots(spectrum *s, int first, int number)
{
    for (int i = 0; i < 4; i++)
        set(s, PILOTS[i], PILOT_SIGNS[(first + i) % 4] * polarity[number % 127], 0);
}

static int is_pilot(int tone) { return tone % 7 == 0 && tone % 2; }

/* A header symbol: 48 coded bits; HT-SIG's are on the other axis. */
static int16_t *header(const uint8_t *coded, int number, int turned, float level, int16_t *out)
{
    spectrum s = {.used = 0};
    for (int tone = -26, i = 0; tone <= 26; tone++) {
        if (!tone || is_pilot(tone))
            continue;
        float v = coded[16 * (i % 3) + i / 3] ? 1 : -1; /* interleaved */
        set(&s, tone, turned ? 0 : v, turned ? v : 0);
        i++;
    }
    pilots(&s, 0, number);
    return play(&s, CP, CP + NFFT, level, out);
}

static void convolve(const uint8_t *bits, int count, uint8_t *coded)
{
    for (int i = 0, state = 0; i < count; i++) {
        state = state >> 1 | bits[i] << 6;
        *coded++ = __builtin_parity(state & 0133);
        *coded++ = __builtin_parity(state & 0171);
    }
}

static uint8_t *put(uint8_t *bits, int value, int count)
{
    while (count--)
        *bits++ = value & 1, value >>= 1;
    return bits;
}

int tx_packet(const uint8_t *frame, int length, float level, int16_t *iq)
{
    if (length < 1 || length > TX_MOST)
        return 0;
    uint8_t psdu[TX_MOST + 4], bits[16 + 8 * (TX_MOST + 4)], coded[MOST_SYMBOLS * BITS];
    uint32_t crc = ~0u;
    memcpy(psdu, frame, length);
    for (int i = 0; i < length; i++)
        crc = crc >> 8 ^ crc_table[(crc ^ frame[i]) & 255];
    for (int i = 0; i < 4; i++)
        psdu[length++] = ~crc >> 8 * i;

    ldpc_plan plan = ldpc_make_plan(length, BITS, 0);
    memset(bits, 0, 16);
    for (int i = 0; i < length; i++)
        put(bits + 16 + 8 * i, psdu[i], 8);
    for (int i = 0, state = SEED; i < 16 + 8 * length; i++)
        bits[i] ^= scramble(&state);
    ldpc_encode(bits, &plan, coded);

    int16_t *out = iq;
    spectrum s = {.used = 0};
    for (int i = 0; i < 12; i++)
        set(&s, (i < 6 ? -24 : -20) + 4 * i, STF[i], STF[i]);
    spectrum short_training = s, long_training = {.used = 0}, ht_training = {.used = 0};
    for (int tone = -28; tone <= 28; tone++) {
        int v = tone < -26 ? 1 : tone > 26 ? -1 : L_LTF[tone + 26];
        if (v)
            set(&ht_training, tone, v, 0);
        if (v && tone >= -26 && tone <= 26)
            set(&long_training, tone, v, 0);
    }
    out = play(&short_training, 0, 160, level, out);
    out = play(&long_training, 32, 160, level, out);

    /* L-SIG: how long others have to wait, as a packet at 6 Mbit/s */
    uint8_t sig[48] = {0}, sig_coded[96], *b = sig;
    b = put(b, 0xb, 5);
    b = put(b, 3 * (2 + 1 + 1 + plan.symbols) - 3, 12);
    for (int i = 0; i < 17; i++)
        *b ^= sig[i];
    convolve(sig, 24, sig_coded);
    out = header(sig_coded, 0, 0, level, out);

    /* HT-SIG */
    memset(sig, 0, sizeof sig);
    b = put(sig, 0, 8); /* MCS 0, 20 MHz */
    b = put(b, length, 16);
    b = put(b, 1 | 1 << 1 | 1 << 2 | 1 << 6, 10); /* smoothing, not sounding, reserved; LDPC */
    int check = 0xff;
    for (int i = 0; i < 34; i++)
        check = (check << 1 ^ ((check >> 7 ^ sig[i]) & 1 ? 7 : 0)) & 255;
    for (int i = 7; i >= 0; i--)
        *b++ = ~check >> i & 1;
    convolve(sig, 48, sig_coded);
    out = header(sig_coded, 1, 1, level, out);
    out = header(sig_coded + 48, 2, 1, level, out);

    out = play(&short_training, CP, CP + NFFT, level, out);
    out = play(&ht_training, CP, CP + NFFT, level, out);
    for (int n = 0; n < plan.symbols; n++) {
        const uint8_t *c = coded + n * BITS;
        memset(&s, 0, sizeof s);
        for (int tone = -28; tone <= 28; tone++)
            if (tone && !is_pilot(tone))
                set(&s, tone, *c++ ? 1 : -1, 0);
        pilots(&s, n, n + 3);
        out = play(&s, CP, CP + NFFT, level, out);
    }
    return (out - iq) / 2;
}
