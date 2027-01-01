#include "wave.h"

#include <math.h>
#include <string.h>

#include "tx.h"

enum { LEVEL = 500 /* as fpvOS uses for its replies */, LEAD = 240, TAPS = 32, UP = 6, DOWN = 5, CIRCLE = 48, MOST = 2047 };

static int16_t limited(double x) { return lrint(x > MOST ? MOST : x < -MOST ? -MOST : x); }

int wave_make(const uint8_t *frame, int length, int16_t *out)
{
    static int16_t iq[2 * TX_MOST_SAMPLES];
    static double taps[UP][TAPS];
    if (!taps[0][0])
        for (int p = 0; p < UP; p++) {
            double sum = 0;
            for (int i = 0; i < TAPS; i++) {
                double at = i - (TAPS / 2 - 1) - (double)p / UP, edge = at / (TAPS / 2 + 1);
                sum += taps[p][i] = (fabs(at) < 1e-9 ? 1 : sin(M_PI * at) / (M_PI * at)) * (0.42 + 0.5 * cos(M_PI * edge) + 0.08 * cos(2 * M_PI * edge));
            }
            for (int i = 0; i < TAPS; i++)
                taps[p][i] /= sum;
        }
    int count = tx_packet(frame, length, LEVEL, iq), made = LEAD + (count + TAPS) * UP / DOWN;
    if (!count || made > WAVE_MOST)
        return 0;
    memset(out, 0, 4 * WAVE_MOST);
    for (int n = LEAD - TAPS / 2; n < made; n++) {
        int place = (n - LEAD) * DOWN + 1000 * UP * DOWN, from = place / UP - 1000 * DOWN - (TAPS / 2 - 1); /* always above 0 before it is divided */
        double re = 0, im = 0, turn = -2 * M_PI * (n % CIRCLE) / CIRCLE;
        for (int i = 0; i < TAPS; i++)
            if (from + i >= 0 && from + i < count)
                re += taps[place % UP][i] * iq[2 * (from + i)], im += taps[place % UP][i] * iq[2 * (from + i) + 1];
        out[2 * n] = limited(re * cos(turn) - im * sin(turn)), out[2 * n + 1] = limited(re * sin(turn) + im * cos(turn));
    }
    return (made + 1023) / 1024 * 1024;
}
