/* Stands in for fpvOS's s2_loader.c and the radio behind it, for native/loop.c. It plays the samples at the rate that their settings mean
 * (247 MHz * ratio / 2^doublings) and gives back what the radio would record at 27 MS/s. Every call goes to $FAKE_S2_LOG; the one
 * named in $FAKE_S2_FAIL fails. With $FAKE_S2_AMPLIFIER the radio says that an amplifier is on, $FAKE_S2_POWER is the power it says it uses (half dB). */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "s2_loader.h"
#include "tg_fpvos_contract.h"

static uint32_t settings[36];
static int16_t wave[2 * S2_TX_MAX_SAMPLES], ring[4 * 27000];
static size_t count;

static int call(const char *name, const char *format, ...)
{
    const char *fail = getenv("FAKE_S2_FAIL");
    FILE *log = fopen(getenv("FAKE_S2_LOG"), "a");
    va_list a;
    va_start(a, format);
    fprintf(log, "%s ", name);
    vfprintf(log, format, a);
    fprintf(log, "\n");
    fclose(log);
    va_end(a);
    return fail && !strcmp(fail, name) ? -1 : 0;
}

int s2_radio_load_volatile(const s2_load_plan *p, const volatile int *stop) { (void)stop; return call("load", "%zu %zu", p->ap_len, p->l1c_len); }
int s2_radio_stock(int wait) { return call("stock", "%d", wait); }
int s2_bridge_tune_5g(uint32_t mhz, uint32_t lanes, s2_rx_stats *out, int ms) { (void)out, (void)ms; return call("tune", "%u %u", mhz, lanes); }

int s2_bridge_tx_stage(const void *iq, size_t n, int ms)
{
    (void)ms;
    memcpy(wave, iq, 4 * n);
    count = n;
    return call("stage", "%zu", n);
}

int s2_bridge_write_shm(uint32_t address, const void *data, size_t length, int ms)
{
    (void)ms;
    if (address != 0x733f8400 || length != sizeof settings)
        return -1;
    memcpy(settings, data, length);
    return call("settings", "%08x %08x %08x", settings[1], settings[12], settings[16]);
}

int s2_bridge_tx_loopback(uint8_t lane, uint8_t gain, int again, int stop, int no_dc, int from_memory, int16_t khz, uint16_t amplitude,
                          int32_t rx_gain, struct fpvos_l1c_tx_tlm *out, int ms)
{
    (void)again, (void)no_dc, (void)amplitude, (void)rx_gain, (void)ms;
    memset(out, 0, sizeof *out);
    if (stop)
        return call("end", "%d", lane);
    if (getenv("FAKE_S2_AMPLIFIER"))
        out->tx_lpf_cap = 1 << 16;
    double rate = 247e6 * settings[12] / (1 << 29) / (1 << (settings[1] >> 24 & 15));
    for (int i = 0; i < 27000; i++) {
        double re = 0, im = 0;
        if (from_memory) {
            double at = i * rate / 27e6;
            for (int k = (int)at - 20; k <= (int)at + 21; k++) {
                double d = at - k, w = k < 0 || k >= (int)count ? 0 : d ? sin(M_PI * d) / (M_PI * d) * (0.5 + 0.5 * cos(M_PI * d / 21.5)) : 1;
                re += w * wave[2 * (k < 0 || k >= (int)count ? 0 : k)], im += w * wave[2 * (k < 0 || k >= (int)count ? 0 : k) + 1];
            }
        } else {
            re = 700 * cos(2 * M_PI * khz * 1e3 * i / 27e6), im = 700 * sin(2 * M_PI * khz * 1e3 * i / 27e6);
        }
        ring[4 * i] = lrint(re), ring[4 * i + 1] = lrint(im);
    }
    return call("loopback", "%d %d %d", lane, gain, from_memory);
}

int s2_bridge_read_shm(uint32_t address, void *out, size_t length, int ms)
{
    (void)ms;
    uint32_t at = address - TG_S2DSP_IQ_RING_BASE;
    if (length > 4096 || at > sizeof ring - length)
        return -1;
    memcpy(out, (char *)ring + at, length);
    return at ? 0 : call("read", "%zu", length);
}

uint32_t s2_detect_region_block(char country[4]) { strcpy(country, "US"); return 0; }

int s2_bridge_tx_pwr_init(uint32_t region, int32_t most, struct fpvos_l1c_tx_tlm *out, int ms)
{
    (void)ms;
    memset(out, 0, sizeof *out);
    return call("limit", "%u %d", region, most);
}

int s2_bridge_tx_pwr_set(uint32_t khz, uint8_t antenna, uint8_t mode, uint8_t two, uint8_t papr, int8_t power, uint8_t filter, int dry,
                         struct fpvos_l1c_tx_tlm *out, int ms)
{
    (void)mode, (void)papr, (void)dry, (void)ms;
    const char *says = getenv("FAKE_S2_POWER");
    memset(out, 0, sizeof *out);
    out->solved_word1 = (uint32_t)(uint8_t)(says ? atoi(says) : power) << 8;
    out->reject_mask = getenv("FAKE_S2_REJECT") != NULL;
    return call("power", "%u %d %d %d %d", khz, antenna, two, power, filter);
}

int s2_bridge_rfc_txdfe_splice(uint32_t when, const uint32_t *spi, size_t spis, const uint32_t *steps, size_t count_of_steps, const uint32_t desc[36],
                               s2_rfc_splice_res *out, int ms)
{
    (void)spi, (void)steps, (void)ms;
    out->status = 1;
    int r = call("send", "%u %zu %zu %08x %08x %08x %zu", when, spis, count_of_steps, desc[1], desc[12], desc[16], count);
    if (r)
        out->status = 0xe000002a;
    return r;
}
