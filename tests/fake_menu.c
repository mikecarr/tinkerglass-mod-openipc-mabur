/* Stand-in for DJI's menu program and tinkerglass's loader, for mod/awake.c: fake_menu RUN_FOLDER STATE REASON [without]
 * Writes what the module does. On the input: a number is DJI's new state; r is the Record button, l held for long, m the motors; b: the shortcut bar opens, t: Record in it; v: what the menu shows;
 * f: it fades a part itself; o: another message comes, c: the same one again; x: the
 * recorder refuses the next call; i: it stops by itself; u: a DJI aircraft is connected, a: and armed, n: none is; g: the recorder asks for its last clip, h: something else. The end of the input ends it. With -DDJI: the library with DJI's own button. */
#include <stdint.h>
typedef struct view { void **class; struct view *in[12]; int count, opacity, visible; char gap[0x100]; const char *name; void *note; } view;
#ifdef DJI
#include <stdio.h>
/* The two messages, and what the menu's loop calls */
void DuNotificationViewCapsule_UpdateCaption(void *self, void *note);
void DuNotificationViewCapsule_UpdateCaption(void *self, void *note) { ((view *)self)->visible = note != NULL; }
void DuNotificationViewToast_PopUpWithNotification(void *self, void *note);
void DuNotificationViewToast_PopUpWithNotification(void *self, void *note) { ((view *)self)->visible = note != NULL; }
int CoreRoot__DoesNeedUpdate(void *root);
int CoreRoot__DoesNeedUpdate(void *root) { return root != NULL; }
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger);
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger)
{
    (void)self;
    printf("DJI's button %d %d\n", long_press, trigger);
}
/* A question to the media service: what is asked, of whom, and the answer */
int media_recorder_get_param(void *handle, void *param);
int media_recorder_get_param(void *handle, void *param)
{
    static int asked;
    (void)handle;
    printf("DJI asked %u\n", *(unsigned *)param);
    ((unsigned *)param)[2] = ++asked;
    return 0;
}
/* Record in the shortcut bar */
int DuQuickBarRecordCaptureItem_configFrameNumber(void *self);
int DuQuickBarRecordCaptureItem_configFrameNumber(void *self) { (void)self; return 2; } /* grey */
void DuQuickBarRecordCaptureItem_OnSetActive(void *self, unsigned char active);
void DuQuickBarRecordCaptureItem_OnSetActive(void *self, unsigned char active) { (void)self, printf("active %d\n", active); }
void DuQuickBarRecordCaptureItem_onTap(void *self, void *sender);
void DuQuickBarRecordCaptureItem_onTap(void *self, void *sender) { (void)self, (void)sender, puts("DJI's shortcut"); }
#else
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "tg.h"

static int state, reason, no_display;
static const char *folder;
static void (*volatile posted)(void *);

int DuPowerManagementgIdleManager, __vmt_DuPowerManagementIdleManager, DuOSDgCommonStatus, __vmt_DuOSDCommonStatus;
static int aircraft; /* 1: connected, 2: armed */
void *EwGetAutoObject(void *a, void *b)
{
    return a == &DuPowerManagementgIdleManager && b == &__vmt_DuPowerManagementIdleManager ? &state : a == &DuOSDgCommonStatus && b == &__vmt_DuOSDCommonStatus ? &aircraft : NULL;
}
int DuOSDCommonStatus_OnGetIsUavConnectedProp(void *o) { return 0x500 | (*(int *)o > 0); } /* only the lowest byte counts */
int DuOSDCommonStatus_OnGetIsMotorUpProp(void *o) { return 0x500 | (*(int *)o > 1); }
int MxPowerManagementIdleManager_OnGetState(void *o) { return *(int *)o; }
int MxPowerManagementIdleManager_Busy(void *o) { (void)o; return 0x500 | reason; } /* only the lowest byte counts */
void MxPowerManagementIdleManager_onBecomeBusy(void *o) { printf("busy, was %d\n", *(int *)o), *(int *)o = 3; }
void MxPowerManagementIdleManager_onLeaveBusy(void *o) { *(int *)o = 0, puts("not busy"); }

static int recorder = 1, refuses;
int media_recorder_get_param(void *handle, void *param);
static void ask(unsigned what)
{
    unsigned param[150] = {what, 1};
    int r = media_recorder_get_param(&recorder, param);
    printf("answer %d %u\n", r, param[2]);
}
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger); /* the module's, as the next three */
int DuQuickBarRecordCaptureItem_configFrameNumber(void *self);
void DuQuickBarRecordCaptureItem_OnSetActive(void *self, unsigned char active);
void DuQuickBarRecordCaptureItem_onTap(void *self, void *sender);
void *_ZN13RecordManager11getInstanceEv(void) { return &recorder; }
int _ZN13RecordManager11getRecStateEv(void *o) { return *(int *)o; }
static int recorder_to(int to, const char *what)
{
    int r = refuses ? -1 : 0;
    printf("%s%s\n", what, r ? " refused" : "");
    recorder = r ? recorder : to, refuses = 0;
    return r;
}
int _ZN13RecordManager11startRecordEv(void *o) { (void)o; return recorder_to(3, "record"); }
int _ZN13RecordManager10stopRecordEv(void *o) { (void)o; return recorder_to(1, "stop"); }

/* ---- what DJI's menu shows: views in views, each with its class, which has its ancestor's at 0x10 */
void *__vmt_CoreGroup[3], *__vmt_ViewsImage[3];
#define GROUP(name) void *name[3] = {0, 0, __vmt_CoreGroup}
GROUP(__vmt_DuOSDView); GROUP(__vmt_DuOSDRecordAndCapture); GROUP(__vmt_DuOSDRecordIndicators); GROUP(__vmt_DuOSDSDStateGroup);
GROUP(__vmt_DuNotificationViewView); GROUP(__vmt_DuNotificationViewCapsule); GROUP(__vmt_DuNotificationViewToast); GROUP(__vmt_DuOSDOALayer);
GROUP(__vmt_DuOSDGlassBatteryIndicator); GROUP(__vmt_DuOSDScreenRecordIcon); GROUP(__vmt_DuSafetyFrameSafetyFrameView);
GROUP(__vmt_DuOSDAuxiliaryLineView); GROUP(telemetry);
static void *flight_mode[3] = {0, 0, __vmt_ViewsImage}, *gesture[3];
enum { IMAGE_OPACITY = 0x8c };

int CoreGroup_CountViews(void *v) { return ((view *)v)->count; }
void *CoreGroup_GetViewAtIndex(void *v, int i) { return ((view *)v)->in[i]; }
int CoreGroup_OnGetOpacity(void *v) { return ((view *)v)->opacity; }
void CoreGroup__OnSetOpacity(void *v, int o) { ((view *)v)->opacity = o; }
void CoreGroup__OnSetVisible(void *v, unsigned char on) { ((view *)v)->visible = on; }
void ViewsImage_OnSetOpacity(void *v, int o) { memcpy((char *)v + IMAGE_OPACITY, &o, 4); }
void DuNotificationViewCapsule_UpdateCaption(void *self, void *note); /* the module's, as the next two */
void DuNotificationViewToast_PopUpWithNotification(void *self, void *note);
int CoreRoot__DoesNeedUpdate(void *root);
void DuNotificationViewCapsule_onEvent(void *self, void *from) { (void)from; DuNotificationViewCapsule_UpdateCaption(self, ((view *)self)->note); }
void DuNotificationViewToast_onEvent(void *self, void *from) { (void)from; DuNotificationViewToast_PopUpWithNotification(self, ((view *)self)->note); }

static view *views[20], root = {.opacity = 255, .visible = 1};
static int view_count;
static view *add(view *to, void **class, const char *name)
{
    view *v = calloc(1, sizeof *v);
    *v = (view){.class = class, .opacity = 255, .visible = 1, .name = name};
    if (class[2] == __vmt_ViewsImage || class == __vmt_ViewsImage)
        ViewsImage_OnSetOpacity(v, 255);
    views[view_count++] = v;
    return to->in[to->count++] = v;
}
static view *line_view, *box, *link_view;
static int32_t connecting[64], failed[64], overheated[64];
static void make_menu(void)
{
    view *osd = add(&root, __vmt_DuOSDView, ""), *obstacles = add(&root, __vmt_DuOSDOALayer, ""), *notes = add(&root, __vmt_DuNotificationViewView, "");
    add(osd, __vmt_DuOSDGlassBatteryIndicator, "battery");
    link_view = add(osd, telemetry, "link");
    add(osd, flight_mode, "mode");
    add(osd, __vmt_ViewsImage, "cross");
    add(osd, gesture, "gesture");
    view *cards = add(add(osd, __vmt_DuOSDRecordAndCapture, ""), __vmt_DuOSDRecordIndicators, "");
    add(cards, __vmt_DuOSDSDStateGroup, "card"), add(cards, __vmt_DuOSDSDStateGroup, "aircraft-card");
    add(obstacles, telemetry, "obstacles");
    line_view = add(notes, __vmt_DuNotificationViewCapsule, "connecting"), box = add(notes, __vmt_DuNotificationViewToast, "failed");
    connecting[32] = 6, connecting[33] = 16, failed[32] = 8, failed[33] = 12, overheated[32] = 8, overheated[33] = 99;
    line_view->note = connecting, box->note = failed;
}
static void tell_menu(void)
{
    printf("shows");
    for (int i = 0; i < view_count; i++) {
        view *v = views[i];
        int o = v->opacity;
        if (v->class == flight_mode || v->class == __vmt_ViewsImage)
            memcpy(&o, (char *)v + IMAGE_OPACITY, 4);
        if (*v->name && v->visible && o)
            printf(o == 255 ? " %s" : " %s=%d", v->name, o);
    }
    puts("");
}

static int post(void (*fn)(void *), void *arg) { (void)arg; if (posted) return -1; posted = fn; return 0; }
static const tg_display_api display = {.ui_post = post};
static const void *service(const char *name, int version) { return no_display || strcmp(name, "display") || version > 3 ? NULL : &display; }
static int setting(const char *mod, const char *key, char *out, int n) /* the file "setting" in the run folder */
{
    char name[300];
    (void)mod;
    snprintf(name, sizeof name, "%s/setting", folder);
    FILE *f = strcmp(key, "recording") ? NULL : fopen(name, "r");
    int r = f && fgets(out, n, f) ? (int)strlen(out) : -1;
    if (f)
        fclose(f);
    return r;
}
static int path(int kind, const char *mod, char *out, int n) { (void)mod; return kind == TG_PATH_KIND_RUN ? snprintf(out, n, "%s", folder) : -1; }
static void say(char level, const char *who, const char *format, ...)
{
    va_list a;
    va_start(a, format);
    printf("%c %s: ", level, who), vprintf(format, a), puts("");
    va_end(a);
}

int main(int argc, char **argv)
{
    tg_host h = {.mod_id = "openipc", .log = say, .cfg_get = setting, .path = path, .service_get = service};
    char line[20];
    setvbuf(stdout, NULL, _IOLBF, 0);
    folder = argv[1], state = atoi(argv[2]), reason = atoi(argv[3]), no_display = argc > 4;
    make_menu();
    printf("init %d\n", tg_mod_init(&h));
    for (struct pollfd p = {0, POLLIN, 0};;) {
        CoreRoot__DoesNeedUpdate(&root);
        if (posted)
            posted(NULL), posted = NULL;
        if (poll(&p, 1, 20) > 0) {
            if (!fgets(line, sizeof line, stdin))
                return 0;
            if (strchr("rlm", *line))
                _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(NULL, *line == 'l', *line == 'm' ? 4 : 3);
            else if (*line == 'b')
                printf("colour %d\n", DuQuickBarRecordCaptureItem_configFrameNumber(NULL)), DuQuickBarRecordCaptureItem_OnSetActive(NULL, 0);
            else if (*line == 't')
                DuQuickBarRecordCaptureItem_onTap(NULL, NULL);
            else if (*line == 'v')
                tell_menu();
            else if (*line == 'f') /* the menu itself fades a part */
                CoreGroup__OnSetOpacity(link_view, 200);
            else if (*line == 'o')
                box->note = overheated, DuNotificationViewToast_onEvent(box, box);
            else if (*line == 'c') /* the message comes again */
                DuNotificationViewCapsule_onEvent(line_view, line_view);
            else if (*line == 'x')
                refuses = 1;
            else if (strchr("uan", *line))
                aircraft = *line == 'a' ? 2 : *line == 'u';
            else if (strchr("gh", *line))
                ask(*line == 'g' ? 0x10 : 0x20);
            else if (*line == 'i')
                recorder = 1;
            else
                state = atoi(line);
        }
    }
}
#endif
