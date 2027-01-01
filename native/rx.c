#include "rx.h"

#include <arm_acle.h>
#include <arm_neon.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ldpc.h"

enum {
    NFFT = 64, CP = 16, SYM = NFFT + CP,
    EARLY = 4,          /* FFT windows start this far inside the guard interval */
    BLOCK = 16,         /* samples between looks for a packet start */
    WINDOW = 4,         /* blocks compared in each look */
    SEARCH = 480,       /* samples after a possible start searched for the training symbols */
    AFTER_NOTHING = 128, /* the next look; a packet starting before that would have been found in this one */
    CAPACITY = 1 << 18, /* more than twice the longest packet */
    KEEP = 256,         /* samples kept before the current position */
    PUSH = 4096,        /* most 20 MS/s samples added at a time */
    RAW_MAX = 432, OUT_MAX = 320, /* samples in a raw block, and at 20 MS/s: see rx_new */
    TAPS = 16,             /* a multiple of 16 */
    RAW_CAPACITY = 64 * RAW_MAX,
    RAW_KEEP = 24,         /* raw blocks kept before the current one: more than from a packet's start to its header's end */
    NEAR = 8192,           /* 20 MS/s samples kept when they are made from raw ones */
    BEFORE = 2, AFTER = 3, /* quiet raw blocks also converted before and after a signal */
    FLOOR_BLOCKS = 640, FLOORS = 32, /* the quietest of the last 32 * 640 blocks is the noise */
    MAX_SYMBOLS = 1400, MAX_SOFT = MAX_SYMBOLS * 104,
    JOB_RAW = (MAX_SYMBOLS + 16) * SYM * 192 / 125 + 2 * RAW_MAX, /* raw samples of the longest packet */
    MOST_LOST = 1000,      /* a packet that misses more raw samples than this in one place is given up */
    NARROW = 1024,
};
#define TAU 6.283185307179586

typedef struct { float re, im; } cf;
typedef struct { float re[NFFT], im[NFFT]; } spectrum;
typedef struct { double re, im, power, cre, cim, dre, dim; } sums; /* running: samples, power, products at lags 16 and 8 */

typedef struct {
    int raw, out;                   /* that many raw samples, a block, become that many at 20 MS/s */
    int8_t taps[OUT_MAX][TAPS];
    int first[OUT_MAX];             /* first raw sample used, from the block's start - TAPS / 2 + 1 */
    float gain;
} resampler;

/* A packet whose header has been read, with its samples. Positions are the stream's, at 20 MS/s. */
struct rx_job {
    rx_packet packet;
    ldpc_plan plan;
    double cfo;                     /* radians a sample */
    int64_t from, ht_ltf;           /* where the carrier's phase is 0; the first symbol to read */
    int antennas, count, per_tone;
    const float *re, *im;           /* the samples from ht_ltf - EARLY on, or NULL: they are made from these: */
    const resampler *resampler;
    int64_t base;                   /* position of the first raw block; TAPS raw samples come before it */
    int raw_count;
    int8_t raw_i[JOB_RAW], raw_q[JOB_RAW];
    uint8_t raw_shift[JOB_RAW];     /* each sample's scale: value (2v + 1) << shift */
};

struct rx_work {
    rx_stats stats;
    int min_rounds;
    float re[NARROW], im[NARROW];   /* 20 MS/s samples of the job, from position `base` on */
    int64_t base;
    int count, raw_at;
    float soft[MAX_SOFT];
    uint8_t bits[MAX_SOFT + 2000], psdu[8192];
    uint64_t choices[MAX_SOFT / 2];
};

struct rx {
    void (*on_packet)(void *, const rx_packet *);
    rx_job *(*hand_over)(void *, rx_job *);
    void *context;
    rx_job *job;
    rx_work *work;                 /* NULL if the jobs are handed over */
    int in_packet;                 /* its samples are being collected for `job` */
    int64_t until, resume;         /* the end of those samples; where the search goes on, or 0 */
    rx_stats stats;
    int finishing;

    float re[CAPACITY], im[CAPACITY]; /* 20 MS/s */
    int64_t base;                     /* stream position of re[0]; a multiple of BLOCK */
    int capacity, count, position;
    int needed; /* no use looking again before there are this many samples: a packet is still arriving */
    float ltf_re[NFFT], ltf_im[NFFT], ltf_energy; /* the long training symbol at the known offset */
    sums sum[CAPACITY / BLOCK + 2]; /* sum[b] covers some of the blocks before b; only differences count */
    int summed;

    cf untune[NFFT];               /* takes the known offset out of 64 samples */
    double offset;                 /* of the signal's centre, radians a sample at 20 MS/s */
    resampler resampler;
    int raw, out;                  /* as there */
    int8_t raw_i[RAW_CAPACITY], raw_q[RAW_CAPACITY];
    uint8_t raw_shift[RAW_CAPACITY];
    int raw_count, raw_at;         /* raw_at: the next block to look at */
    int64_t raw_base;              /* stream position of raw_i[0]; a multiple of a block */
    int open, quiet, waiting;      /* converting; quiet blocks in a row; in the middle of a packet */
    int64_t seen; /* where the training symbols of the last look without a packet began */
    float seen_energy; /* and how loud it was where that look began: there nothing louder had begun yet */
    float floors[FLOORS], lowest;
    int floor_at, floor_count, floors_known;
};

static struct { float w1[3][2][16], w2[3][2][4], stf_re[16], stf_im[16]; float polarity[127]; uint8_t scrambler[127]; float sign_a[128], sign_b[128], is_data[60], near[60]; } T;

static const int8_t L_LTF[53] = { /* tones -26 to 26 */
    1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 1, 1, -1, -1, 1, 1, -1, 1, -1, 1, 1, 1, 1, 0,
    1, -1, -1, 1, 1, -1, 1, -1, 1, -1, -1, -1, -1, -1, 1, 1, -1, -1, 1, -1, 1, -1, 1, 1, 1, 1};
static const int PILOTS[4] = {-21, -7, 7, 21};
static const float PILOT_SIGNS[4] = {1, 1, 1, -1};
static const float PILOT_SIGNS_TWO[2][4] = {{1, 1, -1, -1}, {1, -1, -1, 1}};
static int8_t L_DATA[48]; /* tones without the pilots */

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

/* Four radix-4 butterflies at once. */
typedef struct { float32x4_t re, im; } v4;
static inline __attribute__((always_inline)) void butterfly(const float *xr, const float *xi, int d, v4 out[4])
{
    v4 a = {vld1q_f32(xr), vld1q_f32(xi)}, b = {vld1q_f32(xr + d), vld1q_f32(xi + d)};
    v4 c = {vld1q_f32(xr + 2 * d), vld1q_f32(xi + 2 * d)}, e = {vld1q_f32(xr + 3 * d), vld1q_f32(xi + 3 * d)};
    v4 s = {vaddq_f32(a.re, c.re), vaddq_f32(a.im, c.im)}, t = {vsubq_f32(a.re, c.re), vsubq_f32(a.im, c.im)};
    v4 u = {vaddq_f32(b.re, e.re), vaddq_f32(b.im, e.im)}, v = {vsubq_f32(b.re, e.re), vsubq_f32(b.im, e.im)};
    out[0] = (v4){vaddq_f32(s.re, u.re), vaddq_f32(s.im, u.im)};
    out[1] = (v4){vaddq_f32(t.re, v.im), vsubq_f32(t.im, v.re)};
    out[2] = (v4){vsubq_f32(s.re, u.re), vsubq_f32(s.im, u.im)};
    out[3] = (v4){vsubq_f32(t.re, v.im), vaddq_f32(t.im, v.re)};
}

static inline v4 times(v4 a, float32x4_t re, float32x4_t im)
{
    return (v4){vfmsq_f32(vmulq_f32(a.re, re), a.im, im), vfmaq_f32(vmulq_f32(a.im, re), a.re, im)};
}

/* Radix-4 Stockham FFT of 64 points. */
static void fft(spectrum *a)
{
    spectrum b;
    v4 v[4];
    for (int p = 0; p < 16; p += 4) {
        butterfly(a->re + p, a->im + p, 16, v);
        for (int k = 0; k < 3; k++)
            v[k + 1] = times(v[k + 1], vld1q_f32(T.w1[k][0] + p), vld1q_f32(T.w1[k][1] + p));
        vst4q_f32(b.re + 4 * p, ((float32x4x4_t){{v[0].re, v[1].re, v[2].re, v[3].re}}));
        vst4q_f32(b.im + 4 * p, ((float32x4x4_t){{v[0].im, v[1].im, v[2].im, v[3].im}}));
    }
    for (int p = 0; p < 4; p++) {
        butterfly(b.re + 4 * p, b.im + 4 * p, 16, v);
        vst1q_f32(a->re + 16 * p, v[0].re), vst1q_f32(a->im + 16 * p, v[0].im);
        for (int k = 0; k < 3; k++) {
            v4 w = times(v[k + 1], vdupq_n_f32(T.w2[k][0][p]), vdupq_n_f32(T.w2[k][1][p]));
            vst1q_f32(a->re + 16 * p + 4 * (k + 1), w.re), vst1q_f32(a->im + 16 * p + 4 * (k + 1), w.im);
        }
    }
    for (int q = 0; q < 16; q += 4) {
        butterfly(a->re + q, a->im + q, 16, v);
        for (int k = 0; k < 4; k++)
            vst1q_f32(b.re + q + 16 * k, v[k].re), vst1q_f32(b.im + q + 16 * k, v[k].im);
    }
    *a = b;
}

static void make_tables(void)
{
    for (int i = 0; i < 57; i++)
        T.is_data[i] = i != 28 && i != 7 && i != 21 && i != 35 && i != 49; /* of tones -28 to 28 */
    for (int i = 0; i < 57; i++) {
        float sum = 0;
        for (int j = i < 3 ? 0 : i - 3; j < 57 && j <= i + 3; j++)
            sum += T.is_data[j] * (4 - abs(i - j));
        T.near[i] = 0.1f / 2 / sum; /* a tenth of what a pair of symbols shows, and two symbols show it */
    }
    if (L_DATA[0])
        return;
    for (int k = 0; k < 3; k++) {
        for (int p = 0; p < 16; p++)
            T.w1[k][0][p] = cos(TAU * p * (k + 1) / 64), T.w1[k][1][p] = -sin(TAU * p * (k + 1) / 64);
        for (int p = 0; p < 4; p++)
            T.w2[k][0][p] = cos(TAU * p * (k + 1) / 16), T.w2[k][1][p] = -sin(TAU * p * (k + 1) / 16);
    }
    /* One period of the short training field, with power 1: tones 4, 8, ... 24 and their negatives. */
    static const int8_t stf[13] = {1, -1, 1, -1, -1, 1, 0, -1, -1, 1, 1, 1, 1};
    for (int t = 0; t < 16; t++)
        for (int k = -6; k <= 6; k++) {
            double c = cos(TAU * k * t / 16), d = sin(TAU * k * t / 16), g = stf[k + 6] / sqrt(24);
            T.stf_re[t] += g * (c - d), T.stf_im[t] += g * (c + d);
        }
    for (int i = 0; i < 127; i++) {
        T.scrambler[i] = i < 7 ? (const uint8_t[]){0, 0, 0, 0, 1, 1, 1}[i] : T.scrambler[i - 7] ^ T.scrambler[i - 4];
        T.polarity[i] = 1 - 2 * T.scrambler[i];
    }
    for (int reg = 0; reg < 128; reg++) {
        T.sign_a[reg] = 1 - 2 * __builtin_parity(reg & 0133);
        T.sign_b[reg] = 1 - 2 * __builtin_parity(reg & 0171);
    }
    ldpc_make_tables();
    for (int k = -26, l = 0; k <= 26; k++)
        if (k && k != -21 && k != -7 && k != 7 && k != 21)
            L_DATA[l++] = k;
}

/* ---- finding packets ---- */

/* Make sum[from] to sum[to] usable. What lies between looks, mostly packets, is never summed. */
static void add_sums(rx *r, int from, int to)
{
    if (from > r->summed)
        r->summed = from, r->sum[from] = (sums){0};
    for (; r->summed < to; r->summed++) {
        int at = r->summed * BLOCK, lag = at >= 16 ? 16 : 0;
        const float *a = r->re + at, *b = r->im + at, *c = a - lag, *d = b - lag;
        const float *e = a - lag / 2, *f = b - lag / 2;
        float re = 0, im = 0, power = 0, cre = 0, cim = 0, dre = 0, dim = 0;
        for (int i = 0; i < BLOCK; i++) {
            re += a[i], im += b[i];
            power += a[i] * a[i] + b[i] * b[i];
            cre += a[i] * c[i] + b[i] * d[i];
            cim += b[i] * c[i] - a[i] * d[i];
            dre += a[i] * e[i] + b[i] * f[i];
            dim += b[i] * e[i] - a[i] * f[i];
        }
        const sums *s = &r->sum[r->summed];
        r->sum[r->summed + 1] = (sums){s->re + re, s->im + im, s->power + power, s->cre + cre, s->cim + cim, s->dre + dre, s->dim + dim};
    }
}

/* Whether the samples from block b on repeat every 16 samples, as the short training field does, but
 * are no steady tone. Any constant part is left out: the radio leaks a little of its own carrier. */
static int repeats(const rx *r, int b)
{
    const sums *a0 = &r->sum[b + 1], *a1 = a0 + WINDOW, *b0 = &r->sum[b], *b1 = b0 + WINDOW;
    const double n = WINDOW * BLOCK;
    double ar = a1->re - a0->re, ai = a1->im - a0->im, br = b1->re - b0->re, bi = b1->im - b0->im;
    double power = (a1->power - a0->power + b1->power - b0->power - (ar * ar + ai * ai + br * br + bi * bi) / n) / 2;
    double cre = a1->cre - a0->cre - (ar * br + ai * bi) / n, cim = a1->cim - a0->cim - (ai * br - ar * bi) / n;
    if (!(cre * cre + cim * cim > 0.36 * power * power) || power < 1e-12)
        return 0;

    /* A tone repeats at half that lag too, where the training field's own tones cancel out. */
    double raw = (a1->power - a0->power + b1->power - b0->power) / 2, dre = a1->dre - a0->dre, dim = a1->dim - a0->dim;
    if (dre * dre + dim * dim > 0.64 * raw * raw)
        return 0;
    /* Then compare with the training field itself at each of its 16 positions. */
    const float *x = r->re + (b + 1) * BLOCK, *y = r->im + (b + 1) * BLOCK;
    float fr[32], fi[32];
    for (int i = 0; i < 16; i++) {
        fr[i] = fi[i] = 0;
        for (int j = i; j < WINDOW * BLOCK; j += 16) {
            fr[i] += x[j] * r->untune[j].re - y[j] * r->untune[j].im;
            fi[i] += x[j] * r->untune[j].im + y[j] * r->untune[j].re;
        }
        fr[i + 16] = fr[i], fi[i + 16] = fi[i];
    }
    float most = 0;
    for (int shift = 0; shift < 16; shift++) {
        float re = 0, im = 0;
        for (int i = 0; i < 16; i++) {
            re += fr[shift + i] * T.stf_re[i] + fi[shift + i] * T.stf_im[i];
            im += fi[shift + i] * T.stf_re[i] - fr[shift + i] * T.stf_im[i];
        }
        most = re * re + im * im > most ? re * re + im * im : most;
    }
    return most > 0.12f * n * power;
}

static float match_at(const rx *r, int at)
{
    const float *x = r->re + at, *y = r->im + at;
    float32x4_t a = vdupq_n_f32(0), b = a, c = a, d = a;
    for (int i = 0; i < NFFT; i += 4) {
        float32x4_t xv = vld1q_f32(x + i), yv = vld1q_f32(y + i);
        float32x4_t lr = vld1q_f32(r->ltf_re + i), li = vld1q_f32(r->ltf_im + i);
        a = vfmaq_f32(a, xv, lr), b = vfmaq_f32(b, yv, li);
        c = vfmaq_f32(c, yv, lr), d = vfmaq_f32(d, xv, li);
    }
    float re = vaddvq_f32(vaddq_f32(a, b)), im = vaddvq_f32(vsubq_f32(c, d));
    return sqrtf(re * re + im * im);
}

static float energy_at(const rx *r, int at)
{
    float sum = 0;
    for (int i = at; i < at + NFFT; i++)
        sum += r->re[i] * r->re[i] + r->im[i] * r->im[i];
    return sum;
}

/* Start of the first long training symbol, or -1. */
static int find_training(const rx *r, int at)
{
    int lags = SEARCH - NFFT + 1, best = 0;
    float match[SEARCH - NFFT + 1], most = -1;
    for (int i = 0; i < lags; i++)
        match[i] = match_at(r, at + i);
    for (int i = 0; i + NFFT < lags; i++)
        if (match[i] + match[i + NFFT] > most)
            most = match[i] + match[i + NFFT], best = i;
    float likeness = match[best] / sqrtf(energy_at(r, at + best) * r->ltf_energy + 1e-30f)
        + match[best + NFFT] / sqrtf(energy_at(r, at + best + NFFT) * r->ltf_energy + 1e-30f);
    return likeness / 2 > 0.25f ? at + best : -1;
}

/* ---- demodulating ---- */

typedef struct { double cfo; cf turn[NFFT]; } tuned; /* cfo in radians a sample */

static void tune(tuned *t, double cfo)
{
    t->cfo = cfo;
    for (int i = 0; i < NFFT; i++)
        t->turn[i] = (cf){cos(cfo * i), -sin(cfo * i)};
}

/* Spectrum of 64 samples without the carrier offset; `at` of them went by since its phase was 0. */
static void symbol(const tuned *t, const float *restrict x, const float *restrict y, int at, spectrum *restrict s)
{
    double angle = t->cfo * at;
    float c = cos(angle), d = -sin(angle);
    for (int i = 0; i < NFFT; i++) {
        float wr = c * t->turn[i].re - d * t->turn[i].im, wi = c * t->turn[i].im + d * t->turn[i].re;
        s->re[i] = x[i] * wr - y[i] * wi;
        s->im[i] = x[i] * wi + y[i] * wr;
    }
    fft(s);
}

static cf lag_product(const rx *r, int from, int to, int lag)
{
    cf sum = {0, 0};
    for (int i = from; i + lag < to; i++) {
        sum.re += r->re[i] * r->re[i + lag] + r->im[i] * r->im[i + lag];
        sum.im += r->re[i] * r->im[i + lag] - r->im[i] * r->re[i + lag];
    }
    return sum;
}

/* Soft bits of a legacy-format symbol, sent on the real or (`turned`) the imaginary axis. */
static void legacy_symbol(const rx *r, const tuned *t, int from, int at, const spectrum *h, float polarity, int turned, float *soft)
{
    spectrum y;
    symbol(t, r->re + at - EARLY, r->im + at - EARLY, at - EARLY - from, &y);
    float pr = 0, pi = 0;
    for (int i = 0; i < 4; i++) {
        int k = PILOTS[i] & 63;
        float s = PILOT_SIGNS[i] * polarity;
        pr += s * (h->re[k] * y.re[k] + h->im[k] * y.im[k]);
        pi += s * (h->re[k] * y.im[k] - h->im[k] * y.re[k]);
    }
    float size = sqrtf(pr * pr + pi * pi) + 1e-12f;
    pr /= size, pi /= size;
    float tone[48];
    for (int i = 0; i < 48; i++) {
        int k = L_DATA[i] & 63;
        float re = y.re[k] * h->re[k] + y.im[k] * h->im[k], im = y.im[k] * h->re[k] - y.re[k] * h->im[k];
        tone[i] = turned ? -(im * pr - re * pi) : -(re * pr + im * pi);
    }
    for (int i = 0; i < 48; i++)
        soft[i] = tone[3 * (i % 16) + i / 16];
}

/* Rate 1/2 convolutional code that starts and ends in state 0. */
static void viterbi(const float *soft, int n, uint8_t *bits, uint64_t *choices)
{
    float metric[64], next[64];
    for (int s = 0; s < 64; s++)
        metric[s] = s ? -1e30f : 0;
    const float *sign_a = T.sign_a, *sign_b = T.sign_b;
    for (int i = 0; i < n; i++) {
        float a = soft[2 * i], b = soft[2 * i + 1], most = -1e30f;
        uint64_t choice = 0;
        for (int s = 0; s < 64; s++) {
            int p = (s & 31) << 1, reg = (s >> 5) << 6 | p;
            float zero = metric[p] + a * sign_a[reg] + b * sign_b[reg];
            float one = metric[p + 1] + a * sign_a[reg + 1] + b * sign_b[reg + 1];
            choice |= (uint64_t)(one > zero) << s;
            next[s] = one > zero ? one : zero;
            most = next[s] > most ? next[s] : most;
        }
        for (int s = 0; s < 64; s++)
            metric[s] = next[s] - most;
        choices[i] = choice;
    }
    for (int i = n - 1, s = 0; i >= 0; i--) {
        bits[i] = s >> 5;
        s = (s & 31) << 1 | (choices[i] >> s & 1);
    }
}

static int number(const uint8_t *bits, int count)
{
    int v = 0;
    for (int i = 0; i < count; i++)
        v |= bits[i] << i;
    return v;
}

/* Legacy length in bytes, or -1. */
static int read_l_sig(const float *soft)
{
    uint8_t b[24];
    uint64_t choices[24];
    viterbi(soft, 24, b, choices);
    int ones = 0;
    for (int i = 0; i < 18; i++)
        ones += b[i];
    if (ones % 2 || number(b + 18, 6) || number(b, 4) != 11)
        return -1;
    return number(b + 5, 12);
}

static int ht_sig_ok(const uint8_t *b)
{
    if (!b[26] || number(b, 7) > 76) /* a reserved bit, always 1, and the highest MCS there is */
        return 0;
    unsigned reg = 0xFF;
    for (int i = 0; i < 34; i++) {
        unsigned top = (reg >> 7) ^ b[i];
        reg = (reg << 1 & 0xFF) ^ (top ? 7 : 0);
    }
    for (int i = 0; i < 8; i++)
        if (b[34 + i] != (~reg >> (7 - i) & 1))
            return 0;
    return !number(b + 42, 6);
}

enum { SPAN = 60 }; /* tones -28 to 28 in order, padded to whole vectors */

static void in_order(const spectrum *s, float *re, float *im)
{
    memcpy(re, s->re + 36, 28 * sizeof *re), memcpy(re + 28, s->re, 32 * sizeof *re);
    memcpy(im, s->im + 36, 28 * sizeof *im), memcpy(im + 28, s->im, 32 * sizeof *im);
}

static inline cf mul(cf a, cf b) { return (cf){a.re * b.re - a.im * b.im, a.re * b.im + a.im * b.re}; }

/* The data tones of `re` (and `im`) as soft bits: positive for 0. */
static float *put_soft(float *soft, const float *re, const float *im, int per_tone)
{
    static const uint8_t runs[6][2] = {{0, 7}, {8, 13}, {22, 6}, {29, 6}, {36, 13}, {50, 7}};
    for (int j = 0; j < 6; j++)
        for (int i = runs[j][0]; i < runs[j][0] + runs[j][1]; i++) {
            *soft++ = -re[i];
            if (per_tone == 2)
                *soft++ = -im[i];
        }
    return soft;
}

static void resample(const resampler *r, const int8_t *x, const int8_t *y, const uint8_t *scale, float *re, float *im);

/* Spectrum of the job's symbol whose useful part starts at `at`; they are read in order. */
static void job_symbol(rx_work *w, const rx_job *j, const tuned *t, int64_t at, spectrum *s)
{
    at -= EARLY;
    if (j->re) {
        int i = at - (j->ht_ltf - EARLY);
        symbol(t, j->re + i, j->im + i, at - j->from, s);
        return;
    }
    while (w->base + w->count < at + NFFT) {
        const resampler *r = j->resampler;
        if (w->count + r->out > NARROW) {
            int used = at - w->base < w->count ? at - w->base : w->count;
            memmove(w->re, w->re + used, (w->count - used) * sizeof *w->re);
            memmove(w->im, w->im + used, (w->count - used) * sizeof *w->im);
            w->base += used, w->count -= used;
        }
        resample(r, j->raw_i + w->raw_at, j->raw_q + w->raw_at, j->raw_shift + w->raw_at, w->re + w->count, w->im + w->count);
        w->raw_at += r->raw, w->count += r->out;
    }
    symbol(t, w->re + (at - w->base), w->im + (at - w->base), at - j->from, s);
}

static inline float within(float x, float most) { return fminf(fmaxf(x, -most), most); }

/* What `e` shows at the data tones, as an average with a triangle over 3 tones to each side, moves the path `h`. A flat average would not be stable. */
static void follow(float *restrict h, const float *restrict e)
{
    float padded[SPAN + 8] = {0}, *x = padded + 4;
    for (int i = 0; i < SPAN; i++)
        x[i] = e[i] * T.is_data[i];
    for (int i = 0; i < SPAN; i++)
        h[i] += T.near[i] * (4 * x[i] + 3 * (x[i - 1] + x[i + 1]) + 2 * (x[i - 2] + x[i + 2]) + x[i - 3] + x[i + 3]);
}

/* The two paths of STBC may change within a packet: the points a and b, weighted as they are for the soft bits, show how. y: the two symbols. As in ht/receiver.py */
static inline __attribute__((always_inline)) void follow_paths(float y[restrict 2][2][SPAN], float h[restrict 2][2][SPAN], float point[restrict 2][2][SPAN], int per_tone)
{
    enum { SURE = 2 };
    float most = per_tone == 1 ? 1 : sqrtf(0.5f), shown[2][2][SPAN];
    for (int i = 0; i < SPAN; i++) {
        float h0r = h[0][0][i], h0i = h[0][1][i], h1r = h[1][0][i], h1i = h[1][1][i];
        float scale = SURE / (h0r * h0r + h0i * h0i + h1r * h1r + h1i * h1i + 1e-12f);
        float ar = within(scale * point[0][0][i], most), ai = per_tone == 1 ? 0 : within(scale * point[0][1][i], most);
        float br = within(scale * point[1][0][i], most), bi = per_tone == 1 ? 0 : within(scale * point[1][1][i], most);
        /* what they do not explain */
        float er = y[0][0][i] - (h0r * ar - h0i * ai) + (h1r * br + h1i * bi), ei = y[0][1][i] - (h0r * ai + h0i * ar) + (h1i * br - h1r * bi);
        float or = y[1][0][i] - (h0r * br - h0i * bi) - (h1r * ar + h1i * ai), oi = y[1][1][i] - (h0r * bi + h0i * br) - (h1i * ar - h1r * ai);
        shown[0][0][i] = er * ar + ei * ai + or * br + oi * bi, shown[0][1][i] = ei * ar - er * ai + oi * br - or * bi;
        shown[1][0][i] = or * ar - oi * ai - er * br + ei * bi, shown[1][1][i] = or * ai + oi * ar - er * bi - ei * br;
    }
    for (int a = 0; a < 2; a++)
        follow(h[a][0], shown[a][0]), follow(h[a][1], shown[a][1]);
}

/* Soft bits of the data symbols. The pilots correct phase and timing drift. */
static void data_symbols(rx_work *work, const rx_job *job, const tuned *t, const spectrum *h)
{
    int antennas = job->antennas, count = job->count, per_tone = job->per_tone;
    int64_t first = job->ht_ltf + antennas * SYM;
    float *soft = work->soft;
    float slope = 0, z[2][2][SPAN], path[2][2][SPAN]; /* of each symbol or antenna, the real and the imaginary part */
    for (int a = 0; a < antennas; a++)
        in_order(&h[a], path[a][0], path[a][1]);

    for (int n = 0; n < count; n++) {
        spectrum y;
        job_symbol(work, job, t, first + n * SYM, &y);
        cf step = {cosf(slope), -sinf(slope)}, two = mul(step, step), seven = mul(mul(two, two), mul(two, step));
        cf far = mul(mul(seven, seven), seven);
        const cf undo[4] = {{far.re, -far.im}, {seven.re, -seven.im}, seven, far};
        cf p[4], total = {0, 0};
        for (int i = 0; i < 4; i++) {
            int k = PILOTS[i] & 63;
            cf e = {0, 0};
            for (int a = 0; a < antennas; a++) {
                float s = (antennas == 1 ? PILOT_SIGNS : PILOT_SIGNS_TWO[a])[(n + i) % 4] * T.polarity[(n + 3) % 127];
                e.re += path[a][0][PILOTS[i] + 28] * s, e.im += path[a][1][PILOTS[i] + 28] * s;
            }
            p[i] = mul((cf){y.re[k] * e.re + y.im[k] * e.im, y.im[k] * e.re - y.re[k] * e.im}, undo[i]);
            total.re += p[i].re, total.im += p[i].im;
        }
        float size = sqrtf(total.re * total.re + total.im * total.im) + 1e-12f, tilt = 0, weight = 1e-12f;
        cf common = {total.re / size, total.im / size};
        for (int i = 0; i < 4; i++) {
            tilt += PILOTS[i] * (p[i].im * common.re - p[i].re * common.im);
            weight += PILOTS[i] * PILOTS[i] * sqrtf(p[i].re * p[i].re + p[i].im * p[i].im);
        }
        slope += 0.1f * tilt / weight;

        /* Turn tone k back by common + slope * k. */
        step = (cf){cosf(slope), -sinf(slope)}, two = mul(step, step);
        cf four = mul(two, two), eight = mul(four, four), w[4];
        w[0] = mul((cf){common.re, -common.im}, (cf){cosf(28 * slope), sinf(28 * slope)});
        w[1] = mul(w[0], step), w[2] = mul(w[0], two), w[3] = mul(w[1], two);
        v4 turn = {{w[0].re, w[1].re, w[2].re, w[3].re}, {w[0].im, w[1].im, w[2].im, w[3].im}};
        v4 next = times(turn, vdupq_n_f32(four.re), vdupq_n_f32(four.im));
        float32x4_t er = vdupq_n_f32(eight.re), ei = vdupq_n_f32(eight.im);
        float yr[SPAN + 4], yi[SPAN + 4], *zr = z[n & 1][0], *zi = z[n & 1][1];
        in_order(&y, yr, yi);
        for (int i = 0; i < SPAN; i += 4) {
            v4 s = times((v4){vld1q_f32(yr + i), vld1q_f32(yi + i)}, turn.re, turn.im);
            vst1q_f32(zr + i, s.re), vst1q_f32(zi + i, s.im);
            v4 after = times(turn, er, ei);
            turn = next, next = after;
        }

        float point[2][2][SPAN], (*h0)[SPAN] = path[0], (*h1)[SPAN] = path[1];
        if (antennas == 1) {
            for (int i = 0; i < SPAN; i++) {
                point[0][0][i] = zr[i] * h0[0][i] + zi[i] * h0[1][i];
                point[0][1][i] = zi[i] * h0[0][i] - zr[i] * h0[1][i];
            }
            soft = put_soft(soft, point[0][0], point[0][1], per_tone);
        } else if (n & 1) {
            /* STBC: antenna 1 sends a, b and antenna 2 sends -b*, a* over two symbols. */
            for (int i = 0; i < SPAN; i++) {
                point[0][0][i] = h0[0][i] * z[0][0][i] + h0[1][i] * z[0][1][i] + h1[0][i] * z[1][0][i] + h1[1][i] * z[1][1][i];
                point[0][1][i] = h0[0][i] * z[0][1][i] - h0[1][i] * z[0][0][i] + h1[1][i] * z[1][0][i] - h1[0][i] * z[1][1][i];
            }
            for (int i = 0; i < SPAN; i++) {
                point[1][0][i] = h0[0][i] * z[1][0][i] + h0[1][i] * z[1][1][i] - h1[0][i] * z[0][0][i] - h1[1][i] * z[0][1][i];
                point[1][1][i] = h0[0][i] * z[1][1][i] - h0[1][i] * z[1][0][i] - h1[1][i] * z[0][0][i] + h1[0][i] * z[0][1][i];
            }
            soft = put_soft(soft, point[0][0], point[0][1], per_tone);
            soft = put_soft(soft, point[1][0], point[1][1], per_tone);
            if (per_tone == 1)
                follow_paths(z, path, point, 1);
            else
                follow_paths(z, path, point, 2);
        }
    }
}

/* Payload bits to bytes; the first 7 SERVICE bits are sent as 0, so they show the scrambler's sequence. */
static int unpack(rx_work *r, int length)
{
    uint8_t s[127];
    for (int i = 0; i < 127; i++)
        s[i] = i < 7 ? r->bits[i] : s[i - 7] ^ s[i - 4];
    const uint8_t *b = r->bits + 16;
    for (int i = 0, at = 16; i < length; i++) {
        unsigned v = 0;
        for (int j = 0; j < 8; j++) {
            v |= (unsigned)(*b++ ^ s[at]) << j;
            at = at == 126 ? 0 : at + 1;
        }
        r->psdu[i] = v;
    }
    if (length <= 4)
        return 0;
    uint32_t crc = ~0u, sent;
    for (int i = 0; i < length - 4; i++)
        crc = __crc32b(crc, r->psdu[i]);
    memcpy(&sent, r->psdu + length - 4, 4);
    return ~crc == sent;
}

/* Decode the rest of a packet. */
void rx_do(rx_work *w, rx_job *j)
{
    double start = now();
    rx_packet *p = &j->packet;
    tuned t;
    tune(&t, j->cfo);
    w->base = j->base, w->count = 0, w->raw_at = TAPS;

    spectrum training[2], h[2] = {{{0}, {0}}, {{0}, {0}}};
    for (int n = 0; n < j->antennas; n++)
        job_symbol(w, j, &t, j->ht_ltf + n * SYM, &training[n]);
    for (int k = -28; k <= 28; k++) {
        float s = k < -26 ? 1 : k > 26 ? -1 : L_LTF[k + 26];
        int i = k & 63;
        if (j->antennas == 1) {
            h[0].re[i] = training[0].re[i] * s, h[0].im[i] = training[0].im[i] * s;
        } else {
            h[0].re[i] = (training[0].re[i] - training[1].re[i]) * s / 2;
            h[0].im[i] = (training[0].im[i] - training[1].im[i]) * s / 2;
            h[1].re[i] = (training[0].re[i] + training[1].re[i]) * s / 2;
            h[1].im[i] = (training[0].im[i] + training[1].im[i]) * s / 2;
        }
    }
    data_symbols(w, j, &t, h);
    double demodulated = now();

    if (p->ldpc) {
        w->stats.rounds += ldpc_decode(w->soft, &j->plan, w->bits, w->min_rounds);
        w->stats.codewords += j->plan.words;
    } else {
        int per_symbol = 52 * j->per_tone, rows = per_symbol / 13;
        for (int n = 0; n < j->count; n++) {
            float row[104];
            memcpy(row, w->soft + n * per_symbol, per_symbol * sizeof *row);
            for (int i = 0; i < per_symbol; i++)
                w->soft[n * per_symbol + i] = row[rows * (i % 13) + i / 13];
        }
        viterbi(w->soft, 16 + 8 * p->length + 6, w->bits, w->choices);
    }
    p->status = unpack(w, p->length) ? RX_GOOD : RX_BAD_CHECKSUM;
    p->psdu = w->psdu;
    w->stats.seconds[RX_DEMODULATE] += demodulated - start;
    w->stats.seconds[RX_LDPC] += now() - demodulated;
}

/* The job has all its samples. */
static void finish_job(rx *r)
{
    r->in_packet = 0;
    if (r->hand_over) {
        r->job = r->hand_over(r->context, r->job);
        return;
    }
    rx_do(r->work, r->job);
    r->on_packet(r->context, &r->job->packet);
}

/* Copy raw samples from index `at` on to the job. */
static void collect(rx *r, int at, int samples)
{
    rx_job *j = r->job;
    memcpy(j->raw_i + j->raw_count, r->raw_i + at, samples);
    memcpy(j->raw_q + j->raw_count, r->raw_q + at, samples);
    memcpy(j->raw_shift + j->raw_count, r->raw_shift + at, samples);
    j->raw_count += samples;
}

/* Copies the raw block at `at` to the job; that and what the filter needs after it. Returns whether that was the last. */
static int collect_block(rx *r, int at)
{
    collect(r, at, r->raw);
    if ((r->raw_base + at) / r->raw * r->out + r->out < r->until)
        return 0;
    collect(r, at + r->raw, TAPS / 2);
    return 1;
}

enum { NOTHING = -1, NEED_MORE = -2, IN_PACKET = -3 };

/* Decode the packet whose first long training symbol starts at `ltf`. Returns where it ends. */
static int decode_at(rx *r, int ltf)
{
    int l_sig = ltf + 2 * NFFT + CP, ht_sig = l_sig + SYM, ht_ltf = ht_sig + 3 * SYM;
    if (ltf < 2 * NFFT)
        return NOTHING;
    if (ht_ltf + SYM > r->count) {
        r->needed = ht_ltf + SYM;
        return r->finishing ? NOTHING : NEED_MORE;
    }

    cf fine = lag_product(r, ltf, ltf + 2 * NFFT, NFFT);
    /* The long symbols only resolve +-156 kHz; the short ones pick the right multiple. */
    cf rough = lag_product(r, ltf >= 160 ? ltf - 160 : 0, ltf - 48, 16);
    double cfo = atan2(fine.im, fine.re) / NFFT, coarse = atan2(rough.im, rough.re) / 16;
    coarse += TAU / 16 * round((r->offset - coarse) * 16 / TAU);
    cfo += TAU / NFFT * round((coarse - cfo) * NFFT / TAU);
    tuned t;
    tune(&t, cfo);

    int from = ltf - EARLY;
    spectrum legacy = {{0}, {0}}, one, two;
    symbol(&t, r->re + from, r->im + from, 0, &one);
    symbol(&t, r->re + from + NFFT, r->im + from + NFFT, NFFT, &two);
    for (int k = -26; k <= 26; k++) {
        legacy.re[k & 63] = (one.re[k & 63] + two.re[k & 63]) * L_LTF[k + 26] / 2;
        legacy.im[k & 63] = (one.im[k & 63] + two.im[k & 63]) * L_LTF[k + 26] / 2;
    }
    float soft[96];
    legacy_symbol(r, &t, from, l_sig, &legacy, T.polarity[0], 0, soft);
    int legacy_length = read_l_sig(soft);
    if (legacy_length < 0)
        return NOTHING;
    legacy_symbol(r, &t, from, ht_sig, &legacy, T.polarity[1], 1, soft);
    legacy_symbol(r, &t, from, ht_sig + SYM, &legacy, T.polarity[2], 1, soft + 48);
    uint8_t b[48];
    uint64_t choices[48];
    viterbi(soft, 48, b, choices);
    if (!ht_sig_ok(b))
        return NOTHING;

    rx_packet p = {.start = r->base + ltf, .cfo_hz = (cfo - r->offset) * 20e6 / TAU, .mcs = number(b, 7),
                   .length = number(b + 8, 16), .stbc = number(b + 28, 2), .ldpc = b[30]};
    int end = l_sig + SYM - CP + (legacy_length + 5) / 3 * SYM;
    p.end = r->base + end;
    int wide = b[7], short_gi = b[31], extra = number(b + 32, 2);
    if (p.mcs > 1 || wide || p.stbc > 1 || short_gi || extra || p.length > (int)sizeof r->work->psdu) {
        p.status = RX_UNSUPPORTED;
        r->stats.headers++;
        r->on_packet(r->context, &p);
        return ltf + NFFT; /* the header may be false and hide other packets */
    }

    int per_tone = p.mcs + 1, antennas = 1 + p.stbc, used = 16 + 8 * p.length, count;
    ldpc_plan plan;
    if (p.ldpc) {
        plan = ldpc_make_plan(p.length, 52 * per_tone, p.stbc);
        count = plan.symbols;
    } else {
        int step = 26 * per_tone * antennas;
        count = antennas * ((used + 6 + step - 1) / step);
    }
    int last = ht_ltf + (antennas + count) * SYM - CP;
    if (count > MAX_SYMBOLS || (!r->raw && last > r->count)) {
        if (count <= MAX_SYMBOLS && !r->finishing) {
            r->needed = last;
            return NEED_MORE;
        }
        p.status = RX_CUT_SHORT;
        r->stats.headers++;
        r->on_packet(r->context, &p);
        return count > MAX_SYMBOLS ? end : r->count;
    }
    r->stats.headers++;

    rx_job *j = r->job;
    j->packet = p, j->cfo = cfo, j->from = r->base + from, j->ht_ltf = r->base + ht_ltf;
    j->antennas = antennas, j->count = count, j->per_tone = per_tone;
    if (p.ldpc)
        j->plan = plan;
    if (!r->raw) {
        j->re = r->re + ht_ltf - EARLY, j->im = r->im + ht_ltf - EARLY;
        finish_job(r);
        return end;
    }
    /* Only the samples up to here have been resampled; the job gets the raw ones. */
    int64_t block = (j->ht_ltf - EARLY) / r->out;
    int at = block * r->raw - r->raw_base, converted = (r->base + r->count) / r->out * r->raw - r->raw_base;
    j->re = j->im = NULL, j->resampler = &r->resampler;
    j->base = block * r->out, j->raw_count = 0;
    r->until = r->base + last;
    collect(r, at - TAPS, TAPS);
    for (; at < converted; at += r->raw)
        if (collect_block(r, at)) {
            finish_job(r);
            return end > last ? end : last;
        }
    r->in_packet = 1;
    r->resume = r->base + (end > last ? end : last);
    return IN_PACKET;
}

/* ---- the stream ---- */

static void process(rx *r)
{
    double start = now(), before = r->work ? r->work->stats.seconds[RX_DEMODULATE] + r->work->stats.seconds[RX_LDPC] : 0;
    if (r->count < r->needed && !r->finishing) {
        return;
    }
    r->waiting = r->needed = 0;
    for (;;) {
        int b = (r->position + BLOCK - 1) / BLOCK, blocks = r->count / BLOCK;
        for (; b + 1 + WINDOW <= blocks; b++) {
            add_sums(r, b, b + 1 + WINDOW);
            if (repeats(r, b))
                break;
        }
        r->position = b * BLOCK;
        if (b + 1 + WINDOW > blocks || r->position + SEARCH > r->count)
            break;
        int seen = r->seen - r->base; /* still the beginning of the packet that was no use, unless something louder has begun */
        if (r->position < seen + NFFT && energy_at(r, r->position + BLOCK) < 3 * r->seen_energy) {
            r->position += BLOCK;
            continue;
        }
        r->stats.candidates++;
        int ltf = find_training(r, r->position), end = ltf >= 0 ? decode_at(r, ltf) : NOTHING;
        if (end == IN_PACKET)
            break;
        if (end == NEED_MORE) {
            r->waiting = 1;
            break;
        }
        if (end == NOTHING && ltf >= 0)
            r->seen = r->base + ltf, r->seen_energy = energy_at(r, r->position + BLOCK);
        r->position = end > r->position + 16 ? end : r->position + (end == NOTHING ? AFTER_NOTHING : 16);
    }
    double jobs = r->work ? r->work->stats.seconds[RX_DEMODULATE] + r->work->stats.seconds[RX_LDPC] - before : 0;
    r->stats.seconds[RX_FIND] += now() - start - jobs;
}

static void make_room(rx *r, int samples)
{
    if (r->count + samples <= r->capacity)
        return;
    int from = r->position < r->count ? r->position : r->count;
    from = from > KEEP ? (from - KEEP) / BLOCK * BLOCK : 0;
    memmove(r->re, r->re + from, (r->count - from) * sizeof *r->re);
    memmove(r->im, r->im + from, (r->count - from) * sizeof *r->im);
    int blocks = from / BLOCK;
    add_sums(r, blocks, blocks);
    sums zero = r->sum[blocks];
    for (int i = blocks; i <= r->summed; i++) {
        sums s = r->sum[i];
        r->sum[i - blocks] = (sums){s.re - zero.re, s.im - zero.im, s.power - zero.power, s.cre - zero.cre, s.cim - zero.cim,
                                 s.dre - zero.dre, s.dim - zero.dim};
    }
    r->summed -= blocks;
    r->count -= from, r->position -= from, r->needed -= from, r->base += from;
}

/* Start afresh at that stream position. */
static void restart(rx *r, int64_t base)
{
    r->base = base;
    r->count = r->position = r->summed = r->needed = 0;
}

/* The scale all those samples share, or -1. */
static int shared_shift(const uint8_t *scale, int samples)
{
    uint8_t first = scale[0], differ = 0;
    for (int i = 0; i < samples; i++)
        differ |= scale[i] ^ first;
    return differ ? -1 : first;
}

/* Whether the raw block is mostly a steady tone: the drone's radio leaks its carrier between packets. A tone looks the
 * same LAG samples later, packets and noise do not. */
static int is_tone(const rx *r, int at)
{
    enum { LAG = 5 };
    int32x4_t power = vdupq_n_s32(0), re = power, a = power, b = power;
    for (int i = at; i < at + r->raw; i += 16) {
        int8x16_t x = vld1q_s8(r->raw_i + i), y = vld1q_s8(r->raw_q + i);
        int8x16_t u = vld1q_s8(r->raw_i + i - LAG), v = vld1q_s8(r->raw_q + i - LAG);
        power = vdotq_s32(vdotq_s32(power, x, x), y, y);
        re = vdotq_s32(vdotq_s32(re, x, u), y, v);
        a = vdotq_s32(a, y, u), b = vdotq_s32(b, x, v);
    }
    float p = vaddvq_s32(power), c = vaddvq_s32(re), d = vaddvq_s32(vsubq_s32(a, b));
    return c * c + d * d > 0.36f * p * p;
}

/* A value v stands for the middle of its step, v + 1/2: with v itself, quiet noise of only 0 and -1 would seem as loud as it has -1. */
static float raw_energy(const rx *r, int at)
{
    int shift = shared_shift(r->raw_shift + at, r->raw);
    if (shift < 0) {
        float sum = 0, middle = 0;
        for (int i = at; i < at + r->raw; i++) {
            float x = ldexpf(r->raw_i[i], r->raw_shift[i]), y = ldexpf(r->raw_q[i], r->raw_shift[i]);
            sum += x * x + y * y;
            float step = ldexpf(1, r->raw_shift[i]);
            middle += step * (x + y) + step * step / 2;
        }
        return sum > 0 ? sum + middle : 0; /* lost samples are zeros */
    }
    int32x4_t sum = vdupq_n_s32(0), all = sum;
    const int8x16_t one = vdupq_n_s8(1);
    for (int i = at; i < at + r->raw; i += 16) {
        int8x16_t x = vld1q_s8(r->raw_i + i), y = vld1q_s8(r->raw_q + i);
        sum = vdotq_s32(vdotq_s32(sum, x, x), y, y);
        all = vdotq_s32(vdotq_s32(all, x, one), y, one);
    }
    int squares = vaddvq_s32(sum);
    return squares ? ldexpf(squares + vaddvq_s32(all) + r->raw / 2, 2 * shift) : 0;
}

typedef struct { int32x4_t re, im; } iq4;
static inline iq4 filter4(const resampler *r, const int8_t *x, const int8_t *y, int k)
{
    int32x4_t s[4], t[4];
    for (int j = 0; j < 4; j++) {
        s[j] = t[j] = vdupq_n_s32(0);
        int first = r->first[k + j];
        for (int i = 0; i < TAPS; i += 16) {
            int8x16_t taps = vld1q_s8(r->taps[k + j] + i);
            s[j] = vdotq_s32(s[j], vld1q_s8(x + first + i), taps);
            t[j] = vdotq_s32(t[j], vld1q_s8(y + first + i), taps);
        }
    }
    return (iq4){vpaddq_s32(vpaddq_s32(s[0], s[1]), vpaddq_s32(s[2], s[3])), vpaddq_s32(vpaddq_s32(t[0], t[1]), vpaddq_s32(t[2], t[3]))};
}

/* Turn the raw block at x, y into 20 MS/s. */
static void resample(const resampler *r, const int8_t *x, const int8_t *y, const uint8_t *s, float *re, float *im)
{
    x -= TAPS / 2 - 1, y -= TAPS / 2 - 1, s -= TAPS / 2 - 1;
    int shift = shared_shift(s, r->raw + TAPS - 1);
    if (shift < 0) { /* rare: the scale changes within the block */
        for (int k = 0; k < r->out; k++) {
            re[k] = im[k] = 0;
            for (int i = 0, j = r->first[k]; i < TAPS; i++, j++) {
                float tap = ldexpf(r->taps[k][i] * r->gain, s[j]);
                re[k] += tap * (x[j] + 0.5f), im[k] += tap * (y[j] + 0.5f);
            }
        }
        return;
    }
    float32x4_t gain = vdupq_n_f32(ldexpf(r->gain, shift)), half = vdupq_n_f32(ldexpf(0.5f, shift));
    for (int k = 0;; k = k + 4 < r->out - 4 ? k + 4 : r->out - 4) { /* the last four overlap the ones before */
        iq4 sum = filter4(r, x, y, k);
        vst1q_f32(re + k, vfmaq_f32(half, vcvtq_f32_s32(sum.re), gain));
        vst1q_f32(im + k, vfmaq_f32(half, vcvtq_f32_s32(sum.im), gain));
        if (k == r->out - 4)
            break;
    }
}

/* Turn the raw block at `at` into 20 MS/s. */
static void convert(rx *r, int at)
{
    make_room(r, r->out);
    resample(&r->resampler, r->raw_i + at, r->raw_q + at, r->raw_shift + at, r->re + r->count, r->im + r->count);
    r->count += r->out;
}

/* Whether the block holds more than noise. Also keeps track of the noise. `least`: what a block has that is quieter than a step of its scale. The
 * noise may have been measured on a finer one. */
static int is_loud(rx *r, float energy, float least)
{
    if (energy > 0 && (r->floor_count == 0 || energy < r->lowest))
        r->lowest = energy;
    r->floor_count += energy > 0; /* lost samples are zeros */
    if (r->floor_count == FLOOR_BLOCKS) {
        r->floors[r->floor_at++ % FLOORS] = r->lowest;
        r->floors_known += r->floors_known < FLOORS;
        r->floor_count = 0;
    }
    if (!r->floors_known)
        return 1;
    float floor = r->floors[0];
    for (int i = 1; i < r->floors_known; i++)
        floor = r->floors[i] < floor ? r->floors[i] : floor;
    floor = floor > least ? floor : least;
    return energy > 2 * floor; /* the quietest of many blocks lies some 25 % below the average */
}

static void process_raw(rx *r)
{
    double start = now(), other = 0;
    int unprocessed = 0;
#define PROCESS() do { double t = now(); process(r); other += now() - t; unprocessed = 0; } while (0)
    for (; r->raw_at + r->raw + TAPS / 2 <= r->raw_count; r->raw_at += r->raw) {
        if (r->in_packet) {
            if (collect_block(r, r->raw_at)) {
                double t = now();
                finish_job(r);
                other += now() - t;
            }
            if (r->in_packet || r->resume)
                r->open = 0;
        }
        if (r->resume) {
            int64_t block = (r->raw_base + r->raw_at) / r->raw * r->out;
            if (r->in_packet || r->resume >= block + r->out)
                continue;
            /* The packet ended in this block: look on from there. */
            restart(r, block - r->out);
            convert(r, r->raw_at - r->raw);
            r->position = r->resume - r->base;
            r->resume = 0, r->open = 1;
        }
        int loud = is_loud(r, raw_energy(r, r->raw_at), ldexpf(r->raw / 2, 2 * r->raw_shift[r->raw_at])) && !is_tone(r, r->raw_at);
        r->quiet = loud ? 0 : r->quiet + 1;
        if (!r->open && loud) {
            int before = r->raw_at >= (BEFORE + 1) * r->raw ? BEFORE : 0;
            restart(r, (r->raw_base + r->raw_at) / r->raw * r->out - before * r->out);
            for (int b = before; b > 0; b--)
                convert(r, r->raw_at - b * r->raw);
            r->open = 1;
        }
        r->stats.blocks++;
        if (!r->open)
            continue;
        r->stats.open++;
        convert(r, r->raw_at);
        if (++unprocessed == 8 || r->quiet >= AFTER)
            PROCESS();
        if (r->quiet >= AFTER && !r->waiting) {
            r->finishing = 1;
            PROCESS();
            r->finishing = r->open = 0;
        }
    }
    if (unprocessed)
        PROCESS();
    r->stats.seconds[RX_RESAMPLE] += now() - start - other;
}

static void push_in(rx *r, const int8_t *iq, int samples, int shift)
{
    while (samples > 0) {
        if (r->raw_count == RAW_CAPACITY) {
            int from = r->raw_at - RAW_KEEP * r->raw;
            r->raw_count -= from, r->raw_at -= from, r->raw_base += from;
            memmove(r->raw_i, r->raw_i + from, r->raw_count);
            memmove(r->raw_q, r->raw_q + from, r->raw_count);
            memmove(r->raw_shift, r->raw_shift + from, r->raw_count);
        }
        int n = RAW_CAPACITY - r->raw_count < samples ? RAW_CAPACITY - r->raw_count : samples;
        int8_t *x = r->raw_i + r->raw_count, *y = r->raw_q + r->raw_count;
        for (int i = 0; i < n; i++)
            x[i] = iq ? iq[2 * i] : 0, y[i] = iq ? iq[2 * i + 1] : 0;
        memset(r->raw_shift + r->raw_count, shift, n);
        r->raw_count += n, samples -= n, iq = iq ? iq + 2 * n : iq;
        process_raw(r);
    }
}

/* The packet whose samples are being collected cannot be completed. */
static void give_up(rx *r)
{
    r->in_packet = 0, r->resume = 0;
    r->job->packet.status = RX_CUT_SHORT;
    r->on_packet(r->context, &r->job->packet);
}

void rx_push_raw(rx *r, const int8_t *iq, int samples, int shift) { push_in(r, iq, samples, shift); }

void rx_push_silence(rx *r, int samples)
{
    if (r->in_packet && samples > MOST_LOST)
        give_up(r);
    push_in(r, NULL, samples, 0);
}

void rx_push_20m(rx *r, const float *iq, int samples)
{
    for (int at = 0; at < samples; at += PUSH) {
        int n = samples - at < PUSH ? samples - at : PUSH;
        make_room(r, n);
        for (int i = 0; i < n; i++)
            r->re[r->count + i] = iq[2 * (at + i)], r->im[r->count + i] = iq[2 * (at + i) + 1];
        r->count += n;
        process(r);
    }
}

void rx_finish(rx *r)
{
    r->finishing = 1;
    if (r->in_packet)
        give_up(r);
    else if (!r->raw || r->open)
        process(r);
}

static double bessel_i0(double x)
{
    double sum = 1, term = 1;
    for (int k = 1; k < 30; k++)
        term *= x * x / (4.0 * k * k), sum += term;
    return sum;
}

static void make_resampler(resampler *r, int raw, int out)
{
    /* Low-pass at 10 MHz (Kaiser window), one row for each 20 MS/s sample made from a raw block. */
    int sum_wanted = 90 * raw / out;
    r->raw = raw, r->out = out, r->gain = 1.0f / sum_wanted;
    for (int k = 0; k < out; k++) {
        int sum = 0, most = 0;
        double part = (double)(k * raw % out) / out, row[TAPS], total = 0;
        for (int i = 0; i < TAPS; i++) {
            double t = i - (TAPS / 2 - 1) - part, u = t / (TAPS / 2), x = TAU / 2 * t * out / raw;
            row[i] = (fabs(x) < 1e-9 ? 1 : sin(x) / x) * bessel_i0(4 * sqrt(fabs(1 - u * u) * (fabs(u) <= 1)));
            total += row[i];
        }
        for (int i = 0; i < TAPS; i++) {
            r->taps[k][i] = lround(row[i] / total * sum_wanted);
            sum += r->taps[k][i];
            most = r->taps[k][i] > r->taps[k][most] ? i : most;
        }
        r->taps[k][most] += sum_wanted - sum; /* the same gain for every row */
        r->first[k] = k * raw / out;
    }
}

rx_job *rx_job_new(void) { return calloc(1, sizeof(rx_job)); }
void rx_job_free(rx_job *j) { free(j); }
rx_packet *rx_job_packet(rx_job *j) { return &j->packet; }
rx_work *rx_work_new(void) { return calloc(1, sizeof(rx_work)); }
void rx_work_free(rx_work *w) { free(w); }
const rx_stats *rx_work_stats(const rx_work *w) { return &w->stats; }

rx *rx_new(double offset_hz, int raw_rate, void (*on_packet)(void *, const rx_packet *),
           rx_job *(*hand_over)(void *, rx_job *), void *context)
{
    if (raw_rate != 30720000 && raw_rate != 27000000 && raw_rate != 22400000 && raw_rate != 0)
        return NULL;
    make_tables();
    rx *r = calloc(1, sizeof *r);
    if (!r)
        return NULL;
    r->job = rx_job_new(), r->work = hand_over ? NULL : rx_work_new();
    if (!r->job || (!r->work && !hand_over))
        return rx_free(r), NULL;
    r->raw = raw_rate == 27000000 ? 432 : raw_rate == 22400000 ? 224 : raw_rate ? 192 : 0;
    r->out = raw_rate == 27000000 ? 320 : raw_rate == 22400000 ? 200 : 125;
    r->capacity = raw_rate ? NEAR : CAPACITY;
    r->on_packet = on_packet, r->hand_over = hand_over, r->context = context;
    r->raw_count = r->raw_at = RAW_KEEP * r->raw, r->raw_base = -r->raw_at; /* silence for the filter to look back on */

    r->offset = TAU * offset_hz / 20e6;
    for (int t = 0; t < NFFT; t++) {
        r->untune[t] = (cf){cos(r->offset * t), -sin(r->offset * t)};
        double re = 0, im = 0;
        for (int k = -26; k <= 26; k++) {
            double angle = (TAU * k / NFFT + r->offset) * t;
            re += L_LTF[k + 26] * cos(angle) / NFFT, im += L_LTF[k + 26] * sin(angle) / NFFT;
        }
        r->ltf_re[t] = re, r->ltf_im[t] = im, r->ltf_energy += re * re + im * im;
    }

    if (raw_rate)
        make_resampler(&r->resampler, r->raw, r->out);
    return r;
}
void rx_free(rx *r)
{
    if (r)
        free(r->job), free(r->work);
    free(r);
}

void rx_set_min_rounds(rx *r, int rounds) { r->work->min_rounds = rounds; }

void rx_add_stats(rx_stats *sum, const rx_stats *s)
{
    for (int i = 0; i < RX_STAGES; i++)
        sum->seconds[i] += s->seconds[i];
    sum->candidates += s->candidates, sum->headers += s->headers, sum->codewords += s->codewords, sum->rounds += s->rounds;
    sum->blocks += s->blocks, sum->open += s->open;
}

rx_stats rx_get_stats(const rx *r)
{
    rx_stats s = r->stats;
    if (r->work)
        rx_add_stats(&s, &r->work->stats);
    return s;
}
