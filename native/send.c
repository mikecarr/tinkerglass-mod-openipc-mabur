/* Sends a few packets with the goggles' own transmitter, on channel 161 and with the lowest power that DJI's calibration has: -4 dBm, 0.4 mW.
 *
 *   send ROUNDS WAVE...      every WAVE ROUNDS times, in turns, 0.2 s apart; 30 packets at most. WAVE: pairs of 16-bit samples, 24 million a
 *                            second, up to 4096, 500 kHz below the middle, where the radio is then (loopback.py single)
 *   send 0 WAVE              sends nothing: only asks the radio for its power and temperatures
 *
 * One amplifier and the front antenna, as the fpvOS mod uses them. Its firmware, built with fpvos.patch, has to be in the current folder. It
 * works out the gain with DJI's calibration of these goggles, and refuses to send when it is too hot, too often or too long. Whatever
 * goes wrong, nothing more is sent and DJI's firmware is started again. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "ar8030_tx.h"
#include "fpvos_join_defaults.h"
#include "own.h"

enum { MOST_WAVES = 4, MOST_ROUNDS = 10, MOST_PACKETS = 30, MOST_SAMPLES = 4096, RATE = 24000000, POWER = -8 /* half dB */, FILTER_20_MHZ = 2, FRONT = 2 };

static struct { int16_t iq[2 * MOST_SAMPLES]; size_t count; } waves[MOST_WAVES];

static int set_power(void)
{
    struct fpvos_l1c_tx_tlm state = {0};
    char country[4] = "";
    uint32_t region = s2_detect_region_block(country);
    if (s2_bridge_tx_pwr_init(region, POWER, &state, 3000))
        return printf("the radio has no calibration or no temperatures (%x, %x)\n", state.valid_mask, state.temp_flags), -1;
    int r = s2_bridge_tx_pwr_set(OWN_MHZ * 1000, FRONT, 2, 0, 0, POWER, FILTER_20_MHZ, 0, &state, 2000);
    int power = (int8_t)(state.solved_word1 >> 8);
    printf("power %.1f dBm, rules of %s, amplifiers %d and %d C, chip %.1f C\n", power / 2.0, country, (int8_t)state.temps_word,
           (int8_t)(state.temps_word >> 8), (int16_t)(state.temps_word >> 16) / 10.0);
    if (r || state.reject_mask || power > POWER)
        return printf("the radio refuses, or would use more power (%d, %x)\n", r, state.reject_mask), -1;
    return 0;
}

static int send_wave(int i)
{
    ar8030_s2_rfc_tx_fe_opts pins = {0};
    ar8030_s2_rfc_tx_prog steps;
    s2_rfc_splice_res result = {0};
    uint32_t settings[AR8030_S2_TXDFE_DESC_WORDS];
    uint8_t gain;
    fpvos_join_tx_defaults(&pins, &gain, 0);
    pins.rx_mute = 0; /* nothing is received meanwhile, and the other two antennas are not even on */
    own_settings(waves[i].count, RATE, settings);
    if (ar8030_s2_build_rfc_tx_prog_ex(AR8030_S2_TX_5G_SPI_PORT, 1, AR8030_S2_TX_GAIN_SAFE_MIN, 0x20, /* the firmware puts in the gain for the power */
                                       ar8030_s2_txdfe_burst_ticks_at(waves[i].count, RATE), &pins, &steps))
        return printf("the steps for sending cannot be made\n"), -1;
    if (s2_bridge_tx_stage(waves[i].iq, waves[i].count, 4000))
        return printf("the radio does not take the samples\n"), -1;
    if (s2_bridge_rfc_txdfe_splice(0, steps.spi_words, steps.spi_count, steps.desc_words, steps.desc_count, settings, &result, 2000))
        return printf("the radio did not send (%x)\n", result.status), -1;
    return 0;
}

int main(int argc, char **argv)
{
    int count = argc - 2, sent = 0;
    char *end = "x";
    long rounds = argc > 1 ? strtol(argv[1], &end, 10) : -1;
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (count < 1 || count > MOST_WAVES || *end || end == argv[1] || rounds < 0 || rounds > MOST_ROUNDS || rounds * count > MOST_PACKETS)
        return fprintf(stderr, "send ROUNDS WAVE...: %d rounds, %d waves and %d packets at most\n", MOST_ROUNDS, MOST_WAVES, MOST_PACKETS), 2;
    for (int i = 0; i < count; i++)
        if (!(waves[i].count = own_read_samples(argv[2 + i], waves[i].iq, MOST_SAMPLES)))
            return 2;
    if (own_read_firmware())
        return 2;
    const char *pause = getenv("SEND_PAUSE_MS"); /* for the tests */
    int bad = own_take() || set_power();
    for (int n = 0; n < rounds * count && !bad && !own_stopped; n++) {
        bad = send_wave(n % count);
        sent += !bad;
        usleep(pause ? atoi(pause) * 1000 : 200000);
    }
    printf("%d packets sent\n", sent);
    return own_give_back() || bad || own_stopped;
}
