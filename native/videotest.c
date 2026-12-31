/* Turns recorded packets into video: videotest -c CONFIG [-k] PACKETS OUTPUT
 * -k: writes only the pictures that can be shown. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gate.h"

typedef struct { FILE *out; uint64_t us; int shown_only; gate gate; } result;

static void on_picture(void *context, const picture *p)
{
    result *r = context;
    printf("picture us=%llu number=%u bytes=%d key=%d whole=%d\n", (unsigned long long)r->us, p->number, p->bytes, p->key,
           p->whole);
    if (!r->shown_only || gate_pass(&r->gate, p))
        fwrite(p->data, 1, p->bytes, r->out);
}

static void on_osd(void *context, int rows, int cols, const uint16_t *cells)
{
    printf("osd us=%llu %dx%d ", (unsigned long long)((result *)context)->us, cols, rows);
    for (int i = 0; i < rows * cols; i++)
        printf("%02x", cells[i] & 255);
    puts("");
}

int main(int argc, char **argv)
{
    const char *config = NULL;
    int c, shown_only = 0;
    while ((c = getopt(argc, argv, "c:k")) != -1)
        if (c == 'c')
            config = optarg;
        else if (c == 'k')
            shown_only = 1;
        else
            return 2;
    if (argc - optind != 2 || !config)
        return fprintf(stderr, "videotest -c CONFIG [-k] PACKETS OUTPUT\n"), 2;
    FILE *in = fopen(argv[optind], "rb");
    result r = {fopen(argv[optind + 1], "wb"), 0, shown_only, {0}};
    video *v = in && r.out ? video_new(config, on_picture, &r) : NULL;
    if (!v)
        return 1;
    video_on_osd(v, on_osd, &r);
    struct __attribute__((packed)) { uint32_t bytes; uint64_t us; uint16_t number; } h;
    static uint8_t body[4096];
    while (fread(&h, sizeof h, 1, in) == 1) {
        if (h.bytes > sizeof body || fread(body, 1, h.bytes, in) != h.bytes)
            return fprintf(stderr, "damaged file\n"), 1;
        for (; r.us && r.us + 20000 < h.us; video_poll(v, r.us))
            r.us += 20000;
        r.us = h.us;
        video_packet(v, h.us, h.number, body, h.bytes);
    }
    r.us += 1000000;
    video_poll(v, r.us);
    video_free(v);
    fclose(in);
    return fclose(r.out) != 0;
}
