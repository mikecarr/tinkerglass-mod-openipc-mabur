/* SPDX-License-Identifier: AGPL-3.0-or-later
 * What the goggles' menu starts: runs `livevideo own` (../native), which uses the goggles' own radio, or waits for the USB Wi-Fi card and runs
 * `livevideo card`, as the setting "Radio" says; and says in words what it is waiting for or why it ended. BACK leaves at any time.
 *
 * livevideo and its files are in the mod's folder `assets`. They run from a folder in memory, as they do with card.sh. When the first picture
 * comes, livevideo asks for the screen ($LIVEVIDEO_SCREEN) and our message goes away. */
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

#include "tg_ui.h"
#include "tgc.h"

enum { LINE = 1000, TEXT = 200, LOG_MOST = 2000000 }; /* the log is in memory; this is about an hour of all lines */

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

static tg_ui *ui;
static char work[PATH_MAX], assets[PATH_MAX];
static FILE *log_file;
static char said[2 * TEXT]; /* the message on the screen */
static int own;             /* the goggles' own radio, not the card */

static const char *setting(const char *name, const char *normal)
{
    const char *v = getenv(name);
    return v && *v ? v : normal;
}

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

static void note(const char *text)
{
    if (log_file)
        fprintf(log_file, "start: %s\n", text), fflush(log_file);
}

/* ---- messages ---- */

/* The same one again does nothing. If the goggles do not show it, it is only in the log. */
static void say(const char *text, const char *more, const char *keys)
{
    char all[2 * TEXT];
    snprintf(all, sizeof all, "%s. %s", text, more);
    if (!strcmp(all, said))
        return;
    if (!ui) {
        ui = tg_ui_open_popup("openipc");
        signal(SIGTERM, stop), signal(SIGINT, stop); /* it has its own */
    }
    strcpy(said, all);
    note(all);
    if (!ui)
        return;
    tg_ui_message(ui, "OpenIPC", text);
    tg_ui_text(ui, TG_FONT_BODY, 400, 330, more, 0xffb8c0ccu);
    tg_ui_text(ui, TG_FONT_SMALL, 400, 420, keys, 0xff8a94a3u);
    tg_ui_present(ui);
}

static void no_message(void)
{
    if (ui)
        tg_ui_close(ui);
    ui = NULL, *said = 0;
    signal(SIGTERM, stop), signal(SIGINT, stop);
}

/* Waits up to `ms`. 1: the user wants to leave */
static int leaves(int ms)
{
    if (stopped)
        return 1;
    if (!ui)
        return usleep(1000 * ms), stopped;
    int k = tg_ui_key(ui, ms);
    return stopped || k == TG_UI_BACK || k == TG_UI_EXIT;
}

/* ---- files ---- */

static int copy(const char *from, const char *to, mode_t mode)
{
    static char b[1 << 16];
    int in = open(from, O_RDONLY | O_CLOEXEC), out = in < 0 ? -1 : open(to, O_CREAT | O_TRUNC | O_WRONLY | O_CLOEXEC, mode), r = out < 0;
    for (ssize_t n; !r && (n = read(in, b, sizeof b)) != 0;)
        r = n < 0 || write(out, b, n) != n;
    if (in >= 0)
        close(in);
    if (out >= 0 && close(out))
        r = 1;
    return r;
}

/* Our own files only. A folder with others in it stays. */
static void remove_work(void)
{
    static const char *const ours[] = {"livevideo", "link", "link_own", "fpvos_*.bin", "maburgs.toml", "osd-*.dpf", "stats.gfont", "devourer-usb-*.lock", "log"};
    char path[PATH_MAX + 32];
    for (size_t i = 0; i < sizeof ours / sizeof *ours; i++) {
        glob_t g;
        snprintf(path, sizeof path, "%s/%s", work, ours[i]);
        if (glob(path, 0, NULL, &g))
            continue;
        for (size_t k = 0; k < g.gl_pathc; k++)
            unlink(g.gl_pathv[k]);
        globfree(&g);
    }
    rmdir(work);
}

/* Only what this run needs: it is in memory. */
static int fill_work(void)
{
    static const char *const with_card[] = {"livevideo", "link", NULL}, *const with_own[] = {"livevideo", "link_own", "fpvos_ap.bin", "fpvos_l1c_standalone.bin", NULL};
    const char *const *needed = own ? with_own : with_card;
    char pattern[PATH_MAX + 8], to[PATH_MAX + 300];
    glob_t g;
    struct stat s;
    int r = 0, found = 0, all = own ? 4 : 2;
    remove_work(); /* from a run that could not do it itself */
    /* It must be ours alone: what is in it runs with all rights. */
    if (mkdir(work, 0700) && (errno != EEXIST || lstat(work, &s) || !S_ISDIR(s.st_mode) || s.st_uid != geteuid() || chmod(work, 0700)))
        return -1;
    snprintf(pattern, sizeof pattern, "%s/*", assets);
    if (glob(pattern, 0, NULL, &g))
        return -1;
    for (size_t i = 0; i < g.gl_pathc && !r; i++) {
        const char *name = strrchr(g.gl_pathv[i], '/') + 1;
        int n = 0, program = !strncmp(name, "li", 2);
        while (needed[n] && strcmp(name, needed[n]))
            n++;
        snprintf(to, sizeof to, "%s/%s", work, name);
        found += needed[n] != NULL;
        if (needed[n] || !strcmp(name, "maburgs.toml") || !strncmp(name, "osd-", 4) || !strcmp(name, "stats.gfont"))
            r = copy(g.gl_pathv[i], to, program ? 0700 : 0600);
    }
    globfree(&g);
    return r || found != all ? -1 : 0;
}

/* The log to the SD card, if it is there; the one before is kept. */
static void keep_log(void)
{
    const char *folder = setting("LIVEVIDEO_SD", "/mnt/media_rw/sdcard0/OPENIPC");
    char parent[PATH_MAX], above[PATH_MAX + 8], path[PATH_MAX + 32], before[PATH_MAX + 32], from[PATH_MAX + 8];
    struct stat a, b;
    snprintf(parent, sizeof parent, "%s", folder);
    *strrchr(parent, '/') = 0;
    snprintf(above, sizeof above, "%s/..", parent);
    if (stat(parent, &a) || (!getenv("LIVEVIDEO_SD") && (stat(above, &b) || a.st_dev == b.st_dev)))
        return;
    if (mkdir(folder, 0755) && errno != EEXIST)
        return;
    snprintf(path, sizeof path, "%s/log.txt", folder), snprintf(before, sizeof before, "%s/log-before.txt", folder);
    snprintf(from, sizeof from, "%s/log", work);
    rename(path, before);
    copy(from, path, 0644);
}

/* ---- the Wi-Fi card ---- */

static int card_is_in(void)
{
    glob_t g;
    char pattern[PATH_MAX], text[8];
    int found = 0;
    snprintf(pattern, sizeof pattern, "%s/*/idVendor", setting("LIVEVIDEO_USB", "/sys/bus/usb/devices"));
    if (glob(pattern, 0, NULL, &g))
        return 0;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        FILE *f = fopen(g.gl_pathv[i], "r");
        found |= f && fgets(text, sizeof text, f) && !strncmp(text, "0bda", 4);
        if (f)
            fclose(f);
    }
    globfree(&g);
    return found;
}

/* ---- livevideo ---- */

/* What a line of the log means for the user */
#define LOOKING "Looking for the drone", "Is it switched on, and on the same channel?"
#define OTHER_MOD "Another mod has the radio", "Close it, or switch the goggles off and on."
static const struct { const char *in, *text, *more; int ends; } meaning[] = {
    {"waiting for the SD card", "Waiting for the SD card", "The computer had it.", 0},
    {"link: the card is ready", LOOKING, 0},
    {"link: the radio is ready", LOOKING, 0},
    {" s: searching;", LOOKING, 0},
    {" s: linked;", "The drone answers", "The video comes now.", 0},
    {"WRONG KEY", "The drone has another pairing key", "Put its mabur.key on the SD card, in OPENIPC.", 0},
    {"OTHER VERSION", "The drone's mabur has another version", "Both ends need the same.", 0},
    {"no card (RTL8812AU) found", "The Wi-Fi card cannot be used", "Only an RTL8812AU works. Unplug it and plug it in again.", 1},
    {"the transmit power cannot be set", "The Wi-Fi card does not take its power setting", "So nothing was sent. Unplug it and plug it in again.", 1},
    {"mabur.key", "The pairing key cannot be used", "Look at mabur.key on the SD card, in OPENIPC.", 1},
    {"has a mistake and a pairing key", "The pairing key cannot be used", "maburgs.toml on the SD card has a mistake.", 1},
    {"too hot", "The goggles got too hot", "Let them cool down first.", 1},
    {"no temperature", "The goggles' temperature cannot be read", "So it stopped after a short time.", 1},
    {"MB of memory are free", "Not enough memory is free", "Switch the goggles off and on.", 1},
    {"OpenOFDM is running", OTHER_MOD, 1},
    {"has the radio:", OTHER_MOD, 1},
    {"supervisor: the radio program ended", "The radio stopped", "Open it again. If that does not help: switch the goggles off and on.", 2},
    {"another program has the screen", "Another program has the screen", "Close it first.", 1},
};

/* It knows one channel only. */
static const char *about(const char *more)
{
    return own && !strcmp(more, "Is it switched on, and on the same channel?") ? "Is it switched on, and on channel 161?" : more;
}

/* The setting "Radio" in the goggles' menu */
static int own_radio(void)
{
    char v[TGC_CFG_VALUE];
    return tgc_cfg_get("openipc", "radio", v, sizeof v) < 0 || strcmp(v, "Wi-Fi card");
}

/* The setting "Link data": what livevideo writes at the bottom left */
static int link_data(void)
{
    char v[TGC_CFG_VALUE];
    return tgc_cfg_get("openipc", "link_data", v, sizeof v) < 0 || strcmp(v, "Off");
}

/* The setting "Recording" in the goggles' menu: ours, DJI's with the Record button (record.c), both or none */
static int records(void)
{
    char v[TGC_CFG_VALUE];
    return tgc_cfg_get("openipc", "recording", v, sizeof v) < 0 || !strcmp(v, "Both") || !strcmp(v, "OpenIPC");
}

static pid_t begin(int *output, int *asks, int *answer)
{
    int out[2], ask[2], reply[2];
    char program[PATH_MAX + 16], ends[32];
    if (pipe(out) || pipe(ask) || pipe(reply))
        return -1;
    int ours[] = {out[0], ask[0], reply[1]};
    for (int i = 0; i < 3; i++)
        fcntl(ours[i], F_SETFD, FD_CLOEXEC), fcntl(ours[i], F_SETFL, O_NONBLOCK);
    snprintf(program, sizeof program, "%s/livevideo", work);
    snprintf(ends, sizeof ends, "%d,%d", ask[1], reply[0]);
    int recording = records(), stats = link_data();
    pid_t pid = fork();
    if (!pid) {
        signal(SIGTERM, SIG_DFL), signal(SIGINT, SIG_DFL), signal(SIGHUP, SIG_DFL);
#ifdef __linux__
        prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
        int null = open("/dev/null", O_RDONLY);
        dup2(null, 0), dup2(out[1], 1), dup2(out[1], 2);
        close(null), close(out[1]);
        setenv("LIVEVIDEO_SCREEN", ends, 1);
        setenv("LIVEVIDEO_STATS", stats ? "1" : "0", 1);
        char sign[PATH_MAX]; /* record.c's, while DJI's recorder runs */
        snprintf(sign, sizeof sign, "%s/recording", setting("TG_RUN_DIR", "/data/tinkerglass/run/openipc"));
        setenv("LIVEVIDEO_REC", sign, 1);
        if (!chdir(work))
            execl(program, program, own ? "own" : "card", recording ? NULL : "-R", (char *)NULL);
        perror(program);
        _exit(127);
    }
    close(out[1]), close(ask[1]), close(reply[0]);
    *output = out[0], *asks = ask[0], *answer = reply[1];
    return pid;
}

static void run(void)
{
    static char line[LINE];
    int output, asks, answer, status = 0, shown = 0, left = 0, back = 0, end = -1, lost = 0, patience = own ? 180 : 20; /* DJI's radio can need it all: supervise.c */
    size_t length = 0;
    const char *text = "Starting", *more = "";
    double left_at = 0;
    long logged = 0;
    pid_t pid = begin(&output, &asks, &answer);
    if (pid < 0) {
        say("It cannot start", "Switch the goggles off and on.", "BACK  close");
        leaves(15000);
        return;
    }
    for (int runs = 1; runs;) {
        char b[4096];
        struct pollfd p[2] = {{output, POLLIN, 0}, {asks, POLLIN, 0}};
        if (!shown && !left)
            say(text, more, "BACK  stop");
        poll(p, 2, ui ? 0 : 200);
        if (read(asks, b, 1) == 1) { /* the first picture is there */
            shown = 1;
            no_message();
            (void)!write(answer, "", 1);
        }
        ssize_t n = read(output, b, sizeof b);
        runs = n > 0 || (n < 0 && (errno == EAGAIN || errno == EINTR));
        for (ssize_t i = 0; i < n; i++) {
            if (b[i] != '\n') {
                if (length < sizeof line - 1)
                    line[length++] = b[i];
                continue;
            }
            line[length] = 0, length = 0;
            if (logged < LOG_MOST || !strstr(line, " s: ")) /* then without what comes every second */
                logged += fprintf(log_file, "%s\n", line);
            back |= !strcmp(line, "BACK was pressed");
            lost |= !strncmp(line, "RADIO NOT RESTORED", 18);
            for (size_t m = 0; m < sizeof meaning / sizeof *meaning; m++)
                if (strstr(line, meaning[m].in)) {
                    if (meaning[m].ends) /* said at the end, if that is no good one; 2: only if nothing says why */
                        end = meaning[m].ends == 2 && end >= 0 ? end : (int)m;
                    else
                        text = meaning[m].text, more = about(meaning[m].more);
                    break;
                }
        }
        fflush(log_file);
        if (!left && (ui ? leaves(n > 0 ? 0 : 100) : stopped)) {
            left = 1, left_at = now();
            kill(pid, SIGTERM); /* it gives everything back, and ends */
            if (!shown)
                say("Stopping", own ? "DJI's radio comes back." : "", "");
        } else if (left && now() - left_at > patience) {
            kill(pid, SIGKILL), left_at = now(), lost = own;
        } else if (left) {
            usleep(20000);
        }
    }
    close(output), close(asks), close(answer);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    int well = WIFEXITED(status) && !WEXITSTATUS(status);
    char how[TEXT];
    snprintf(how, sizeof how, "livevideo ended with %d%s", WIFEXITED(status) ? WEXITSTATUS(status) : -WTERMSIG(status), left ? ", as the user wanted" : "");
    note(how);
    if (!lost && (left || (well && back)))
        return;
    if (lost)
        say("DJI's radio did not come back", "Switch the goggles off and on.", "BACK  close");
    else if (well && shown)
        say("The time is up", "Open it again to go on. seconds in openipc.toml sets the time.", "BACK  close");
    else if (well)
        say("No picture came from the drone", about("Is it switched on, and on the same channel?"), "BACK  close");
    else if (end >= 0)
        say(meaning[end].text, meaning[end].more, "BACK  close");
    else
        say("It ended with an error", "The SD card has a log: OPENIPC/log.txt", "BACK  close");
    for (double until = now() + 30; now() < until && !leaves(200);)
        ;
}

static void find_assets(const char *self)
{
    char *slash;
#ifdef __linux__
    self = "/proc/self/exe";
#endif
    if (!realpath(self, assets))
        *assets = 0;
    for (int i = 0; i < 2 && (slash = strrchr(assets, '/')); i++) /* bin/start */
        *slash = 0;
    strncat(assets, "/assets", sizeof assets - strlen(assets) - 1);
}

int main(int argc, char **argv)
{
    char path[PATH_MAX + 16];
    int taken = 0;
    (void)argc;
    signal(SIGPIPE, SIG_IGN), signal(SIGHUP, SIG_IGN);
    signal(SIGTERM, stop), signal(SIGINT, stop);
    snprintf(work, sizeof work, "%s", setting("OPENIPC_WORK", "/tmp/openipc"));
    snprintf(path, sizeof path, "%s/lock", setting("TG_RUN_DIR", "/data/tinkerglass/run/openipc"));
    int lock = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    for (int tries = 0; lock >= 0 && (taken = flock(lock, LOCK_EX | LOCK_NB)) && tries < 20; tries++)
        usleep(10000); /* awake.c looks at it now and then */
    if (lock < 0 || taken)
        return fprintf(stderr, "openipc: %s: %s\n", path, strerror(errno)), 1; /* most likely pressed twice */
    find_assets(argv[0]);
    own = own_radio();
    if (fill_work()) {
        say("It cannot be prepared", "Install it again, or switch the goggles off and on.", "BACK  close");
        leaves(15000);
    } else {
        snprintf(path, sizeof path, "%s/log", work);
        log_file = fopen(path, "we");
        int go = log_file != NULL;
        snprintf(path, sizeof path, "%s/flying", setting("TG_RUN_DIR", "/data/tinkerglass/run/openipc")); /* clean.c's */
        if (go && own && !access(path, F_OK)) {
            say("A DJI aircraft is armed", "It needs the goggles' radio.", "BACK  close");
            while (!leaves(200))
                ;
            go = 0;
        }
        while (go && !own && !card_is_in()) {
            say("Plug in the Wi-Fi card (RTL8812AU)", "With both antennas on it, always.", "BACK  close");
            go = !leaves(200);
        }
        if (go)
            run();
        if (log_file)
            fclose(log_file);
        log_file = NULL;
        keep_log();
    }
    no_message();
    remove_work();
    return 0;
}
