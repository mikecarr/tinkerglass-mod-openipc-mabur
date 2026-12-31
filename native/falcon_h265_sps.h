/*
 * falcon_h265_sps.h — minimal bounds-checked HEVC (H.265) SPS parser.
 *
 * Extracts coded and conformance-cropped luma resolution directly from Annex-B bitstreams
 * so VIDEO0 and VC8000D are opened lazily for the exact incoming stream dimensions.
 *
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#ifndef FALCON_H265_SPS_H
#define FALCON_H265_SPS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t coded_width;
    uint32_t coded_height;
    uint32_t width;
    uint32_t height;
    uint32_t chroma_format_idc;
    int has_crop;
} falcon_h265_sps_info_t;

/* Parse an HEVC SPS NAL starting at the 2-byte NAL header (no Annex-B start code).
 * Returns 0 on success, -1 if malformed, truncated, or out of range. */
int falcon_h265_parse_sps_nal(const uint8_t *nal, size_t len, falcon_h265_sps_info_t *out);

/* Scan an Annex-B H.265 access unit for the first valid SPS (NAL unit type 33) and parse it.
 * Returns 0 on success, -1 if no valid SPS is found. */
int falcon_h265_find_and_parse_sps(const uint8_t *au, size_t len, falcon_h265_sps_info_t *out);

#ifdef __cplusplus
}
#endif
#endif /* FALCON_H265_SPS_H */
