/* SPDX-License-Identifier: AGPL-3.0-or-later
 * The goggles' Record button, and Record in DJI's shortcut bar, while our video is on: DJI's own recorder, which films what the
 * goggles show. DJI ignores both without one of its aircraft. The way around that is from tinkerglass's Analog mod, mods/analog/record.c (MacieGx and others), see NOTICE.
 * While it records there is a file "recording" in the mod's run folder, and livevideo writes REC into the OSD. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "awake.h"

enum { BY_SHORTCUT = 1, BY_MOTOR_UP = 4, BY_MOTOR_OFF = 5 }; /* what DJI calls a press */
enum { IDLE = 1, STARTING, RECORDING, STOPPING };
enum { SETTLED = 8 }; /* so many looks: a start was accepted, but the recorder may not say so yet */

static const tg_host *host;
static char sign[300];
static struct { void *(*get)(void); int (*start)(void *), (*stop)(void *), (*state)(void *); } dji;
static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER; /* the button's thread and ours */
static int button_is_ours; /* as of our last look: for DJI's menu, which must not wait */
static int ours, idle; /* we started it; looks since then without a recording */

static void show(int on)
{
    static int shown;
    if (on && !shown) {
        int fd = open(sign, O_WRONLY | O_CREAT | O_CLOEXEC, 0644);
        if (fd >= 0)
            close(fd), shown = 1;
    } else if (!on && shown)
        unlink(sign), shown = 0;
}

/* The setting "Recording" in the goggles' menu; a recording of ours can be ended whatever it says */
static int is_wanted(void)
{
    char v[20] = "";
    return host->cfg_get(NULL, "recording", v, sizeof v) >= 0 && (!strcmp(v, "Both") || !strcmp(v, "DJI")); /* normally OpenIPC's alone */
}

static int is_recording(void)
{
    int state = dji.state(dji.get());
    return state == STARTING || state == RECORDING;
}

/* With the mutex held */
static void record(int on)
{
    int r = on ? dji.start(dji.get()) : dji.stop(dji.get());
    if (on && !r)
        ours = 1, idle = 0;
    TG_LOG(host, r ? TG_WARN : TG_INFO, "recording: %s: %d", on ? "start" : "stop", r);
}

int record_step(void)
{
    int on = dji.get && video_is_on() && (__atomic_load_n(&ours, __ATOMIC_RELAXED) || is_wanted());
    __atomic_store_n(&button_is_ours, on, __ATOMIC_RELAXED);
    pthread_mutex_lock(&mutex);
    if (ours) {
        int state = dji.state(dji.get());
        show(state == RECORDING);
        idle = state == IDLE ? idle + 1 : 0;
        if ((state == STARTING || state == RECORDING) && !video_is_on())
            record(0); /* again at the next look, if it refuses */
        else if (idle >= SETTLED)
            ours = 0;
    }
    int soon = ours;
    pthread_mutex_unlock(&mutex);
    return soon;
}

/* 0: the press is DJI's */
static int pressed(int long_press, int trigger)
{
    if (!dji.get || !video_is_on() || (!__atomic_load_n(&ours, __ATOMIC_RELAXED) && !is_wanted()))
        return 0;
    if (long_press || trigger == BY_MOTOR_UP || trigger == BY_MOTOR_OFF) /* photo or video; a DJI aircraft's motors */
        return 1;
    pthread_mutex_lock(&mutex);
    int state = dji.state(dji.get());
    if (state != STOPPING)
        record(state == IDLE);
    pthread_mutex_unlock(&mutex);
    return 1;
}

/* DJI's GlassCoolie::handleRecordCaptureKeyEvent(bool, unsigned char). Other mods have it too, and pass on what is not theirs, as we do. */
__attribute__((visibility("default"))) void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger);
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger)
{
    void (*next)(void *, _Bool, unsigned char);
    if (pressed(long_press, trigger))
        return;
    *(void **)&next = dlsym(RTLD_NEXT, "_ZN11GlassCoolie27handleRecordCaptureKeyEventEbh");
    if (next)
        next(self, long_press, trigger);
}

/* Record in DJI's shortcut bar: grey and dead without one of its aircraft */
#define NEXT(name) static __typeof__(&name) next; if (!next) *(void **)&next = dlsym(RTLD_NEXT, #name)
#define EXPORT __attribute__((visibility("default")))
EXPORT int DuQuickBarRecordCaptureItem_configFrameNumber(void *self);
EXPORT void DuQuickBarRecordCaptureItem_OnSetActive(void *self, unsigned char active);
EXPORT void DuQuickBarRecordCaptureItem_onTap(void *self, void *sender);

int DuQuickBarRecordCaptureItem_configFrameNumber(void *self)
{
    NEXT(DuQuickBarRecordCaptureItem_configFrameNumber);
    return __atomic_load_n(&button_is_ours, __ATOMIC_RELAXED) || !next ? 0 : next(self); /* 0: white */
}

void DuQuickBarRecordCaptureItem_OnSetActive(void *self, unsigned char active)
{
    NEXT(DuQuickBarRecordCaptureItem_OnSetActive);
    if (next)
        next(self, __atomic_load_n(&button_is_ours, __ATOMIC_RELAXED) ? is_recording() : active);
}

void DuQuickBarRecordCaptureItem_onTap(void *self, void *sender)
{
    NEXT(DuQuickBarRecordCaptureItem_onTap);
    if (pressed(0, BY_SHORTCUT))
        DuQuickBarRecordCaptureItem_OnSetActive(self, 0);
    else if (next)
        next(self, sender);
}

int record_init(const tg_host *h, const char *folder)
{
    void *get = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getInstanceEv");
    host = h;
    snprintf(sign, sizeof sign, "%s/recording", folder);
    unlink(sign); /* left by a crash */
    *(void **)&dji.start = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11startRecordEv");
    *(void **)&dji.stop = dlsym(RTLD_DEFAULT, "_ZN13RecordManager10stopRecordEv");
    *(void **)&dji.state = dlsym(RTLD_DEFAULT, "_ZN13RecordManager11getRecStateEv");
    if (!get || !dji.start || !dji.stop || !dji.state) {
        TG_LOG(h, TG_WARN, "the Record button does not work here");
        return -1;
    }
    *(void **)&dji.get = get;
    return 0;
}
