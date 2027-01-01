/* SPDX-License-Identifier: AGPL-3.0-or-later
 * Runs inside DJI's menu program, as a tinkerglass module, with record.c and clean.c: no screensaver while the video is on, and a file "flying" while a DJI aircraft is armed. The video lies under DJI's menu, so the
 * screensaver would cover it. How to hold it off is from OpenOFDM's src/stock_ui.c (https://github.com/OpenOFDM/openofdm, see NOTICE). */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/file.h>
#include <unistd.h>

#include "awake.h"

TG_MOD("openipc");

enum { ACTIVE = 0, SCREENSAVER = 1, BUSY = 3, AWAY = 4 }; /* DJI's states */

static const tg_host *host;
static const tg_display_api *display;
static char lock[300], flying[300]; /* the second is there while a DJI aircraft is armed: start.c then leaves the radio alone */
static volatile int wanted, held, waiting;
static int can_hold;
static struct {
    void *(*object)(void *, void *);
    void *idle, *idle_class;
    int (*state)(void *), (*has_reason)(void *);
    void (*become_busy)(void *), (*leave_busy)(void *);
} dji;

/* start.c holds its lock as long as it runs, however it ends. */
int video_is_on(void)
{
    int fd = open(lock, O_RDONLY | O_CLOEXEC), on = fd >= 0 && flock(fd, LOCK_SH | LOCK_NB);
    if (fd >= 0)
        close(fd);
    return on;
}

static void hold_awake(int on)
{
    static int told;
    void *idle = can_hold ? dji.object(dji.idle, dji.idle_class) : NULL;
    if (!idle)
        return;
    int state = dji.state(idle);
    if (on && (state == ACTIVE || state == SCREENSAVER || state == AWAY))
        dji.become_busy(idle);
    if (!on && state == BUSY && !(dji.has_reason(idle) & 0xff)) /* DJI's own reasons stay */
        dji.leave_busy(idle);
    if (on != told)
        TG_LOG(host, TG_INFO, on ? "no screensaver while the video is on" : "the screensaver may come again");
    told = on;
}

/* In the menu's own thread: its objects may be used only there. */
static void apply(void *unused)
{
    (void)unused;
    static int told;
    int on = wanted, armed = clean_watch_aircraft();
    if (armed != told) {
        int fd = armed ? open(flying, O_WRONLY | O_CREAT | O_CLOEXEC, 0644) : unlink(flying);
        if (fd >= 0)
            told = armed;
        if (armed && fd >= 0)
            close(fd);
    }
    if (on || held) {
        hold_awake(on);
        held = !clean_apply(on) || on; /* if it could not put everything back, again */
    }
    waiting = 0;
}

static void *watch(void *unused)
{
    for (;;) {
        usleep(record_step() || held ? 250000 : 500000);
        int on = video_is_on();
        if (!display || waiting)
            continue;
        wanted = on, waiting = 1;
        if (display->ui_post(apply, NULL))
            waiting = 0;
    }
    return unused;
}

__attribute__((visibility("default"))) int tg_mod_init(const tg_host *h)
{
    char folder[256] = "";
    pthread_t t;
    host = h;
    display = h->service_get(TG_SERVICE_DISPLAY, 2);
    dji.idle = dlsym(RTLD_DEFAULT, "DuPowerManagementgIdleManager");
    dji.idle_class = dlsym(RTLD_DEFAULT, "__vmt_DuPowerManagementIdleManager");
    *(void **)&dji.object = dlsym(RTLD_DEFAULT, "EwGetAutoObject");
    *(void **)&dji.state = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_OnGetState");
    *(void **)&dji.has_reason = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_Busy");
    *(void **)&dji.become_busy = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_onBecomeBusy");
    *(void **)&dji.leave_busy = dlsym(RTLD_DEFAULT, "MxPowerManagementIdleManager_onLeaveBusy");
    if (h->path(TG_PATH_KIND_RUN, NULL, folder, sizeof folder) <= 0) {
        TG_LOG(h, TG_WARN, "no folder: neither the screensaver nor the Record button is ours"); /* the video works without */
        return 0;
    }
    snprintf(lock, sizeof lock, "%s/lock", folder), snprintf(flying, sizeof flying, "%s/flying", folder);
    unlink(flying);
    clip_init(h);
    can_hold = display && dji.idle && dji.idle_class && dji.object && dji.state && dji.has_reason && dji.become_busy && dji.leave_busy;
    if (!can_hold)
        TG_LOG(h, TG_WARN, "the screensaver cannot be held off here");
    int buttons = !record_init(h, folder), clean = display && !clean_init(h);
    if (!buttons && !can_hold && !clean)
        return 0;
    if (pthread_create(&t, NULL, watch, NULL))
        TG_LOG(h, TG_WARN, "no thread: this module does nothing");
    else
        pthread_detach(t);
    return 0;
}
