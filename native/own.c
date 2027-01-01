#include "own.h"

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include "ar8030_tx.h"

enum { DOUBLINGS = 3 };

volatile sig_atomic_t own_stopped;
static void stop(int s) { (void)s; own_stopped = 1; }
static s2_load_plan firmware;

/* fpvOS's settings double the rate four times on the way to 247 MHz, which takes up to 15.4 million samples a second. With three it is twice that. */
void own_settings_at(uint32_t address, size_t count, double rate, uint32_t s[36])
{
    ar8030_s2_build_txdfe_desc(address, count, 0x60, s);
    s[1] = (s[1] & ~(15u << 24)) | DOUBLINGS << 24;
    s[12] = rate * (1 << DOUBLINGS) / 247e6 * (1 << 29) + 0.5;
    s[16] = (s[16] & ~(0xffu << 16)) | (0xffu >> DOUBLINGS) << 16; /* the doublings to leave out */
}

void own_settings(size_t count, double rate, uint32_t s[36]) { own_settings_at(S2_TX_BUF_BASE, count, rate, s); }

size_t own_read_samples(const char *name, int16_t *iq, size_t most)
{
    FILE *f = fopen(name, "rb");
    if (!f)
        return perror(name), 0;
    size_t count = fread(iq, 4, most, f);
    int more = fgetc(f) != EOF;
    fclose(f);
    if (more || !count || count % 1024)
        return fprintf(stderr, "%s: needs a multiple of 1024 samples, up to %zu\n", name, most), 0;
    for (size_t i = 0; i < 2 * count; i++)
        if (abs(iq[i]) > 2047)
            return fprintf(stderr, "%s: more than 12 bits\n", name), 0;
    return count;
}

static const uint8_t *read_image(const char *name, size_t most, size_t *length)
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

int own_read_firmware(void)
{
    size_t ap, l1c;
    if (!(firmware.ap = read_image("fpvos_ap.bin", TG_S2DSP_AP_STANDALONE_MAX, &ap)) ||
        !(firmware.l1c = read_image("fpvos_l1c_standalone.bin", 65536, &l1c)))
        return -1;
    firmware.ap_len = ap, firmware.l1c_len = l1c;
    return 0;
}

int own_take(void)
{
    s2_rx_stats tuned;
    for (int s[] = {SIGINT, SIGTERM, SIGHUP, SIGALRM}, i = 0; i < 4; i++)
        signal(s[i], stop);
    signal(SIGPIPE, SIG_IGN);
    alarm(60);
    if (s2_radio_load_volatile(&firmware, (const volatile int *)&own_stopped))
        return printf("the radio does not take the firmware\n"), -1;
    if (s2_bridge_tune_5g(OWN_MHZ, 1 << OWN_LANE, &tuned, 5000))
        return printf("the radio does not go to %d MHz\n", OWN_MHZ), -1;
    return 0;
}

int own_give_back(void)
{
    if (own_stopped)
        printf("stopped early\n");
    for (int i = 0; i < 2; i++)
        if (!s2_radio_stock(1))
            return printf("DJI's radio is back\n"), 0;
    return printf("DJI'S RADIO IS NOT BACK: restart the goggles\n"), -1;
}
