// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "handset.h"
#ifndef MODULE_CHECK
#define MODULE_CHECK 0
#endif
#ifndef MODULE_RETURN
#define MODULE_RETURN 0
#endif
#include "../scripts/fixture_guard.h"

// One joint cycle of the hop table, nonce and 1:16 reply schedule.
// Repeat without resetting link or decoder state. Never wrap at 2^32 slots.
enum { MODULE_PERIOD = 4*HOPS*4, MODULE_REPLY_SLOT = 16 };
_Static_assert(MODULE_PERIOD%256==0 && MODULE_PERIOD%MODULE_REPLY_SLOT==0,
               "module phase must preserve nonce and reply slots");
static inline unsigned module_next(unsigned slot) {
    return slot==MODULE_PERIOD ? 1 : slot+1;
}

// Wait for a full freshness interval of distinct valid frames before start.
// A new stream that replaces the queue during PHY setup cannot inherit a session.
static inline bool module_ready(const input_t *in) {
    return in->at-in->since >= STALE_US;
}

// Verify the actual encoded throttle and arm bits at the packet/wave boundary.
// Bench clamps only. A receiver must still validate its own output.
static inline bool module_packet_ok(unsigned slot,const uint8_t d[8]) {
    if (slot%320==1) return (d[0]&3)==2;
    return !(d[0]&3) && fixture_permits(d);
}
