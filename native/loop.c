/* Sends samples through the goggles' own transmitter and records them again inside the radio's chip, with the amplifiers off. So it shows,
 * without an antenna in use, whether the transmitter can play a Wi-Fi packet, which is wider than what fpvOS sends with it.
 *
 *   loop OUTPUT WAVE:RATE:GAIN...    WAVE: pairs of 16-bit samples, RATE: thousands a second, GAIN: the chip's, 0 to 70
 *   loop stock                       only gives the radio back to DJI's firmware
 *
 * OUTPUT.0 is a test tone of 2 MHz that the chip makes itself, OUTPUT.1 the first WAVE, and so on: pairs of 16-bit samples of two
 * antennas, in turns, 27 million a second. It needs fpvOS's firmware for the radio, built with fpvos.patch, in the current folder. That goes to
 * the radio's memory only. At the end, whatever happens, DJI's own is started again. There is nothing in here that transmits. */
#include <stdio.h>
#include <string.h>

#include "own.h"

enum {
    MOST_WAVES = 8, TONE_KHZ = 2000, TONE_LEVEL = 762, MOST_GAIN = 70, RECORDED = 27000,
    SETTINGS = 0x733f8400, /* where the radio's firmware looks for them: L1C_TXDFE_DESC_SHM */
};

typedef struct { int16_t iq[2 * S2_TX_MAX_SAMPLES]; size_t count; double rate; int gain; } wave;
static wave waves[MOST_WAVES];

static int read_wave(const char *text, wave *w)
{
    char name[256];
    int khz, end = 0;
    if (sscanf(text, "%255[^:]:%d:%d%n", name, &khz, &w->gain, &end) != 3 || text[end] || khz < 8000 || khz > 30800 || w->gain < 0 || w->gain > MOST_GAIN)
        return fprintf(stderr, "%s: not WAVE:RATE:GAIN, or not possible\n", text), -1;
    w->rate = khz * 1e3;
    if (!(w->count = own_read_samples(name, w->iq, S2_TX_MAX_SAMPLES)))
        return -1;
    if (w->count < 1.022e-3 * w->rate) /* it must not run dry while it is recorded */
        return fprintf(stderr, "%s: needs to take 1.022 ms\n", name), -1;
    return 0;
}

static int play_and_record(const wave *w, const char *output, int number)
{
    static int16_t recorded[4 * RECORDED];
    struct fpvos_l1c_tx_tlm state = {0};
    uint32_t settings[36];
    char name[512];
    if (w) {
        own_settings(w->count, w->rate, settings);
        if (s2_bridge_tx_stage(w->iq, w->count, 4000) || s2_bridge_write_shm(SETTINGS, settings, sizeof settings, 2000))
            return printf("%d: the radio does not take the samples\n", number), -1;
    }
    int r = s2_bridge_tx_loopback(OWN_LANE, w ? w->gain : MOST_GAIN, 0, 0, 0, w != NULL, TONE_KHZ, TONE_LEVEL, 0, &state, 3000);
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

int main(int argc, char **argv)
{
    int count = argc - 2, bad = 1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (argc == 2 && !strcmp(argv[1], "stock"))
        return own_give_back() != 0;
    if (count < 1 || count > MOST_WAVES)
        return fprintf(stderr, "loop OUTPUT WAVE:RATE:GAIN... | loop stock\n"), 2;
    for (int i = 0; i < count; i++)
        if (read_wave(argv[2 + i], &waves[i]))
            return 2;
    if (own_read_firmware())
        return 2;
    if (!own_take()) {
        bad = play_and_record(NULL, argv[1], 0);
        for (int i = 0; i < count && !bad && !own_stopped; i++)
            bad = play_and_record(&waves[i], argv[1], i + 1);
        struct fpvos_l1c_tx_tlm state;
        bad |= s2_bridge_tx_loopback(OWN_LANE, 0, 0, 1, 0, 0, 0, 0, 0, &state, 2000);
    }
    return own_give_back() || bad || own_stopped;
}
