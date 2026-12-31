/* A card for test_card.py. $FAKE_CARD: "after=3 broken=1 gone=60 drone=112 bad=5 skip=7 dumb=3", see below. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "../native/card.h"
static volatile int stopped, tuned;
static int tries;
static double value(const char *name, double normal)
{
    const char *all = getenv("FAKE_CARD"), *at = all ? strstr(all, name) : NULL;
    return at ? atof(at + strlen(name)) : normal;
}
int card_open(const char *folder, int channel, char *why, int size)
{
    (void)folder;
    if (tries++ < value("after=", 0)) /* so many times it is not there */
        return snprintf(why, size, "no card"), 1;
    if (value("broken=", 0))
        return snprintf(why, size, "does not start"), -1;
    tuned = channel;
    fprintf(stderr, "opened %d\n", channel);
    return 0;
}
int card_tune(int channel) { tuned = channel; fprintf(stderr, "tuned %d\n", channel); return 0; }
void card_stop(void) { stopped = 1; }
void card_close(void) { fprintf(stderr, "closed\n"); }
int card_listen(void (*on_frame)(void *, const card_frame *), void *context)
{
    static const uint8_t drone[6] = {0x57, 0x42, 0x75, 0x05, 0xd6, 0x00};
    int gone = value("gone=", 0), bad = value("bad=", 0), skip = value("skip=", 0), dumb = value("dumb=", 0);
    for (int n = 1; !stopped; n++) { /* one frame each 10 ms; every 4th is of another sender, every 5th of ours has the OSD's kind */
        uint8_t d[60] = {n % 5 ? 0x88 : 0x40};
        if (gone && n > gone)
            return -1;
        usleep(10000);
        memcpy(d + 10, drone, 6);
        d[10] ^= n % 4 == 0;
        d[22] = n << 4, d[23] = n >> 4;
        memset(d + (n % 5 ? 26 : 24), n, 30);
        card_frame f = {.data = d, .bytes = (n % 5 ? 26 : 24) + 30 + 4, .bad = bad && n % bad == 0, .rate = 12, .strength = {60, 50}};
        if (dumb && n % dumb == 1) /* no signal report with this one; the first as well */
            f.strength[0] = f.strength[1] = 0;
        if (tuned == (int)value("drone=", 144) && !(skip && n % skip == 0))
            on_frame(context, &f);
    }
    return 0;
}
