/* Which pictures may go to the decoder: after damage none until the next key picture. */
#pragma once
#include "video.h"

typedef struct { int open, last_number; long shown, held; } gate; /* starts as {0} */

int gate_pass(gate *, const picture *); /* 1: give it to the decoder */
