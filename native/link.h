/* SPDX-License-Identifier: GPL-2.0-or-later
 * Between `link`, which has the USB Wi-Fi card and talks with the drone, and livevideo's picture program: a socket, whose two ends' numbers
 * are in $LIVEVIDEO_LINK as "A,B". `link` has A. It sends a link_head and its bytes for each picture and OSD, and once a second two lines of text about the link (osd_bar in osd.h); any byte that comes back asks the
 * drone for a key picture. */
#pragma once
#include <stdint.h>

/* The folder for the user's own files, all of them optional: openipc.toml (livevideo.c), maburgs.toml and mabur.key (link.cpp). Else $LIVEVIDEO_SD */
#define LINK_SD "/mnt/media_rw/sdcard0/OPENIPC"

enum { LINK_PICTURE = 1, LINK_OSD = 2, LINK_STATS = 3, LINK_SIZE = 1 /* in the text: the pictures' size goes here */, LINK_LARGEST = 4 << 20, LINK_POWER = 10, LINK_MAX_POWER = 63 };

typedef struct {
    uint32_t bytes;
    uint8_t kind, whole, extra, unused; /* extra: no other picture needs this one */
    uint32_t pts_us;
    uint16_t number;
    uint8_t rows, cols;                 /* of an OSD: that many characters of 16 bits */
} link_head;

#ifdef __cplusplus
#include <atomic>
#include <functional>
#include <memory>

#include "body_queue.h"
#include "link_card.h"

struct UsbCard {
    std::unique_ptr<maburgs::LinkCard> card;
    std::function<bool(int)> set_power; /* of the open card, 0 to LINK_MAX_POWER in steps of about 0.5 dB; false: not certain that it is set */
};
UsbCard make_card(int channel, maburgs::BodyQueue &);
extern std::atomic<int> drone_ldpc; /* does the drone's last packet have this error correction? -1: the card does not say */

/* Only with link_own.cpp, whose "card" is the goggles' own radio. The first two return 0, or 3 if DJI's software did not get it back. */
int link_end();
int link_stock(); /* for another `link` that could not do so */
void link_report();
#endif
