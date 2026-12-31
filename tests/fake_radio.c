/* A radio for OpenOFDM's IQ server (view/iq_capture.c) on a computer: the frames of the file $FAKE_FRAMES, each after its length,
 * one every $FAKE_PACE microseconds, the first ones once $FAKE_WAIT exists. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <signal.h>
#include <unistd.h>
#include "tg.h"
#include "radio.h"
#include "iq_capture.h"

static radio_frame_t frame;
static FILE *file;
uint64_t now_us(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1000000ull + t.tv_nsec / 1000; }
radio_frame_t *radio_next(int ms)
{
    static uint64_t due;
    uint32_t n;
    if (access(getenv("FAKE_WAIT"), F_OK) || (!file && !(file = fopen(getenv("FAKE_FRAMES"), "rb"))) || fread(&n, 4, 1, file) != 1 ||
        n > sizeof frame.u.bytes || fread(frame.u.bytes, 1, n, file) != n)
        return usleep(ms * 100), NULL;
    due = due ? due + atoi(getenv("FAKE_PACE")) : now_us();
    while (now_us() < due)
        usleep(100);
    return &frame;
}
void radio_done(void) {}
void radio_stats(radio_stats_t *s) { memset(s, 0, sizeof *s); }

int radio_hooked(void) { return 1; }
int radio_open(void) { return 0; }
int radio_tune(int mhz) { return 0; }
int radio_start(int antennas, uint32_t flags) { return 0; }
int radio_load(const char *hook, const volatile int *stop) { return 0; }
int radio_park(int wait_ms, const volatile int *stop) { return 0; }
int radio_stock(int wait) { return 0; }
int s2_radio_present(void) { return 0; }
int viewer_radio_back(void) { return 0; }
void radio_gain(int db) {}
void radio_stop(void) {}
void radio_close(void) {}
void viewer_analog_round(void) {}
void iq_diag_start(void) {}
void iq_diag_set_clients(int n) {}
void iq_diag_session(tgiq_session_t *out) { memset(out, 0, sizeof *out); }
iq_pull_t *iq_pull_begin(uint32_t flags) { return NULL; }
int iq_pull_next(iq_pull_t *p, void *buf, uint32_t cap, uint32_t *len) { return 0; }
void iq_pull_free(iq_pull_t *p) {}
int log_rec_set(uint32_t mask, uint32_t value) { return 0; }
uint32_t log_rec_state(uint64_t *bytes, char *path, size_t cap) { return 0; }
int screen_open(int w, int h, int (*wait)(void)) { abort(); }
void *screen_get(void) { abort(); }
int screen_push(void *b) { abort(); }
void screen_close(void) { abort(); }

static volatile int stop;
static void end(int signal) { stop = 1; }
int main(void)
{
    signal(SIGTERM, end);
    return run_iq_capture(5806, 0, -18, "", NULL, &stop);
}
