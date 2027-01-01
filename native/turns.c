#include "turns.h"

#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>

#include "ar8030_tx.h"
#include "fpvos_join_defaults.h"
#include "fpvos_tx_sched.h"
#include "own.h"

enum { LIVE = 0x8000, LIVE_MARK = 0x4c, RATE = 24000000, SLACK = 4480 /* 0.2 ms */, SETTLE = 6 /* blocks */ };
enum { IDLE, WRITE, ANCHOR, READY, WAITING, WITHDRAW, WITHDRAWN };

struct turns {
    const turns_plan *plan;
    pthread_mutex_t mutex;
    turns_stats stats;
    int state, gain, told_gain, settle;
    int16_t wave[2 * TURNS_MOST];
    int64_t at, now;             /* samples: when to send; the newest that was there when the last block left */
    int64_t clock_sample;        /* this many there were */
    uint32_t clock_ticks;        /* at this time */
    uint32_t fires, seq;
    double fed;
    volatile int stop;
};

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

int turns_send(turns *t, const int16_t *iq, size_t count, int64_t at)
{
    int r = -1;
    pthread_mutex_lock(&t->mutex);
    if (count && count <= TURNS_MOST && count % 1024 == 0 && t->state == IDLE && t->settle == 0) {
        if (at - t->now < TURNS_AHEAD) {
            t->stats.late++;
        } else { /* the radio always plays TURNS_MOST */
            memset(t->wave, 0, sizeof t->wave);
            memcpy(t->wave, iq, 4 * count);
            t->at = at, t->state = WRITE, r = 0;
        }
    }
    pthread_mutex_unlock(&t->mutex);
    return r;
}

void turns_gain(turns *t, int steps)
{
    pthread_mutex_lock(&t->mutex);
    t->gain = steps, t->told_gain = 0;
    pthread_mutex_unlock(&t->mutex);
}

turns_stats turns_so_far(turns *t)
{
    pthread_mutex_lock(&t->mutex);
    turns_stats s = t->stats;
    pthread_mutex_unlock(&t->mutex);
    return s;
}

/* What the radio is to be told next. Any of it also tells it that we are still there: without that it sends nothing. */
static int next_order(void *context, s2_duplex_pkt *p)
{
    turns *t = context;
    double now = seconds();
    int some = 1;
    pthread_mutex_lock(&t->mutex);
    uint32_t slot = t->seq & 1;
    if ((t->state == ANCHOR || t->state == READY) && t->at - t->now < TURNS_AHEAD / 2)
        t->stats.late++, t->state = IDLE;
    if (!t->told_gain) {
        *p = (s2_duplex_pkt){.op = S2_DUPLEX_OP_RXGAIN, .a1 = t->gain < 0 ? S2_RXGAIN_AUTO : (uint32_t)t->gain};
        t->told_gain = 1;
    } else if (t->state == WRITE) {
        *p = (s2_duplex_pkt){S2_DUPLEX_OP_WRITE, slot ? S2_TX_SLOT1 : S2_TX_SLOT0, sizeof t->wave, t->wave, sizeof t->wave};
        t->state = ANCHOR;
    } else if (t->state == ANCHOR) { /* 192 ticks of its clock are 35 samples */
        int64_t ticks = t->clock_ticks + (t->at - t->clock_sample) * 192 / 35;
        *p = (s2_duplex_pkt){.op = S2_DUPLEX_OP_ANCHOR, .a0 = (uint32_t)(ticks % FPVOS_SCHED_WRAP)};
        t->state = READY;
    } else if (t->state == READY) {
        *p = (s2_duplex_pkt){.op = S2_DUPLEX_OP_READY, .a0 = slot, .a1 = t->seq};
        t->state = WAITING;
    } else if (t->state == WITHDRAW) { /* writing to it makes it not ready. Otherwise it would go out a period later */
        *p = (s2_duplex_pkt){S2_DUPLEX_OP_WRITE, slot ? S2_TX_SLOT1 : S2_TX_SLOT0, 4, t->wave, 4};
        t->state = WITHDRAWN, t->settle = SETTLE;
    } else if (now - t->fed > 0.02) {
        *p = (s2_duplex_pkt){.op = S2_DUPLEX_OP_HB};
    } else {
        some = 0;
    }
    if (some)
        t->fed = now;
    pthread_mutex_unlock(&t->mutex);
    return some;
}

static int on_slot(const uint8_t slot[S2_FIQ_SLOT_BYTES], void *context)
{
    turns *t = context;
    uint32_t h[16], temperature;
    s2_sched_tlm radio;
    memcpy(h, slot, sizeof h);
    if (h[6] >> 24 != LIVE_MARK || h[7] != 4 * TURNS_BLOCK)
        return printf("the radio does not send what it was asked for\n"), 1;
    s2_sched_tlm_from_slot(slot, &radio);
    memcpy(&temperature, slot + S2_FIQ_TXFLAG_OFF, 4);

    pthread_mutex_lock(&t->mutex);
    int64_t there = t->clock_sample + (int32_t)(h[14] - (uint32_t)t->clock_sample), end = there - (int32_t)(h[14] - h[15]);
    int64_t first = end - TURNS_BLOCK, expected = t->stats.blocks * TURNS_BLOCK + t->stats.lost;
    t->clock_sample = there, t->clock_ticks = h[8], t->now = there;
    int lost = first > expected ? first - expected : 0;
    t->stats.hot = temperature >> 8 & 0xff;
    for (int a = 0; a < 4; a++)
        t->stats.gain[a] = h[13] >> 8 * a & 0xff;
    if (radio.fires != t->fires) {
        t->stats.sent += radio.fires - t->fires;
        t->fires = radio.fires;
        t->state = t->state == WAITING || t->state == WITHDRAW ? IDLE : t->state;
    } else if (t->state == WAITING && there > t->at + SLACK) {
        t->stats.withdrawn++, t->state = WITHDRAW;
    }
    if (t->settle && !--t->settle)
        t->state = IDLE;
    if (t->state == IDLE)
        t->seq = radio.consume_seq;
    int off = !radio.enabled;
    int torn = h[12] != 0;
    t->stats.lost += lost + (torn ? TURNS_BLOCK : 0), t->stats.blocks += !torn;
    pthread_mutex_unlock(&t->mutex);

    if (off)
        return printf("the radio has switched its transmitter off (%x)\n", temperature), 1;
    if (!torn)
        t->plan->on_samples(t->plan->context, t, (const int16_t *)(slot + 64), first, lost);
    return t->stop = *t->plan->stopped, 0;
}

/* One amplifier and the front antenna; the antennas that receive are switched off meanwhile. The longest wave counts for the time it takes. */
static int schedule(void)
{
    ar8030_s2_rfc_tx_fe_opts pins = {0};
    ar8030_s2_rfc_tx_prog steps;
    uint32_t settings[2][36];
    uint8_t gain;
    s2_sched_tlm radio;
    fpvos_join_tx_defaults(&pins, &gain, 0);
    uint32_t ticks = ar8030_s2_txdfe_burst_ticks_at(TURNS_MOST, RATE);
    ticks = ticks < 8 * TURNS_MOST ? 8 * TURNS_MOST : ticks; /* the firmware insists on fpvOS's rate here */
    for (int i = 0; i < 2; i++)
        own_settings_at(i ? S2_TX_SLOT1 : S2_TX_SLOT0, TURNS_MOST, RATE, settings[i]);
    if (ar8030_s2_build_rfc_tx_prog_ex(AR8030_S2_TX_5G_SPI_PORT, 1, AR8030_S2_TX_GAIN_SAFE_MIN, 0x20, ticks, &pins, &steps))
        return -1;
    s2_sched_cfg c = {.flags = S2_SCHED_F_LIVE | S2_SCHED_F_WAIT, .period_q8 = 8000u * 123 * 256, .burst_ticks = ticks,
                      .lat_total = TG_S2DSP_L1C_LITE_RFC_LATENCY_TICKS + AR8030_S2_PRE_SLOT_ADVANCE,
                      .spi_words = steps.spi_words, .spi_cnt = steps.spi_count, .desc_words = steps.desc_words, .desc_cnt = steps.desc_count,
                      .slot_addr = {S2_TX_SLOT0, S2_TX_SLOT1}, .slot_nsamp = {TURNS_MOST, TURNS_MOST}, .txdfe = {settings[0], settings[1]}};
    return s2_bridge_sched_config(&c, &radio, 2000) || s2_bridge_sched_start(0, 0, 0, &radio, 2000);
}

int turns_run(const turns_plan *plan, turns_stats *stats)
{
    static turns t;
    uint32_t blocks = 0;
    s2_sched_tlm radio;
    t = (turns){.plan = plan, .gain = plan->gain, .mutex = PTHREAD_MUTEX_INITIALIZER};
    int bad = schedule();
    if (bad)
        printf("the radio does not take the plan for sending\n");
    else { /* What this thread doesn't fetch in time is lost, so it goes before all ordinary ones, as fpvOS's does. It sleeps between the blocks. */
        struct sched_param urgent = {.sched_priority = 2}, ordinary = {0};
        if (sched_setscheduler(0, SCHED_FIFO, &urgent) && setpriority(PRIO_PROCESS, 0, -10))
            printf("no priority for receiving\n");
        s2_bridge_stream_duplex(S2_STREAM_F_RING | LIVE | plan->antenna, S2_DUPLEX_CONTINUOUS, on_slot, &t, next_order, &t, &t.stop, &blocks, 3000);
        sched_setscheduler(0, SCHED_OTHER, &ordinary);
    }
    s2_bridge_sched_stop(&radio, 2000);
    *stats = t.stats;
    return bad || !t.stop ? -1 : 0;
}
