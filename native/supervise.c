#include "supervise.h"

#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifdef __linux__
#include <sys/prctl.h>
#endif

enum { HOT = 82, LOG_TAIL = 256 << 10 };
#define LOG_SILENT 15.0
#define PICTURE_SILENT 3.0
#define PICTURE_END 2.0
#define RADIO_END 45.0
#define RESTORE_END 60.0

typedef struct { const char *name; pid_t pid; int running, status; } child;

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + 1e-9 * t.tv_nsec;
}

/* `ends_with_us`: gets SIGTERM if this program is killed. */
static child start(const char *name, char **arguments, int ends_with_us)
{
    child c = {name, -1, 0, 1 << 8};
    pid_t parent = getpid();
    c.pid = fork();
    if (!c.pid) {
        setsid(); /* the signals of a terminal, or of a pulled cable, are for us only */
        signal(SIGINT, SIG_DFL), signal(SIGTERM, SIG_DFL), signal(SIGHUP, SIG_DFL);
#ifdef __linux__
        if (ends_with_us && prctl(PR_SET_PDEATHSIG, SIGTERM))
            _exit(127);
#endif
        if (ends_with_us && getppid() != parent)
            _exit(127);
        execv(arguments[0], arguments);
        perror(arguments[0]);
        _exit(127);
    }
    if (c.pid < 0)
        perror(name);
    c.running = c.pid > 0;
    return c;
}

static int running(child *c)
{
    if (c->running && waitpid(c->pid, &c->status, WNOHANG) == c->pid)
        c->running = 0;
    return c->running;
}

static int ended_well(const child *c) { return WIFEXITED(c->status) && !WEXITSTATUS(c->status); }

static void wait_for(child *c, double seconds)
{
    for (double until = now() + seconds; running(c) && now() < until;)
        usleep(20000);
}

static void end(child *c, double seconds)
{
    if (!running(c))
        return;
    kill(c->pid, SIGTERM);
    wait_for(c, seconds);
    if (running(c)) {
        fprintf(stderr, "supervisor: the %s program does not end, killing it\n", c->name);
        kill(c->pid, SIGKILL);
        wait_for(c, 5);
    }
}

static int zones(const char *folder)
{
    int most = -1;
    DIR *d = opendir(folder);
    for (struct dirent *e; d && (e = readdir(d));) {
        char path[512];
        long t = -1;
        if (strncmp(e->d_name, "thermal_zone", 12))
            continue;
        snprintf(path, sizeof path, "%s/%s/temp", folder, e->d_name);
        FILE *f = fopen(path, "r");
        if (f && fscanf(f, "%ld", &t) != 1)
            t = -1;
        if (f)
            fclose(f);
        t = t >= 1000 ? t / 1000 : t;
        if (t > 0 && t < 150 && t > most)
            most = t;
    }
    if (d)
        closedir(d);
    return most;
}

/* For tests: both limits in seconds */
static double limit(double normal)
{
    const char *e = getenv("LIVEVIDEO_BLIND");
    return e ? atof(e) : normal;
}

/* The Goggles 3 tell temperatures only in DJI's log, for the fan's control: "e3t_temperature_group, 0<-> 612,  60, ..." in 0.1 degrees.
 * e3t, s2 and rf are chips. Reads what is new since the last time. */
static int logged(const char *path)
{
    static const char *const chips[] = {"e3t_temperature_group", "s2_temperature_group", "rf_temperature_group"};
    static struct { double heard; int degrees; } last[3];
    static char b[LOG_TAIL + 1];
    static off_t at = -1;
    static ino_t file;
    struct stat st;
    int fd = open(path, O_RDONLY | O_CLOEXEC), most = -1;
    if (fd >= 0 && !fstat(fd, &st)) {
        if (at < 0)
            at = st.st_size > LOG_TAIL ? st.st_size - LOG_TAIL : 0;
        else if (st.st_ino != file || st.st_size < at)
            at = 0;
        else if (st.st_size - at > LOG_TAIL)
            at = st.st_size - LOG_TAIL;
        file = st.st_ino;
        ssize_t n = pread(fd, b, LOG_TAIL, at);
        while (n > 0 && b[n - 1] != '\n') /* the rest of the line comes next time */
            n--;
        if (n > 0) {
            at += n;
            b[n] = 0;
            for (ssize_t i = 0; i < n; i++)
                if (!b[i])
                    b[i] = ' ';
            for (int c = 0; c < 3; c++)
                for (char *p = b; (p = strstr(p, chips[c])); p++) {
                    int v;
                    if (sscanf(p + strlen(chips[c]), ", %*d<-> %d", &v) == 1 && v > 0 && v < 1500)
                        last[c].degrees = v / 10, last[c].heard = now();
                }
        }
    }
    if (fd >= 0)
        close(fd);
    for (int c = 0; c < 3; c++)
        if (last[c].heard && now() - last[c].heard < limit(LOG_SILENT) && last[c].degrees > most)
            most = last[c].degrees;
    return most;
}

int hottest(const char *folder, const char *log)
{
    int t = zones(folder);
    return t >= 0 ? t : logged(log);
}

static int restore_radio(char **arguments)
{
    for (int tries = 0; tries < 2; tries++) {
        fprintf(stderr, "supervisor: restoring DJI's radio software\n");
        child c = start("restore", arguments, 0);
        wait_for(&c, RESTORE_END);
        end(&c, 5);
        if (ended_well(&c))
            return 0;
    }
    fprintf(stderr, "RADIO NOT RESTORED: switch the goggles off and on\n");
    return -1;
}

/* Until something ends the run. 0: that was no trouble */
static int watch(const run_plan *plan, child *radio, child *picture, int alive)
{
    int hot = 0;
    double seconds = plan->seconds;
    double begin = now(), heard = begin, look = begin, seen = 0; /* seen: when there last was a temperature */
    if (hottest(plan->temperature, plan->log) >= 0) {
        seen = begin;
    } else {
        fprintf(stderr, "supervisor: no temperature to watch, so at most %d s\n", BLIND_SECONDS);
        seconds = seconds && seconds < BLIND_SECONDS ? seconds : limit(BLIND_SECONDS);
    }
    for (;; usleep(20000)) {
        char bytes[64];
        double t = now();
        if (!running(picture))
            return ended_well(picture) ? 0 : (fprintf(stderr, "supervisor: the picture program failed\n"), 1);
        if (plan->radio && !running(radio))
            return fprintf(stderr, "supervisor: the radio program ended\n"), 1;
        if (stopped || (seconds && t - begin > plan->start_seconds + seconds))
            return 0;
        while (read(alive, bytes, sizeof bytes) > 0)
            heard = t;
        if (t - heard > PICTURE_SILENT)
            return fprintf(stderr, "supervisor: the picture program hangs\n"), 1;
        if (t - look >= 1) {
            int degrees = hottest(plan->temperature, plan->log);
            look = t;
            if (degrees >= 0)
                seen = t;
            else if (seen && t - seen > limit(BLIND_SECONDS))
                return fprintf(stderr, "supervisor: no temperature any more\n"), 1;
            hot = degrees >= HOT ? hot + 1 : 0;
            if (hot == 2)
                return fprintf(stderr, "supervisor: too hot, %d degrees\n", degrees), 1;
        }
    }
}

int supervise(const run_plan *plan)
{
    int alive[2];
    char number[16];
    struct sigaction a = {.sa_handler = stop};
    sigaction(SIGINT, &a, NULL), sigaction(SIGTERM, &a, NULL), sigaction(SIGHUP, &a, NULL);
    signal(SIGPIPE, SIG_IGN);
    if (pipe(alive))
        return perror("supervisor"), 1;
    fcntl(alive[0], F_SETFL, O_NONBLOCK), fcntl(alive[1], F_SETFL, O_NONBLOCK);
    fcntl(alive[0], F_SETFD, FD_CLOEXEC);
    child radio = {.name = "radio"}, picture;
    fcntl(alive[1], F_SETFD, FD_CLOEXEC); /* for the radio program; a hang of the other must show */
    if (plan->radio)
        radio = start("radio", plan->radio, 1);
    fcntl(alive[1], F_SETFD, 0);
    snprintf(number, sizeof number, "%d", alive[1]);
    setenv("LIVEVIDEO_ALIVE", number, 1);
    picture = start("picture", plan->picture, 1);
    close(alive[1]);

    int trouble = watch(plan, &radio, &picture, alive[0]);
    end(&picture, PICTURE_END); /* first, so that nobody looks at a frozen picture while the radio takes its time */
    if (plan->radio) {
        end(&radio, RADIO_END);
        int crashed = !WIFEXITED(radio.status), failed = !crashed && WEXITSTATUS(radio.status) == 3;
        if (crashed || failed) {
            trouble = 1;
            if (plan->restore && restore_radio(plan->restore))
                trouble = 2;
        }
    }
    close(alive[0]);
    return trouble;
}
