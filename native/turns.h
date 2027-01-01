/* Receives with the goggles' own radio without a gap and sends in between, at a given moment. Needs fpvOS's firmware with fpvos.patch, started and on
 * its channel (own.h), and the power set (power.h). */
#pragma once
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

enum { TURNS_RATE = 22400000, TURNS_BLOCK = 11200, TURNS_MOST = 4096, TURNS_AHEAD = 56000 /* 2.5 ms: the orders' way to the radio */ };

typedef struct turns turns;
typedef struct { long blocks, lost, sent, late, withdrawn; int power, gain[4], hot; } turns_stats; /* lost: samples; late: asked for too late. power: half dBm */

/* `antenna`: 0 to 3. `gain`: steps of 2 dB down from the most, or -1: the radio's own choice. */
typedef struct {
    int antenna, gain;
    const volatile sig_atomic_t *stopped;
    /* TURNS_BLOCK pairs, of which `first` is the number of the first. lost: how many are missing before them. Must not take longer than they do. */
    void (*on_samples)(void *, turns *, const int16_t *iq, int64_t first, int lost);
    void *context;
} turns_plan;

void turns_gain(turns *, int steps); /* from now on, as in the plan. From any thread */
turns_stats turns_so_far(turns *);

int turns_run(const turns_plan *, turns_stats *); /* until stopped: 0. -1: the radio stopped or refuses; says why */

/* Sends these samples, 24 million a second, a multiple of 1024 up to TURNS_MOST, so that the first is on the air when sample `at` is. 0, or -1: another is
 * still waiting, or it is less than TURNS_AHEAD from now. From any thread. */
int turns_send(turns *, const int16_t *iq, size_t count, int64_t at);
