/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Shows H.265 pictures on the goggles' screen, with their hardware decoder. One screen in a program's life: only its end
 * frees the decoder and the video plane, so end it with _exit() soon after screen_close(). */
#pragma once
#include <signal.h>
#include <stdint.h>

typedef struct { long submitted, decoded, shown, errors; } screen_stats;

int screen_size(const uint8_t *picture, int bytes, int *width, int *height); /* 0, or -1 if it does not say */
/* Hides DJI's menu and takes the video plane, waiting up to 25 s for that. 0, or -1 with a message. */
int screen_open(int width, int height, const volatile sig_atomic_t *stop);
/* 0; -1 if the decoder has stopped working: end the program. */
int screen_picture(const uint8_t *data, int bytes, uint64_t pts_us);
int screen_back_pressed(void); /* since screen_open */
screen_stats screen_get_stats(void);
void screen_close(void); /* DJI's menu again */
