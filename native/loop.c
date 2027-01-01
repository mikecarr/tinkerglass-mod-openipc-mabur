/* Sends samples through the goggles' own transmitter and records them again inside the radio's chip, with the amplifiers off. So it shows,
 * without an antenna in use, whether the transmitter can play a Wi-Fi packet, which is wider than what fpvOS sends with it.
 *
 *   loop OUTPUT WAVE:RATE:GAIN...    WAVE: pairs of 16-bit samples, RATE: thousands a second, GAIN: the chip's, 0 to 70
 *   loop stock                       only gives the radio back to DJI's firmware
 *
 * OUTPUT.0 is a test tone of 2 MHz that the chip makes itself, OUTPUT.1 the first WAVE, and so on: pairs of 16-bit samples of two
 * antennas, in turns, 27 million a second. It needs fpvOS's firmware for the radio, built with fpvos.patch, in the current folder. That goes to
 * the radio's memory only. At the end, whatever happens, DJI's own is started again. There is nothing in here that transmits. */
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "ar8030_tx.h"
#include "s2_loader.h"
#include "tg_fpvos_contract.h"

enum {
    MOST_WAVES = 8, MHZ = 5805, LANE = TG_S2DSP_TXDFE_5G_LANE, TONE_KHZ = 2000, TONE_LEVEL = 762, MOST_GAIN = 70, RECORDED = 27000,
    SETTINGS = 0x733f8400, /* where the radio's firmware looks for them: L1C_TXDFE_DESC_SHM */
    DOUBLINGS = 3,
};

typedef struct { int16_t iq[2 * S2_TX_MAX_SAMPLES]; size_t count; double rate; int gain; } wave;
static wave waves[MOST_WAVES];

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

/* fpvOS's settings double the rate four times on the way to 247 MHz, which takes up to 15.4 million samples a second. With three it is twice that. */
static void settings_for(const wave *w, uint32_t s[AR8030_S2_TXDFE_DESC_WORDS])
{
    ar8030_s2_build_txdfe_desc(S2_TX_BUF_BASE, w->count, 0x60, s);
    s[1] = (s[1] & ~(15u << 24)) | DOUBLINGS << 24;
    s[12] = w->rate * (1 << DOUBLINGS) / 247e6 * (1 << 29) + 0.5;
    s[16] = (s[16] & ~(0xffu << 16)) | (0xffu >> DOUBLINGS) << 16; /* the doublings to leave out */
}

static int read_wave(const char *text, wave *w)
{
    char name[256];
    int khz, end = 0;
    if (sscanf(text, "%255[^:]:%d:%d%n", name, &khz, &w->gain, &end) != 3 || text[end] || khz < 8000 || khz > 30800 || w->gain < 0 || w->gain > MOST_GAIN)
        return fprintf(stderr, "%s: not WAVE:RATE:GAIN, or not possible\n", text), -1;
    FILE *f = fopen(name, "rb");
    if (!f)
        return perror(name), -1;
    w->rate = khz * 1e3;
    w->count = fread(w->iq, 4, S2_TX_MAX_SAMPLES, f);
    int more = fgetc(f) != EOF;
    fclose(f);
    if (more || w->count % 1024 || w->count < 1.022e-3 * w->rate) /* it must not run dry while it is recorded */
        return fprintf(stderr, "%s: needs a multiple of 1024 samples, up to %u, that take 1.022 ms\n", name, S2_TX_MAX_SAMPLES), -1;
    for (size_t i = 0; i < 2 * w->count; i++)
        if (abs(w->iq[i]) > 2047)
            return fprintf(stderr, "%s: more than 12 bits\n", name), -1;
    return 0;
}

static uint8_t *read_image(const char *name, size_t most, size_t *length)
{
    uint8_t *data = malloc(most + 1);
    FILE *f = fopen(name, "rb");
    *length = f && data ? fread(data, 1, most + 1, f) : 0;
    if (f)
        fclose(f);
    if (*length && *length <= most)
        return data;
    fprintf(stderr, "%s is missing or too long\n", name);
    free(data);
    return NULL;
}

static int play_and_record(const wave *w, const char *output, int number)
{
    static int16_t recorded[4 * RECORDED];
    struct fpvos_l1c_tx_tlm state = {0};
    uint32_t settings[AR8030_S2_TXDFE_DESC_WORDS];
    char name[512];
    if (w) {
        settings_for(w, settings);
        if (s2_bridge_tx_stage(w->iq, w->count, 4000) || s2_bridge_write_shm(SETTINGS, settings, sizeof settings, 2000))
            return printf("%d: the radio does not take the samples\n", number), -1;
    }
    int r = s2_bridge_tx_loopback(LANE, w ? w->gain : MOST_GAIN, 0, 0, 0, w != NULL, TONE_KHZ, TONE_LEVEL, 0, &state, 3000);
    if (state.tx_lpf_cap >> 16 & 0xff)
        return printf("%d: an amplifier is on, which must not be\n", number), -1;
    if (r)
        return printf("%d: the radio did not play it (%d)\n", number, r), -1;
    for (size_t at = 0; at < sizeof recorded; at += 4096) {
        size_t part = sizeof recorded - at < 4096 ? sizeof recorded - at : 4096;
        if (s2_bridge_read_shm(TG_S2DSP_IQ_RING_BASE + at, (char *)recorded + at, part, 2000))
            return printf("%d: what it recorded cannot be read\n", number), -1;
    }
    snprintf(name, sizeof name, "%s.%d", output, number);
    FILE *f = fopen(name, "wb");
    int ok = f && fwrite(recorded, sizeof recorded, 1, f) == 1;
    if (f && fclose(f))
        ok = 0;
    return printf("%d: %s\n", number, ok ? "recorded" : "cannot be written"), ok ? 0 : -1;
}

static int give_back(void)
{
    for (int i = 0; i < 2; i++)
        if (!s2_radio_stock(1))
            return printf("DJI's radio is back\n"), 0;
    return printf("DJI'S RADIO IS NOT BACK: restart the goggles\n"), -1;
}

int main(int argc, char **argv)
{
    int count = argc - 2, bad = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int s[] = {SIGINT, SIGTERM, SIGHUP, SIGALRM}, i = 0; i < 4; i++)
        signal(s[i], stop);
    signal(SIGPIPE, SIG_IGN);
    if (argc == 2 && !strcmp(argv[1], "stock"))
        return give_back() != 0;
    if (count < 1 || count > MOST_WAVES)
        return fprintf(stderr, "loop OUTPUT WAVE:RATE:GAIN... | loop stock\n"), 2;
    for (int i = 0; i < count; i++)
        if (read_wave(argv[2 + i], &waves[i]))
            return 2;
    s2_load_plan plan = {0};
    size_t ap, l1c;
    if (!(plan.ap = read_image("fpvos_ap.bin", TG_S2DSP_AP_STANDALONE_MAX, &ap)) || !(plan.l1c = read_image("fpvos_l1c_standalone.bin", 65536, &l1c)))
        return 2;
    plan.ap_len = ap, plan.l1c_len = l1c;

    alarm(60);
    s2_rx_stats tuned;
    if (s2_radio_load_volatile(&plan, (const volatile int *)&stopped)) {
        printf("the radio does not take the firmware\n");
    } else if (s2_bridge_tune_5g(MHZ, 1 << LANE, &tuned, 5000)) {
        printf("the radio does not go to %d MHz\n", MHZ);
    } else {
        bad = play_and_record(NULL, argv[1], 0);
        for (int i = 0; i < count && !bad && !stopped; i++)
            bad = play_and_record(&waves[i], argv[1], i + 1);
        struct fpvos_l1c_tx_tlm state;
        bad |= s2_bridge_tx_loopback(LANE, 0, 0, 1, 0, 0, 0, 0, 0, &state, 2000);
    }
    if (stopped)
        printf("stopped early\n");
    return give_back() || bad || stopped;
}
