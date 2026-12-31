/* Frames of radio samples as OpenOFDM's IQ recorder and IQ stream have them (struct iqp_frame_hdr): this
 * header, then the samples. */
#pragma once
#include <stdint.h>

enum { FRAME_MAGIC = 0x31505149, FRAME_BYTES = 32768, FRAME_SAMPLES = 32768 }; /* at most, without the header */

typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t seq;
    uint8_t format, shift; /* the low 4 bits of format: see frame_rate */
    uint16_t samples, peak;
    uint32_t lost; /* samples the radio lost before this frame */
} frame_header;

int frame_rate(const frame_header *);  /* samples a second, 0 if we cannot read the format */
int frame_bytes(const frame_header *); /* the samples' */
void frame_unpack(const frame_header *, const uint8_t *data, int8_t *iq); /* room for FRAME_SAMPLES pairs + 128 bytes */
