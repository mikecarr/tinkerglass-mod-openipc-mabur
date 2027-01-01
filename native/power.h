#pragma once
enum { OWN_POWER = -8 }; /* half dBm: -4 dBm, 0.4 mW, the least that DJI's calibration has */
int own_set_power(void); /* for the front antenna at OWN_MHZ. -1: the radio refuses, or would use more; nothing may be sent then */
