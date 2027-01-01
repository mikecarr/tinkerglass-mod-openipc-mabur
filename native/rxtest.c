/* Decode a recording and time it: rxtest FILE [-o PACKETS] [-r] [-f OFFSET_HZ] [-n REPEATS] [-l LDPC_ROUNDS]
 * -r: the file holds complex float samples at 20 MS/s instead of an .iqp recording. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "frames.h"
#include "rx.h"

typedef struct { FILE *out; long good, bad, other; } result;

static void on_packet(void *context, const rx_packet *p)
{
    result *r = context;
    if (p->status == RX_GOOD)
        r->good++;
    else if (p->status == RX_BAD_CHECKSUM)
        r->bad++;
    else
        r->other++;
    if (!r->out)
        return;
    struct __attribute__((packed)) { uint64_t start; float cfo; uint16_t length; uint8_t mcs, ldpc, stbc, status, pad[2]; }
        head = {p->start, p->cfo_hz, p->length, p->mcs, p->ldpc, p->stbc, p->status, {0}};
    fwrite(&head, sizeof head, 1, r->out);
    if (p->psdu)
        fwrite(p->psdu, 1, p->length, r->out);
}

/* The sample rate of a recording, or 0 if it is none that we can read. */
static int rate_of(FILE *f)
{
    frame_header h;
    return fread(&h, sizeof h, 1, f) == 1 && h.magic == FRAME_MAGIC ? frame_rate(&h) : 0;
}

/* Feeds the file once. Returns seconds of signal, or -1 if it is damaged. */
static double feed(rx *r, FILE *f, int raw, int rate)
{
    static uint8_t data[2 * 65536];
    static int8_t iq[2 * 65536 + 128];
    double samples = 0;
    if (raw) {
        size_t n;
        while ((n = fread(data, 8, sizeof data / 8, f)) > 0) {
            rx_push_20m(r, (float *)data, n);
            samples += n;
        }
        return samples / 20e6;
    }
    frame_header h;
    while (fread(&h, sizeof h, 1, f) == 1) {
        if (h.magic != FRAME_MAGIC || frame_rate(&h) != rate)
            return -1;
        if (fread(data, 1, frame_bytes(&h), f) != (size_t)frame_bytes(&h))
            break;
        frame_unpack(&h, data, iq);
        rx_push_silence(r, h.lost);
        rx_push_raw(r, iq, h.samples, h.shift);
        samples += (double)h.lost + h.samples;
    }
    return samples / rate;
}

int main(int argc, char **argv)
{
    const char *out = NULL;
    double offset = -0.5e6, signal = 0;
    int raw = 0, repeats = 1, rounds = 0, c;
    if (argc < 2)
        return fprintf(stderr, "usage: rxtest FILE [-o PACKETS] [-r] [-f OFFSET_HZ] [-n REPEATS] [-l LDPC_ROUNDS]\n"), 2;
    FILE *f = fopen(argv[1], "rb");
    if (!f)
        return perror(argv[1]), 1;
    for (optind = 2; (c = getopt(argc, argv, "o:rf:n:l:")) != -1;)
        switch (c) {
        case 'o': out = optarg; break;
        case 'r': raw = 1; break;
        case 'f': offset = atof(optarg); break;
        case 'n': repeats = atoi(optarg); break;
        case 'l': rounds = atoi(optarg); break;
        default: return 2;
        }
    result res = {0};
    if (out && !(res.out = fopen(out, "wb")))
        return perror(out), 1;
    int rate = raw ? 30720000 : rate_of(f);
    if (!rate)
        return fprintf(stderr, "%s: not an IQP1 recording with 30.72, 27 or 22.4 MS/s samples\n", argv[1]), 1;
    rx *r = rx_new(raw ? 0 : offset, raw ? 0 : rate, on_packet, NULL, &res);
    if (!r)
        return fprintf(stderr, "out of memory\n"), 1;
    rx_set_min_rounds(r, rounds);
    for (int i = 0; i < repeats; i++) {
        rewind(f);
        double s = feed(r, f, raw, rate);
        if (s < 0)
            return fprintf(stderr, "%s: damaged\n", argv[1]), 1;
        signal += s;
    }
    rx_finish(r);
    if (res.out && fclose(res.out))
        return perror(out), 1;

    rx_stats all = rx_get_stats(r), *s = &all;
    static const char *names[] = {"resample", "find", "demodulate", "ldpc"};
    double total = 0;
    printf("%.3f s of signal: %ld good, %ld bad, %ld other; %ld looks, %ld codewords, %.2f rounds each\n", signal, res.good,
           res.bad, res.other, s->candidates, s->codewords, s->codewords ? (double)s->rounds / s->codewords : 0);
    printf("searched %.0f %% of the blocks outside packets\n", s->blocks ? 100.0 * s->open / s->blocks : 0);
    for (int i = 0; i < RX_STAGES; total += s->seconds[i++])
        printf("%-11s %6.1f %% of one core\n", names[i], 100 * s->seconds[i] / signal);
    printf("%-11s %6.1f %%\n", "total", 100 * total / signal);
    rx_free(r);
    fclose(f);
    return 0;
}
