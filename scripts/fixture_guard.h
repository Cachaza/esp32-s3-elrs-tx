// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stdint.h>

// Only the dedicated 4.x Wide test generator guarantees CH3 and CH5 low.
// Reject contradictory RC before the telemetry history and channel state.
// Keep the original payload in the trace, including rejected frames.
static inline bool fixture_permits(const uint8_t p[8]) {
    if ((p[0] & 3) != 0) return true;
    // CH3 occupies bits 20..29 of the little-endian stick field p[1..5].
    return !(p[3] & 0xf0) && !(p[4] & 0x3f) && !(p[6] & 0x80);
}
