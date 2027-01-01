/* SPDX-License-Identifier: AGPL-3.0-or-later
 * See ScanPlan.h. */
#pragma once
#include "chanmig/ScanPlan.h"

namespace devourer::chanmig {

struct SurveyDwell {
    ChannelDef def;
    uint64_t seq = 0, round = 0;
    int64_t t_start_ms = 0, t_end_ms = 0, retune_us = 0, settle_ms = 0, observe_ms = 0;
    uint32_t flags = 0, fa_ofdm = 0, cca_ofdm = 0, frames = 0, dvr_frames = 0;
    bool valid_fa = false, valid_igi = false, valid_nhm = false;
    uint8_t igi = 0;
};

} // namespace devourer::chanmig
