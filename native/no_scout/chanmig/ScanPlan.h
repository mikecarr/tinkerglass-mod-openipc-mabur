/* SPDX-License-Identifier: AGPL-3.0-or-later
 * For link_own only, in place of devourer's files: the names that mabur-ground's search for other channels needs to be compiled. The goggles' own radio
 * stays on one channel (LinkCard::can_scout() is false), so there is never anything to search here. */
#pragma once
#include <cstdint>
#include <vector>

enum ChannelWidth_t { CHANNEL_WIDTH_20, CHANNEL_WIDTH_40 };

namespace devourer::chanmig {

enum { kFlagRetuneFailed = 1, kFlagNhmMissing = 2, kFlagReadFailed = 4 };

struct ChannelDef {
    int band = 0, primary = 0, offset = 0;
    ChannelWidth_t width = CHANNEL_WIDTH_20;
};

struct ScanPlanConfig {
    std::vector<ChannelDef> candidates;
    int dwell_ms = 0, settle_ms = 0, backup_revisit_ms = 0, bg_revisit_ms = 0, fail_retry_ms = 0;
};

class ScanScheduler {
  public:
    struct DwellPlan {
        bool valid = false;
        uint8_t bin_ch = 0;
        ChannelDef def;
        uint64_t round = 0;
    };
    explicit ScanScheduler(const ScanPlanConfig &) {}
    DwellPlan next(int64_t) { return {}; }
    void complete(const DwellPlan &, int64_t, bool) {}
    uint64_t rounds_complete() const { return 0; }
};

} // namespace devourer::chanmig
