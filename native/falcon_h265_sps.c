/*
 * falcon_h265_sps.c — minimal bounds-checked HEVC (H.265) SPS parser. See falcon_h265_sps.h.
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "falcon_h265_sps.h"

#include <string.h>

#define MAX_SPS_RBSP_BYTES 1024u
#define MAX_SPS_DIM        16384u

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t bit_pos;
    int error;
} bitreader_t;

static uint32_t br_read_bits(bitreader_t *br, unsigned n)
{
    if (br->error || n == 0) return 0;
    if (n > 32u) { br->error = 1; return 0; }
    size_t total_bits = br->len * 8u;
    if (br->bit_pos > total_bits || (size_t)n > total_bits - br->bit_pos) {
        br->error = 1;
        return 0;
    }
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        size_t p = br->bit_pos + i;
        uint32_t bit = (uint32_t)((br->data[p >> 3] >> (7u - (p & 7u))) & 1u);
        v = (v << 1) | bit;
    }
    br->bit_pos += n;
    return v;
}

static void br_skip_bits(bitreader_t *br, size_t n)
{
    if (br->error) return;
    size_t total_bits = br->len * 8u;
    if (br->bit_pos > total_bits || n > total_bits - br->bit_pos) {
        br->error = 1;
        return;
    }
    br->bit_pos += n;
}

static uint32_t br_read_ue(bitreader_t *br)
{
    if (br->error) return 0;
    unsigned zeros = 0;
    while (zeros <= 30u) {
        uint32_t bit = br_read_bits(br, 1);
        if (br->error) return 0;
        if (bit) break;
        zeros++;
    }
    if (zeros > 30u) {
        br->error = 1;
        return 0;
    }
    if (zeros == 0) return 0;
    uint32_t suffix = br_read_bits(br, zeros);
    if (br->error) return 0;
    return ((1u << zeros) - 1u) + suffix;
}

static size_t rbsp_unescape(const uint8_t *src, size_t len, uint8_t *dst, size_t dst_cap)
{
    size_t out = 0;
    size_t i = 0;
    while (i < len) {
        if (i + 2u < len && src[i] == 0 && src[i + 1] == 0 && src[i + 2] == 3) {
            if (out + 2u > dst_cap) return 0;
            dst[out++] = 0;
            dst[out++] = 0;
            i += 3u;
            continue;
        }
        if (out + 1u > dst_cap) return 0;
        dst[out++] = src[i++];
    }
    return out;
}

/* Rec. ITU-T H.265 7.3.3 profile_tier_level(profilePresentFlag=1, maxNumSubLayersMinus1). */
static int skip_profile_tier_level(bitreader_t *br, unsigned max_sub_layers_minus1)
{
    /* general_profile_space(2) + general_tier_flag(1) + general_profile_idc(5) +
     * general_profile_compatibility_flag[32](32) + general_constraint_flags(48) +
     * general_level_idc(8) = 96 bits. */
    br_skip_bits(br, 96u);
    if (br->error) return -1;

    uint8_t sub_profile_present[6] = {0};
    uint8_t sub_level_present[6] = {0};
    for (unsigned i = 0; i < max_sub_layers_minus1; i++) {
        sub_profile_present[i] = (uint8_t)br_read_bits(br, 1);
        sub_level_present[i] = (uint8_t)br_read_bits(br, 1);
    }
    if (max_sub_layers_minus1 > 0) {
        for (unsigned i = max_sub_layers_minus1; i < 8u; i++)
            br_skip_bits(br, 2u);
    }
    for (unsigned i = 0; i < max_sub_layers_minus1; i++) {
        if (sub_profile_present[i]) br_skip_bits(br, 88u);
        if (sub_level_present[i]) br_skip_bits(br, 8u);
    }
    return br->error ? -1 : 0;
}

int falcon_h265_parse_sps_nal(const uint8_t *nal, size_t len, falcon_h265_sps_info_t *out)
{
    if (!nal || !out || len < 6u) return -1;
    memset(out, 0, sizeof *out);

    /* Validate 2-byte HEVC NAL header. */
    if ((nal[0] & 0x80u) != 0) return -1;                 /* forbidden_zero_bit must be 0 */
    uint8_t nal_type = (uint8_t)((nal[0] >> 1) & 0x3Fu);
    if (nal_type != 33u) return -1;                       /* HEVC SPS_NUT */

    uint8_t rbsp[MAX_SPS_RBSP_BYTES];
    size_t rbsp_len = rbsp_unescape(nal + 2, len - 2, rbsp, sizeof rbsp);
    if (rbsp_len < 4u) return -1;

    bitreader_t br = { .data = rbsp, .len = rbsp_len, .bit_pos = 0, .error = 0 };

    (void)br_read_bits(&br, 4);                           /* sps_video_parameter_set_id */
    unsigned max_sub_layers_minus1 = br_read_bits(&br, 3);/* sps_max_sub_layers_minus1 */
    (void)br_read_bits(&br, 1);                           /* sps_temporal_id_nesting_flag */
    if (br.error || max_sub_layers_minus1 > 6u) return -1;

    if (skip_profile_tier_level(&br, max_sub_layers_minus1) != 0) return -1;

    uint32_t sps_id = br_read_ue(&br);
    uint32_t chroma_format_idc = br_read_ue(&br);
    if (br.error || sps_id > 15u || chroma_format_idc > 3u) return -1;

    uint32_t separate_colour_plane_flag = 0;
    if (chroma_format_idc == 3u) {
        separate_colour_plane_flag = br_read_bits(&br, 1);
        if (br.error) return -1;
    }

    uint32_t pic_w = br_read_ue(&br);
    uint32_t pic_h = br_read_ue(&br);
    if (br.error || pic_w == 0 || pic_h == 0 || pic_w > MAX_SPS_DIM || pic_h > MAX_SPS_DIM)
        return -1;

    uint32_t crop_flag = br_read_bits(&br, 1);
    if (br.error) return -1;

    uint32_t disp_w = pic_w;
    uint32_t disp_h = pic_h;
    if (crop_flag) {
        uint32_t left = br_read_ue(&br);
        uint32_t right = br_read_ue(&br);
        uint32_t top = br_read_ue(&br);
        uint32_t bottom = br_read_ue(&br);
        if (br.error) return -1;

        uint32_t chroma_array = separate_colour_plane_flag ? 0u : chroma_format_idc;
        uint32_t sub_w = (chroma_array == 1u || chroma_array == 2u) ? 2u : 1u;
        uint32_t sub_h = (chroma_array == 1u) ? 2u : 1u;

        uint64_t crop_x = ((uint64_t)left + (uint64_t)right) * sub_w;
        uint64_t crop_y = ((uint64_t)top + (uint64_t)bottom) * sub_h;
        if (crop_x >= pic_w || crop_y >= pic_h) return -1;
        disp_w = (uint32_t)(pic_w - crop_x);
        disp_h = (uint32_t)(pic_h - crop_y);
    }

    if (disp_w == 0 || disp_h == 0 || disp_w > MAX_SPS_DIM || disp_h > MAX_SPS_DIM)
        return -1;

    out->coded_width = pic_w;
    out->coded_height = pic_h;
    out->width = disp_w;
    out->height = disp_h;
    out->chroma_format_idc = chroma_format_idc;
    out->has_crop = crop_flag ? 1 : 0;
    return 0;
}

static size_t find_start_code(const uint8_t *b, size_t n, size_t from, size_t *sc_len)
{
    for (size_t i = from; i + 2u < n; i++) {
        if (b[i] == 0 && b[i + 1] == 0) {
            if (b[i + 2] == 1) { *sc_len = 3u; return i; }
            if (i + 3u < n && b[i + 2] == 0 && b[i + 3] == 1) { *sc_len = 4u; return i; }
        }
    }
    return n;
}

int falcon_h265_find_and_parse_sps(const uint8_t *au, size_t len, falcon_h265_sps_info_t *out)
{
    if (!au || !out || len < 6u) return -1;
    size_t sc_len = 0;
    size_t pos = find_start_code(au, len, 0, &sc_len);
    while (pos < len) {
        size_t nal_start = pos + sc_len;
        if (nal_start + 2u > len) break;
        size_t next_sc_len = 0;
        size_t next = find_start_code(au, len, nal_start, &next_sc_len);
        size_t nal_len = next - nal_start;
        if (nal_len >= 2u && ((au[nal_start] >> 1) & 0x3Fu) == 33u) {
            if (falcon_h265_parse_sps_nal(au + nal_start, nal_len, out) == 0)
                return 0;
        }
        pos = next;
        sc_len = next_sc_len;
    }
    return -1;
}
