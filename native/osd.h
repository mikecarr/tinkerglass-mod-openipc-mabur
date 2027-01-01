/* Draws the flight controller's OSD above the video: a card that tinkerglass shows (tg_popup.h), in Betaflight's font. */
#pragma once
#include <stdint.h>

int osd_open(const char *fonts); /* the folder with osd-text.dpf and osd-icons.dpf. 0, or -1 with a message */
int osd_show(int rows, int cols, const uint16_t *cells); /* draws what has changed; 0, or -1 with a message */
void osd_rec(int rows, int cols, uint16_t *cells); /* writes REC where nothing is, at the right if possible */
void osd_bar(const char *text); /* for the next osd_show: two lines about the link at the bottom left, above what the drone shows there. Their parts, which
                                 * stand one above the other, are separated by tabs. Needs stats.gfont in the folder of fonts. "": none */
void osd_clean(void); /* removes the card, also one left by a program that crashed, but nobody else's */
