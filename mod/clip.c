/* SPDX-License-Identifier: AGPL-3.0-or-later
 * While no DJI aircraft is there, DJI's menu asks the media service once a second for its last background clip, which then looks through the SD card:
 * up to half a core. While our video is on it is asked once, and that answer is given again. After tinkerglass's Analog mod, mods/analog/clip_poll.c
 * (MacieGx and others), see NOTICE. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "awake.h"

/* In firmware 01.00.1600: the question's size, and its first two words */
enum { BYTES = 600, LAST_CLIP = 0x10, BACKGROUND = 1, STALE = 10 /* s without a question */ };

static const tg_host *volatile host;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static struct { void *of; time_t at; uint8_t answer[BYTES]; } kept; /* of: NULL if there is none */

__attribute__((visibility("default"))) int media_recorder_get_param(void *recorder, void *param);
int media_recorder_get_param(void *recorder, void *param)
{
    static int (*volatile next)(void *, void *);
    uint32_t question[2] = {0};
    struct timespec t;
    if (!next)
        *(void **)&next = dlsym(RTLD_NEXT, "media_recorder_get_param");
    if (!next)
        return -1;
    if (param)
        memcpy(question, param, sizeof question);
    if (!host || question[0] != LAST_CLIP || question[1] != BACKGROUND)
        return next(recorder, param);

    int on = video_is_on(), known;
    clock_gettime(CLOCK_MONOTONIC, &t);
    pthread_mutex_lock(&mutex);
    known = on && recorder && kept.of == recorder && t.tv_sec - kept.at <= STALE;
    if (known)
        memcpy(param, kept.answer, BYTES), kept.at = t.tv_sec;
    else
        kept.of = NULL;
    pthread_mutex_unlock(&mutex);
    if (known)
        return 0;
    int r = next(recorder, param);
    if (r || !on)
        return r;
    pthread_mutex_lock(&mutex);
    memcpy(kept.answer, param, BYTES), kept.at = t.tv_sec, kept.of = recorder;
    pthread_mutex_unlock(&mutex);
    TG_LOG(host, TG_INFO, "DJI's question for its last clip is answered from memory while the video is on");
    return 0;
}

void clip_init(const tg_host *h) { host = h; }
