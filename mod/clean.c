/* SPDX-License-Identifier: AGPL-3.0-or-later
 * While our video is on, DJI's menu does not say over it that no DJI aircraft is there: its two messages about that, and the aircraft's battery,
 * link, SD card and so on. Other messages, the goggles' battery and their SD card stay. After tinkerglass's Analog mod, mods/analog/stock_ui.c
 * (MacieGx and others), see NOTICE. As there, parts are made transparent only: whether they are visible is the menu's own state.
 * All of this runs in the menu's own thread. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
#include <time.h>

#include "awake.h"
#include "bgsupp.h"

#define EXPORT __attribute__((visibility("default")))
#define NEXT(name) static __typeof__(&name) next; if (!next) *(void **)&next = dlsym(RTLD_NEXT, #name)

/* In firmware 01.00.1600: a message's kind and number, the same in every language; a class's ancestor; an image's opacity */
enum { NOTE_KIND = 0x80, NOTE_CODE = 0x84, ANCESTOR = 0x10, IMAGE_OPACITY = 0x8c };
enum { MOST_VIEWS = 96 };

static struct {
    int (*count)(void *), (*get_opacity)(void *);
    void *(*at)(void *, int);
    void (*set_opacity)(void *, int), (*set_visible)(void *, unsigned char), (*set_image_opacity)(void *, int);
    void (*line_event)(void *, void *), (*box_event)(void *, void *);
    void *osd, *record, *indicators, *card, *obstacles, *notes, *line, *box, *group, *image;
} dji;
static const char *const STAY[] = {"__vmt_DuOSDGlassBatteryIndicator", "__vmt_DuOSDRecordAndCapture", "__vmt_DuOSDScreenRecordIcon",
                                   "__vmt_DuSafetyFrameSafetyFrameView", "__vmt_ViewsImage" /* the cross */, "__vmt_DuOSDAuxiliaryLineView"};
enum { STAYING = sizeof STAY / sizeof *STAY };
static void *stay[STAYING], *root;
static const tg_host *host;
static int usable, hiding;
static struct { void *view; int image, seen; bg_supp was; } hidden[MOST_VIEWS];
static int hidden_count;
static bg_view aircraft_card;
static struct { void *(*object)(void *, void *), *status, *class; int (*connected)(void *), (*armed)(void *); } aircraft;

/* ---- what the menu calls */

EXPORT int CoreRoot__DoesNeedUpdate(void *r);
EXPORT void DuNotificationViewCapsule_UpdateCaption(void *self, void *note);
EXPORT void DuNotificationViewToast_PopUpWithNotification(void *self, void *note);

int CoreRoot__DoesNeedUpdate(void *r) /* in every round of its loop */
{
    NEXT(CoreRoot__DoesNeedUpdate);
    root = r;
    return next ? next(r) : 0;
}

static int is_note(const void *note, int kind, int code)
{
    int32_t v[2];
    if (!note)
        return 0;
    memcpy(v, (const char *)note + NOTE_KIND, sizeof v);
    return v[0] == kind && v[1] == code;
}

void DuNotificationViewCapsule_UpdateCaption(void *self, void *note)
{
    NEXT(DuNotificationViewCapsule_UpdateCaption);
    if (hiding && is_note(note, 6, 16)) /* "Connecting to DJI O4 Air Unit" */
        dji.set_visible(self, 0);
    else if (next)
        next(self, note);
}

void DuNotificationViewToast_PopUpWithNotification(void *self, void *note)
{
    NEXT(DuNotificationViewToast_PopUpWithNotification);
    if (hiding && is_note(note, 8, 12)) /* "Connection failed. Try to link goggles to aircraft" */
        note = NULL;
    if (next)
        next(self, note);
}

/* ---- its views */

static void *class_of(void *view) { return *(void **)view; }

static int is_a(void *view, void *class)
{
    for (void *c = class_of(view); c; c = *(void **)((char *)c + ANCESTOR))
        if (c == class)
            return 1;
    return 0;
}

/* The first of a class in a group, or the last of several */
static void *child(void *group, void *class, int last)
{
    void *found = NULL;
    for (int i = 0, k = 0, n = group ? dji.count(group) : 0; i < n; i++) {
        void *v = dji.at(group, i);
        if (!v || class_of(v) != class)
            continue;
        if (!last)
            return v;
        found = k++ ? v : NULL;
    }
    return found;
}

static int image_opacity(void *view)
{
    int32_t o;
    memcpy(&o, (char *)view + IMAGE_OPACITY, sizeof o);
    return o;
}

static void hide(void *view, int on)
{
    if (!view)
        return;
    for (int k = 0; k < STAYING; k++)
        if (class_of(view) == stay[k])
            return;
    int i = 0, image = is_a(view, dji.image);
    if (!image && !is_a(view, dji.group)) /* draws nothing */
        return;
    while (i < hidden_count && hidden[i].view != view)
        i++;
    if (i == hidden_count) {
        if (!on || i == MOST_VIEWS)
            return;
        hidden_count++;
    }
    if (hidden[i].view != view || hidden[i].image != image) /* new, or another one in the same memory */
        hidden[i].view = view, hidden[i].image = image, hidden[i].was = (bg_supp){0, 0};
    hidden[i].seen = 1;
    if (image)
        bgsupp_tick(&hidden[i].was, on, view, image_opacity, dji.set_image_opacity);
    else
        bgsupp_tick(&hidden[i].was, on, view, dji.get_opacity, dji.set_opacity);
}

int clean_apply(int on)
{
    void *osd = usable && root ? child(root, dji.osd, 0) : NULL;
    int was = hiding;
    if (!usable || (!on && !was))
        return 1;
    if (!osd)
        return 0; /* again later */
    /* Every time from the menu's own lists: a view that it took out meanwhile may be gone, and is not touched */
    void *groups[] = {osd, child(root, dji.obstacles, 0)};
    for (int i = 0; i < hidden_count; i++)
        hidden[i].seen = 0;
    for (int g = 0; g < 2; g++)
        for (int i = 0, n = groups[g] ? dji.count(groups[g]) : 0; i < n; i++)
            hide(dji.at(groups[g], i), on);
    int left = 0;
    for (int i = 0; i < hidden_count; i++)
        if (on && hidden[i].seen)
            hidden[left++] = hidden[i];
    for (int i = left; i < hidden_count; i++)
        hidden[i].view = NULL;
    hidden_count = left;
    bgview_tick(&aircraft_card, on, child(child(child(osd, dji.record, 0), dji.indicators, 0), dji.card, 1), dji.get_opacity, dji.set_opacity);
    hiding = on;
    if (on != was) { /* the messages that are there already */
        void *notes = child(root, dji.notes, 0), *line = child(notes, dji.line, 0), *box = child(notes, dji.box, 0);
        if (line)
            dji.line_event(line, line);
        if (box)
            dji.box_event(box, box);
        TG_LOG(host, TG_INFO, on ? "what DJI says about its aircraft is hidden" : "what DJI says about its aircraft is back");
    }
    return 1;
}

/* DJI's own summary for what its menu shows. Without a link the last word counts for 10 s more. */
int clean_watch_aircraft(void)
{
    static time_t until;
    struct timespec t;
    void *s = aircraft.armed && root ? aircraft.object(aircraft.status, aircraft.class) : NULL;
    clock_gettime(CLOCK_MONOTONIC, &t);
    if (s && aircraft.connected(s) & 0xff)
        until = aircraft.armed(s) & 0xff ? t.tv_sec + 10 : 0;
    return t.tv_sec < until;
}

int clean_init(const tg_host *h)
{
    const struct { void *to; const char *name; } wanted[] = {
        {&dji.count, "CoreGroup_CountViews"}, {&dji.at, "CoreGroup_GetViewAtIndex"},
        {&dji.get_opacity, "CoreGroup_OnGetOpacity"}, {&dji.set_opacity, "CoreGroup__OnSetOpacity"},
        {&dji.set_visible, "CoreGroup__OnSetVisible"}, {&dji.set_image_opacity, "ViewsImage_OnSetOpacity"},
        {&dji.line_event, "DuNotificationViewCapsule_onEvent"}, {&dji.box_event, "DuNotificationViewToast_onEvent"},
        {&dji.osd, "__vmt_DuOSDView"}, {&dji.record, "__vmt_DuOSDRecordAndCapture"}, {&dji.indicators, "__vmt_DuOSDRecordIndicators"},
        {&dji.card, "__vmt_DuOSDSDStateGroup"}, {&dji.obstacles, "__vmt_DuOSDOALayer"}, {&dji.notes, "__vmt_DuNotificationViewView"},
        {&dji.line, "__vmt_DuNotificationViewCapsule"}, {&dji.box, "__vmt_DuNotificationViewToast"},
        {&dji.group, "__vmt_CoreGroup"}, {&dji.image, "__vmt_ViewsImage"},
    };
    host = h;
    *(void **)&aircraft.object = dlsym(RTLD_DEFAULT, "EwGetAutoObject");
    aircraft.status = dlsym(RTLD_DEFAULT, "DuOSDgCommonStatus"), aircraft.class = dlsym(RTLD_DEFAULT, "__vmt_DuOSDCommonStatus");
    *(void **)&aircraft.connected = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsUavConnectedProp");
    if (aircraft.object && aircraft.status && aircraft.class && aircraft.connected)
        *(void **)&aircraft.armed = dlsym(RTLD_DEFAULT, "DuOSDCommonStatus_OnGetIsMotorUpProp");
    if (!aircraft.armed)
        TG_LOG(h, TG_WARN, "DJI's menu does not tell whether an aircraft is armed: the video can start all the same");
    for (size_t i = 0; i < sizeof wanted / sizeof *wanted; i++)
        if (!(*(void **)wanted[i].to = dlsym(RTLD_DEFAULT, wanted[i].name))) {
            TG_LOG(h, TG_WARN, "what DJI says about its aircraft stays: no %s", wanted[i].name);
            return -1;
        }
    for (int i = 0; i < STAYING; i++)
        stay[i] = dlsym(RTLD_DEFAULT, STAY[i]);
    usable = 1;
    return 0;
}
