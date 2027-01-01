/* Stands in for native/turns.c and the radio: the samples come from $FAKE_TURNS (pairs of 16 bits, 22.4 million a second), as fast as they are taken;
 * with $FAKE_TURNS_GAIN they are as if taken with that gain, and get louder and quieter with it, up to where the radio is overdriven;
 * what is to be sent goes to $FAKE_S2_LOG. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "turns.h"

struct turns { int64_t now; turns_stats stats; FILE *log; };

int turns_send(turns *t, const int16_t *iq, size_t count, int64_t at)
{
    (void)iq;
    if (at - t->now < TURNS_AHEAD)
        return -1;
    fprintf(t->log, "send %lld %zu\n", (long long)at, count);
    return t->stats.sent++, 0;
}

void turns_gain(turns *t, int steps)
{
    fprintf(t->log, "gain %d %lld\n", steps, (long long)t->now);
    for (int a = 0; a < 4; a++)
        t->stats.gain[a] = steps;
}

turns_stats turns_so_far(turns *t) { return t->stats; }

int turns_run(const turns_plan *plan, turns_stats *stats)
{
    static int16_t iq[2 * TURNS_BLOCK];
    turns t = {.log = fopen(getenv("FAKE_S2_LOG"), "a")};
    FILE *f = fopen(getenv("FAKE_TURNS"), "rb");
    fprintf(t.log, "turns %d %d\n", plan->antenna, plan->gain);
    for (int a = 0; a < 4; a++)
        t.stats.gain[a] = plan->gain;
    while (!*plan->stopped && fread(iq, 4, TURNS_BLOCK, f) == TURNS_BLOCK) {
        t.now += TURNS_BLOCK;
        const char *taken = getenv("FAKE_TURNS_GAIN");
        float louder = taken ? powf(10, (atoi(taken) - t.stats.gain[plan->antenna]) / 10.0f) : 1;
        for (int i = 0; taken && i < 2 * TURNS_BLOCK; i++) {
            float x = iq[i] * louder;
            iq[i] = x > 1850 ? 1850 : x < -1850 ? -1850 : lrintf(x);
        }
        plan->on_samples(plan->context, &t, iq, t.now - TURNS_BLOCK, 0);
        t.stats.blocks++;
        usleep(1500); /* three times as long as on the air: the decoder is to keep up on a busy computer */
    }
    fclose(t.log), fclose(f);
    *stats = t.stats;
    return *plan->stopped ? 0 : -1;
}
