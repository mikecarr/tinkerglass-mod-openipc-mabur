/* The mod's part inside DJI's menu program. SPDX-License-Identifier: AGPL-3.0-or-later */
#pragma once
#include "tg.h"

int video_is_on(void); /* any thread */
int record_init(const tg_host *host, const char *folder); /* the mod's run folder. 0, or -1 with a message: then the button is DJI's */
int record_step(void); /* now and then, in our thread; 1: soon again, please */
int clean_init(const tg_host *host); /* 0, or -1 with a message: then DJI's menu shows what it always does */
int clean_apply(int on); /* in the menu's thread, now and then while the video is on; 0: not everything is back yet, again please */
int clean_watch_aircraft(void); /* in the menu's thread, now and then: is a DJI aircraft armed, or was it when its link was lost a moment ago? */
void clip_init(const tg_host *host); /* from then on DJI's question for its last clip costs less while the video is on */
