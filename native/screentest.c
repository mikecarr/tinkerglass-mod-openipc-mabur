/* Shows a file of pictures: screentest FILE [seconds to stay open]. A picture starts at each parameter set or first slice. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "screen.h"

static volatile sig_atomic_t stopped;
static void stop(int s) { (void)s; stopped = 1; }

static int starts(const uint8_t *b, long at, long n)
{
    if (at + 7 > n || memcmp(b + at, "\0\0\0\1", 4))
        return 0;
    int type = b[at + 4] >> 1 & 63;
    return type == 32 || (type < 32 && b[at + 6] & 128 && !(type >= 16)) || (at == 0);
}

int main(int argc, char **argv)
{
    static uint8_t b[4 << 20];
    FILE *f = argc > 1 ? fopen(argv[1], "rb") : NULL;
    long n = f ? (long)fread(b, 1, sizeof b, f) : 0;
    double stay = argc > 2 ? atof(argv[2]) : 0;
    int w = 0, h = 0, r = 0;
    signal(SIGTERM, stop);
    if (screen_size(b, n, &w, &h))
        return fprintf(stderr, "no size\n"), 3;
    if (screen_open(w, h, &stopped))
        return 1;
    puts("open"), fflush(stdout);
    for (long at = 0, end; at < n && !r && !stopped; at = end) {
        for (end = at + 4; end < n && !starts(b, end, n); end++)
            ;
        r = screen_picture(b + at, end - at, at);
    }
    for (int i = 0; i < stay * 100 && !stopped && !screen_back_pressed(); i++)
        usleep(10000);
    screen_stats s = screen_get_stats();
    printf("back=%d result=%d submitted=%ld decoded=%ld shown=%ld errors=%ld\n", screen_back_pressed(), r, s.submitted, s.decoded,
           s.shown, s.errors);
    screen_close();
    puts("closed"), fflush(stdout);
    _exit(r ? 1 : 0);
}
