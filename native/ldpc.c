#include "ldpc.h"

#include <arm_neon.h>
#include <math.h>
#include <string.h>

#include "ldpc_tables.h"

enum { MAX_ROUNDS = 40, MAX_ROW = 8, VECTORS = 6, WIDTH = 16 * VECTORS }; /* 81 lanes, rounded up */

static int ceil_div(int a, int b) { return (a + b - 1) / b; }

ldpc_plan ldpc_make_plan(int length, int coded_bits_per_symbol, int stbc)
{
    int payload = 16 + 8 * length, step = coded_bits_per_symbol * (stbc ? 2 : 1);
    int available = step * ceil_div(2 * payload, step);
    ldpc_plan p = {.words = 1};

    if (available <= 648)
        p.n = available >= payload + 456 ? 1296 : 648;
    else if (available <= 1296)
        p.n = available >= payload + 732 ? 1944 : 1296;
    else if (available <= 1944)
        p.n = 1944;
    else if (available <= 2592)
        p.words = 2, p.n = available >= payload + 1458 ? 1944 : 1296;
    else
        p.words = ceil_div(payload, 972), p.n = 1944;

    int total = p.words * p.n, parity = total / 2;
#define AT_LEAST_0(v) ((v) > 0 ? (v) : 0)
    p.shorten = AT_LEAST_0(parity - payload);
    p.puncture = AT_LEAST_0(total - available - p.shorten);
    if ((10 * p.puncture > parity && 5 * p.shorten < 6 * p.puncture) || 10 * p.puncture > 3 * parity) {
        available += step;
        p.puncture = AT_LEAST_0(total - available - p.shorten);
    }
    p.repeat = AT_LEAST_0(available - parity - payload);
    p.symbols = available / coded_bits_per_symbol;
    return p;
}

typedef struct { uint8_t count, column[MAX_ROW], shift[MAX_ROW]; } row_t;

static row_t ROWS[3][12];

void ldpc_make_tables(void)
{
    memset(ROWS, 0, sizeof ROWS);
    for (int t = 0; t < 3; t++)
        for (int r = 0; r < 12; r++)
            for (int c = 0; c < 24; c++)
                if (BASE[t][r][c] >= 0) {
                    row_t *w = &ROWS[t][r];
                    w->column[w->count] = c;
                    w->shift[w->count++] = BASE[t][r][c];
                }
}

static const row_t *rows_of(int n) { return ROWS[n / 648 - 1]; }

/* Whether every parity check holds. */
static int satisfied(int8_t total[24][WIDTH], const row_t *rows, int z)
{
    int8_t turned[WIDTH] = {0};
    for (int r = 0; r < 12; r++) {
        int8x16_t sum[VECTORS] = {vdupq_n_s8(0)};
        for (int v = 1; v < VECTORS; v++)
            sum[v] = sum[0];
        for (int e = 0; e < rows[r].count; e++) {
            const int8_t *t = total[rows[r].column[e]];
            int s = rows[r].shift[e];
            memcpy(turned, t + s, z - s);
            memcpy(turned + z - s, t, s);
            for (int v = 0; v < VECTORS; v++)
                sum[v] = veorq_s8(sum[v], vld1q_s8(turned + 16 * v));
        }
        int8_t lanes[WIDTH];
        int8_t any = 0;
        for (int v = 0; v < VECTORS; v++)
            vst1q_s8(lanes + 16 * v, sum[v]);
        for (int i = 0; i < z; i++)
            any |= lanes[i];
        if (any < 0)
            return 0;
    }
    return 1;
}

/* Layered min-sum with 8-bit values. */
static int min_sum(int8_t total[24][WIDTH], int n, int min_rounds)
{
    const row_t *rows = rows_of(n);
    int z = n / 24, round = 0;
    int8x16_t message[12][MAX_ROW][VECTORS];
    memset(message, 0, sizeof message);

    for (; round < MAX_ROUNDS; round++) {
        if (round >= min_rounds && satisfied(total, rows, z))
            break;
        for (int r = 0; r < 12; r++) {
            const row_t *w = &rows[r];
            int8_t turned[MAX_ROW][WIDTH];
            int8x16_t extrinsic[MAX_ROW];
            for (int e = 0; e < w->count; e++) {
                const int8_t *t = total[w->column[e]];
                int s = w->shift[e];
                memcpy(turned[e], t + s, z - s);
                memcpy(turned[e] + z - s, t, s);
                memset(turned[e] + z, 0, WIDTH - z);
            }
            for (int v = 0; v < VECTORS; v++) {
                int8x16_t least = vdupq_n_s8(127), second = least, sign = vdupq_n_s8(0);
                for (int e = 0; e < w->count; e++) {
                    int8x16_t x = vqsubq_s8(vld1q_s8(turned[e] + 16 * v), message[r][e][v]);
                    int8x16_t size = vqabsq_s8(x);
                    extrinsic[e] = x;
                    second = vminq_s8(second, vmaxq_s8(least, size));
                    least = vminq_s8(least, size);
                    sign = veorq_s8(sign, x);
                }
                for (int e = 0; e < w->count; e++) {
                    int8x16_t x = extrinsic[e];
                    int8x16_t m = vbslq_s8(vceqq_s8(vqabsq_s8(x), least), second, least);
                    m = vsubq_s8(m, vshrq_n_s8(m, 2)); /* min-sum overestimates */
                    int8x16_t negative = vshrq_n_s8(veorq_s8(sign, x), 7);
                    m = vsubq_s8(veorq_s8(m, negative), negative);
                    message[r][e][v] = m;
                    vst1q_s8(turned[e] + 16 * v, vqaddq_s8(x, m));
                }
            }
            for (int e = 0; e < w->count; e++) {
                int8_t *t = total[w->column[e]];
                int s = w->shift[e];
                memcpy(t + s, turned[e], z - s);
                memcpy(t, turned[e] + z - s, s);
            }
        }
    }
    return round;
}

/* Rounded, at most 40 either way. Writes up to 15 more than n. */
static void quantise(const float *soft, int n, float scale, int8_t *word)
{
    float32x4_t most = vdupq_n_f32(40), least = vdupq_n_f32(-40);
    for (int i = 0; i < n; i += 16) {
        int32x4_t v[4];
        for (int j = 0; j < 4; j++)
            v[j] = vcvtnq_s32_f32(vmaxq_f32(vminq_f32(vmulq_n_f32(vld1q_f32(soft + i + 4 * j), scale), most), least));
        vst1q_s8(word + i, vcombine_s8(vmovn_s16(vcombine_s16(vmovn_s32(v[0]), vmovn_s32(v[1]))),
                                       vmovn_s16(vcombine_s16(vmovn_s32(v[2]), vmovn_s32(v[3])))));
    }
}

int ldpc_decode(const float *soft, const ldpc_plan *p, uint8_t *bits, int min_rounds)
{
    int k = p->n / 2, z = p->n / 24, rounds = 0;
    int coded = p->words * p->n - p->shorten - p->puncture + p->repeat;
    float sum = 0;
    for (int i = 0; i < coded; i++)
        sum += fabsf(soft[i]);
    float scale = 10.0f * coded / (sum + 1e-30f); /* leaves room for the decoder's sums */

    for (int w = 0; w < p->words; w++) {
#define SHARE(total) ((total) / p->words + (w < (total) % p->words))
        int info = k - SHARE(p->shorten), parity = k - SHARE(p->puncture), repeat = SHARE(p->repeat);
        float sent[1944 + 16];
        memcpy(sent, soft, (info + parity) * sizeof *sent);
        soft += info + parity;
        for (int i = 0; i < repeat; i++)
            sent[i % (info + parity)] += soft[i];
        soft += repeat;

        int8_t word[1944 + 16] = {0};
        memset(sent + info + parity, 0, 16 * sizeof *sent); /* bits not sent are 0, that is unknown */
        quantise(sent, info, scale, word);
        memset(word + info, 0, 16);
        memset(word + info, 127, k - info);
        quantise(sent + info, parity, scale, word + k);

        int8_t total[24][WIDTH] = {{0}};
        for (int c = 0; c < 24; c++)
            memcpy(total[c], word + c * z, z);
        rounds += min_sum(total, p->n, min_rounds);
        for (int i = 0; i < info; i += z) {
            const uint8_t *t = (const uint8_t *)total[i / z];
            for (int j = 0, n = info - i < z ? info - i : z; j < n; j++)
                bits[i + j] = t[j] >> 7;
        }
        bits += info;
    }
    return rounds;
}

void ldpc_encode(const uint8_t *bits, const ldpc_plan *p, uint8_t *sent)
{
    const row_t *rows = rows_of(p->n);
    int z = p->n / 24, k = p->n / 2;
    for (int w = 0; w < p->words; w++) {
        int info = k - p->shorten / p->words - (w < p->shorten % p->words);
        int parity = k - p->puncture / p->words - (w < p->puncture % p->words);
        int repeat = p->repeat / p->words + (w < p->repeat % p->words);
        uint8_t word[24 * 81] = {0}, sum[12][81] = {{0}}, *first = word + k;
        memcpy(word, bits, info);
        bits += info;
        for (int r = 0; r < 12; r++)
            for (int e = 0; e < rows[r].count && rows[r].column[e] < 12; e++)
                for (int i = 0; i < z; i++)
                    sum[r][i] ^= word[rows[r].column[e] * z + (i + rows[r].shift[e]) % z];
        /* The parity part is a staircase after its first block, whose terms cancel in the sum of all rows. */
        for (int r = 0; r < 12; r++)
            for (int i = 0; i < z; i++)
                first[i] ^= sum[r][i];
        for (int r = 0; r < 11; r++) {
            int shift = -1;
            for (int e = 0; e < rows[r].count; e++)
                if (rows[r].column[e] == 12)
                    shift = rows[r].shift[e];
            for (int i = 0; i < z; i++)
                first[(r + 1) * z + i] = sum[r][i] ^ (r ? first[r * z + i] : 0) ^ (shift >= 0 ? first[(i + shift) % z] : 0);
        }
        memcpy(sent, word, info);
        memcpy(sent + info, first, parity);
        for (int i = 0; i < repeat; i++)
            sent[info + parity + i] = sent[i % (info + parity)];
        sent += info + parity + repeat;
    }
}
