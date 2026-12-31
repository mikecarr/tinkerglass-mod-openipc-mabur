/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Records the video as it arrives to FOLDER/record-0000.mp4 and so on, with mabur's own MP4 writer. A thread of its own does all that has to do
 * with the SD card, so that a slow one cannot hold up the picture; if it is too slow, full or pulled, only the recording ends.
 * What is written plays even if the power goes: it reaches the card once a second. */
#pragma once
#include "video.h"
#ifdef __cplusplus
extern "C" {
#endif

int record_has_card(const char *folder);  /* is the SD card, on which this folder is or will be, there? */
void record_start(const char *folder);    /* makes the folder, if the card is there. Else says so, and the rest does nothing */
void record_picture(const picture *);     /* those which a decoder can use (gate.h); does not wait */
void record_stop(double seconds, void (*still_alive)(void)); /* waits up to so long for the card, and tells what was recorded */

#ifdef __cplusplus
}
#endif
