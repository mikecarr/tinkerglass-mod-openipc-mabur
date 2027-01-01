/* native/turns.c with fpvOS's simulator of the radio's chip (its sim/), whose programs run as on the goggles: our own firmware (native/fpvos.patch),
 * its checks and its clock. Every antenna's sample says which it is. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "fpvos_l1c_lite.h"
#include "fpvos_cp_mrc.h"
#include "own.h"
#include "power.h"
#include "s2_bus.h"
#include "s2_calib_synth.h"
#include "s2_clock.h"
#include "s2_mmio.h"
#include "sim_ap.h"
#include "sim_dsp.h"
#include "sim_sched.h"
#include "sim_usb.h"
#include "turns.h"

#define CHECK(x) do { if (!(x)) { printf("FAILED line %d: %s\n", __LINE__, #x); sim_sched_dump_state(); exit(1); } } while (0)
enum { ANTENNA = 1, RING = 44800, HOT = 300, BLOCKS = 1700 };

static uint32_t word(uint32_t n, int antenna) { return (n * 2654435761u & ~3u) | antenna; }

static uint64_t made, begun;
static uint32_t arms;
static void on_air(uint64_t now, void *unused)
{
    (void)unused;
    struct fpvos_l1c_mbox m;
    s2_core_id core = s2_bus_current_core();
    s2_bus_set_current_core(S2_CORE_AP); /* whose milliseconds the simulator forgets (see fpvOS's w4_hop_width_fade_test.c): no temperatures without them */
    s2_sim_advance_bb(SIM_SCHED_DEFAULT_QUANTUM_BB);
    s2_bus_set_current_core(core);
    now = s2_clock_bb_ticks64();
    s2_bus_read(FPVOS_L1C_MBOX_GLOBAL, &m, sizeof m);
    if (!m.door2_en || m.rate_mode != FPVOS_L1C_RATE_22M4)
        return;
    if (s2_mmio_stats()->door2_arms != arms)
        arms = s2_mmio_stats()->door2_arms, begun = now, made = 0;
    uint64_t due = (now - begun) * 35 / 192;
    static uint32_t some[RING];
    for (int a = 0; a < 4; a++)
        for (uint64_t n = made; n < due;) {
            uint32_t at = n % RING, count = due - n < RING - at ? due - n : RING - at;
            for (uint32_t i = 0; i < count; i++)
                some[i] = word(n + i, a);
            s2_bus_write(TG_S2DSP_IQ_RING_BASE + a * m.door2_lane_stride + 4 * at, some, 4 * count);
            n += count;
        }
    s2_mmio_door2_commit_samples(due - made);
    made = due;
}

static bool ready(void *unused)
{
    (void)unused;
    struct fpvos_l1c_mbox m;
    struct fpvos_l1c_temp t;
    s2_bus_read(FPVOS_L1C_MBOX_GLOBAL, &m, sizeof m), s2_bus_read(FPVOS_L1C_TEMP_GLOBAL, &t, sizeof t);
    return m.magic == FPVOS_L1C_MAGIC && m.afe_locked == 1 && t.magic == FPVOS_L1C_TEMP_MAGIC && t.pa0_seq && t.pa1_seq && t.die_seq && sim_usb_is_enumerated();
}

static volatile sig_atomic_t stop;
static int64_t asked[64];
static int blocks, asks, hot_asks, wrong, gaps, refused, doubled, gain_before;
static void on_samples(void *unused, turns *t, const int16_t *iq, int64_t first, int lost)
{
    (void)unused;
    static int16_t wave[2 * 3072];
    for (int i = 0; i < TURNS_BLOCK; i++) {
        uint32_t w;
        memcpy(&w, iq + 2 * i, 4);
        wrong += w != word(first + i, ANTENNA);
    }
    gaps += blocks && lost;
    if (blocks == 100)
        gain_before = turns_so_far(t).gain[ANTENNA], turns_gain(t, 26);
    blocks++;
    if (blocks == HOT)
        s2_mmio_set_temps(120, 120, 1200);
    if (blocks % 20 == 10 && blocks > HOT + 1000 && /* the firmware looks every 50 and every 100 ms */ blocks < BLOCKS - 20)
        hot_asks += !turns_send(t, wave, 3072, first + TURNS_BLOCK + 80000);
    if (blocks % 20 == 10 && blocks < HOT - 20) {
        int64_t at = first + TURNS_BLOCK + 80000 + 1237 * asks;
        if (!turns_send(t, wave, 3072, at))
            asked[asks++] = at;
        doubled += !turns_send(t, wave, 3072, at + 50000);
    }
    if (blocks % 20 == 0)
        refused += turns_send(t, wave, 3072, first + TURNS_BLOCK + 20000) != 0; /* too soon */
    stop = blocks >= BLOCKS;
}

int main(void)
{
    sim_sched_cfg_t c = {.board = S2_BOARD_G3, .enable_cp = true, .enable_dsp = true, .enable_fast_mode = true, .seed = 1, .max_wall_ms = 50000, .yield_nop_stride = 64};
    setvbuf(stdout, NULL, _IOLBF, 0);
    CHECK(!sim_sched_init(&c) && !sim_dsp_init(NULL) && !sim_usb_init() && !sim_ap_start());
    CHECK(!sim_sched_run_until(ready, NULL, 150u * S2_CLK_BB_TICKS_SF));
    s2_rx_stats tuned;
    CHECK(!s2_bridge_tune_5g(OWN_MHZ, 0x104, &tuned, 5000));
    CHECK(!s2_calib_synth_stage_shm(0));
    CHECK(!own_set_power());
    s2_mmio_clear_traces();
    sim_sched_set_air_cb(on_air, NULL);

    turns_plan plan = {.antenna = ANTENNA, .gain = 20, .stopped = &stop, .on_samples = on_samples};
    turns_stats s;
    int r = turns_run(&plan, &s);
    printf("result %d, %d blocks, %d wrong samples, %d gaps, %ld lost; %d and %d asked for, %ld sent, %ld late, %ld withdrawn; gain %d\n", r, blocks, wrong, gaps,
           s.lost, asks, hot_asks, s.sent, s.late, s.withdrawn, s.gain[ANTENNA]);

    static s2_tx_burst_rec_t sent[256];
    int count = s2_mmio_read_tx_trace(sent, 256), n = 0;
    double most = 0, least = 1e9;
    for (int i = 0; i < count; i++) {
        double off = ((double)(sent[i].end_bb - begun) * 35 / 192 - asked[n]) / 22.4 - TURNS_MOST * 8 / 122.88; /* the simulator's start is when the amplifier is prepared */
        printf("burst %d: %.1f us from its time, %.1f us long, chains %x, gains %x %x, switches ok %d, %x, %u samples\n", i, off, sent[i].duration_ticks / 122.88,
               sent[i].tx_lane_mask, sent[i].rfic_gain_ch0, sent[i].rfic_gain_ch1, sent[i].cold_switch_ok, sent[i].shmem_addr, sent[i].n_samples);
        most = off > most ? off : most, least = off < least ? off : least, n++;
    }
    CHECK(!r && blocks >= BLOCKS && !wrong && !gaps);
    CHECK(gain_before == 20 && s.gain[ANTENNA] == 26);
    CHECK(asks > 10 && s.sent == asks && count == asks);
    CHECK(hot_asks && s.withdrawn == hot_asks); /* and then not one burst, not even later */
    CHECK(refused == BLOCKS / 20 && !doubled);
    CHECK(most - least < 2 && most < 60 && least > -60);
    for (int i = 0; i < count; i++)
        CHECK(sent[i].cold_switch_ok && !sent[i].loopback_pa_off);
    CHECK(!s2_mmio_stats()->cold_sw_violations && !s2_bus_last_fault()->triggered);
    printf("as it should be\n");
    fflush(stdout);
    _Exit(0);
}
