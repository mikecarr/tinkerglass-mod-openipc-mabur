#include "power.h"

#include <stdio.h>

#include "own.h"

enum { FILTER_20_MHZ = 2, FRONT = 2 };

int own_set_power(void)
{
    struct fpvos_l1c_tx_tlm state = {0};
    char country[4] = "";
    uint32_t region = s2_detect_region_block(country);
    if (s2_bridge_tx_pwr_init(region, OWN_POWER, &state, 3000))
        return printf("the radio has no calibration or no temperatures (%x, %x)\n", state.valid_mask, state.temp_flags), -1;
    int r = s2_bridge_tx_pwr_set(OWN_MHZ * 1000, FRONT, 2, 0, 0, OWN_POWER, FILTER_20_MHZ, 0, &state, 2000);
    int power = (int8_t)(state.solved_word1 >> 8);
    printf("power %.1f dBm, rules of %s, amplifiers %d and %d C, chip %.1f C\n", power / 2.0, country, (int8_t)state.temps_word,
           (int8_t)(state.temps_word >> 8), (int16_t)(state.temps_word >> 16) / 10.0);
    if (r || state.reject_mask || power > OWN_POWER)
        return printf("the radio refuses, or would use more power (%d, %x)\n", r, state.reject_mask), -1;
    return 0;
}
