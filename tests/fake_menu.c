/* Stand-in for DJI's menu program and tinkerglass's loader, for mod/awake.c: fake_menu RUN_FOLDER STATE REASON [without]
 * Writes what the module does. On the input: a number is DJI's new state; r is the Record button, l held for long, m the motors; b: the shortcut bar opens, t: Record in it; x: the
 * recorder refuses the next call; i: it stops by itself. The end of the input ends it. With -DDJI: the library with DJI's own button. */
#ifdef DJI
#include <stdio.h>
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger);
void _ZN11GlassCoolie27handleRecordCaptureKeyEventEbh(void *self, _Bool long_press, unsigned char trigger)
{
    (void)self;
    printf("DJI's button %d %d\n", long_press, trigger);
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

int DuPowerManagementgIdleManager, __vmt_DuPowerManagementIdleManager;
void *EwGetAutoObject(void *a, void *b) { return a == &DuPowerManagementgIdleManager && b == &__vmt_DuPowerManagementIdleManager ? &state : NULL; }
int MxPowerManagementIdleManager_OnGetState(void *o) { return *(int *)o; }
int MxPowerManagementIdleManager_Busy(void *o) { (void)o; return 0x500 | reason; } /* only the lowest byte counts */
void MxPowerManagementIdleManager_onBecomeBusy(void *o) { printf("busy, was %d\n", *(int *)o), *(int *)o = 3; }
void MxPowerManagementIdleManager_onLeaveBusy(void *o) { *(int *)o = 0, puts("not busy"); }

static int recorder = 1, refuses;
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
    printf("init %d\n", tg_mod_init(&h));
    for (struct pollfd p = {0, POLLIN, 0};;) {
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
            else if (*line == 'x')
                refuses = 1;
            else if (*line == 'i')
                recorder = 1;
            else
                state = atoi(line);
        }
    }
}
#endif
