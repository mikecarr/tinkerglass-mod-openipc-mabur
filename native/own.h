/* What loop.c and send.c share: the goggles' own radio with fpvOS's firmware, built with fpvos.patch. It goes to the radio's memory only. */
#pragma once
#include <signal.h>
#include <stddef.h>
#include <stdint.h>

#include "s2_loader.h"
#include "tg_fpvos_contract.h"

enum { OWN_MHZ = 5805, OWN_LANE = TG_S2DSP_TXDFE_5G_LANE };

extern volatile sig_atomic_t own_stopped; /* by a signal, or after a minute */

/* How the transmitter is to play `count` samples of S2_TX_BUF_BASE, at 8 to 30.8 million a second. */
void own_settings(size_t count, double rate, uint32_t settings[36]);
void own_settings_at(uint32_t address, size_t count, double rate, uint32_t settings[36]); /* or of there */

/* Reads pairs of 16-bit samples, which the transmitter takes 12 bits of. Returns how many, or 0 and says why: it must be a multiple of 1024. */
size_t own_read_samples(const char *name, int16_t *iq, size_t most);

/* Reads the firmware from the current folder. Nothing happens to the radio yet. */
int own_read_firmware(void);

/* Starts it and goes to OWN_MHZ. Whatever it returns, own_give_back() has to follow: it starts DJI's firmware again. */
int own_take(void);
int own_give_back(void);
