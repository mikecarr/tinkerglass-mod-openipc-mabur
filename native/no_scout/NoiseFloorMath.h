/* SPDX-License-Identifier: AGPL-3.0-or-later
 * For link_own only, in place of a file of devourer's that mabur-ground includes: the levels (dBm) that `busy_dbm` in maburgs.toml may have,
 * as its comment there lists them. */
#pragma once
#include <cstdint>

namespace devourer::nf {
inline constexpr int8_t kNhmAbsThDbm[11] = {-104, -101, -98, -95, -92, -89, -86, -83, -80, -75, -70};
}
