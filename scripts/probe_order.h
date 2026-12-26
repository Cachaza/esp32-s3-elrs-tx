// SPDX-License-Identifier: GPL-3.0-or-later
// 250 Hz fixture: the nonce wraps after 256 slots (64 hops), the hop
// index after 240 hops. Both preserve the low gcd(64,240)=16 residue.
// Candidates name the reference hop, so use the reference nonce too.
// Keep the original order on ties or no match. Never discard a fallback.
static inline int prefer_reference_hop(int *candidates, int count, unsigned reference) {
    int selected = -1;
    for (int i = 0; i < count; ++i) {
        if ((candidates[i] & 15u) != ((reference >> 2) & 15u)) continue;
        if (selected >= 0) return 0;
        selected = i;
    }
    if (selected <= 0) return 0;
    int first = candidates[selected];
    for (int i = selected; i > 0; --i) candidates[i] = candidates[i-1];
    candidates[0] = first;
    return 1;
}
