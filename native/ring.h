/* The way of the samples from the radio program (radio.patch) to ours without a socket: a file without a name that both have
 * mapped, its descriptor in $LIVEVIDEO_RING. A head, then from RING_HEAD on `places` places of `size` bytes: the length of a
 * frame, and the frame. The radio waits for nobody: a place is overwritten once `places` more frames have come. */
#pragma once
#include <stdint.h>

enum { RING_MAGIC = 0x3152564c, RING_HEAD = 4096 };
typedef struct {
    uint32_t magic, size, places;
    uint32_t written; /* frames so far; frame n is in place n % places */
} ring_head;
