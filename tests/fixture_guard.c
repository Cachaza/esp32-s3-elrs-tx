// SPDX-License-Identifier: GPL-3.0-or-later
#include "fixture_guard.h"
#include <assert.h>

int main(void) {
    const uint8_t bad[] = {0xdc,0xe8,0x0d,0x0d,0xe2,0xbb,0xe2,0xcf};
    assert(!fixture_permits(bad));
    // Exercise every possible CH3, CH5 and ACK with neighboring sticks high.
    for (unsigned throttle=0; throttle<1024; ++throttle)
        for (unsigned flags=0; flags<4; ++flags) {
            uint8_t p[8] = {0xfc,255,255,15|(throttle<<4),192|(throttle>>4),255,63|(flags<<6),0};
            assert(fixture_permits(p)==(throttle==0 && flags<2));
            p[0] |= 2;
            assert(fixture_permits(p));
        }
}
