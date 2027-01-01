/* Make a packet and time it: txtest FRAME OUTPUT LEVEL
 * FRAME: a file with the frame, without its checksum. OUTPUT: pairs of 16-bit samples at 20 MS/s, or with LEVEL "wave" as in wave.h. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "tx.h"
#include "wave.h"

static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec * 1e-9;
}

int main(int argc, char **argv)
{
    static uint8_t frame[TX_MOST + 1];
    static int16_t iq[2 * TX_MOST_SAMPLES];
    if (argc != 4)
        return fprintf(stderr, "usage: txtest FRAME OUTPUT LEVEL\n"), 2;
    FILE *in = fopen(argv[1], "rb");
    if (!in)
        return perror(argv[1]), 1;
    int length = fread(frame, 1, sizeof frame, in), count = 0;
    fclose(in);
    tx_make_tables();
    double start = now();
    for (int i = 0; i < 100; i++)
        count = !strcmp(argv[3], "wave") ? wave_make(frame, length, iq) : tx_packet(frame, length, atof(argv[3]), iq);
    double each = (now() - start) / 100;
    if (!count)
        return fprintf(stderr, "txtest: the frame is empty or too long\n"), 1;
    FILE *out = fopen(argv[2], "wb");
    if (!out || fwrite(iq, 4, count, out) != (size_t)count || fclose(out))
        return perror(argv[2]), 1;
    printf("%d bytes, %d samples, %.0f us on the air, %.0f us to make\n", length, count, count / 20.0, each * 1e6);
}
