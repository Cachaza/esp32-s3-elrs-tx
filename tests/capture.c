// SPDX-License-Identifier: GPL-3.0-or-later
// Match every logged 3.x radio decode against the scheduled test payload.
#include "link.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    link_t link;
    link_init(&link, (const uint8_t[]){0x12,0x34,0x56,0x79}, 3);
    rc_t rc;
    for (unsigned i=0; i<CHANNELS; ++i) rc.ch[i] = 992;
    rc.ch[2] = rc.ch[4] = 172;
    char line[256];
    unsigned slot = 0, count = 0, first = 0;
    while (fgets(line,sizeof(line),stdin)) {
        if (strncmp(line,"H ",2)) continue;
        char payload[17], expected[17];
        unsigned nonce, index;
        assert(sscanf(line,"H %*u %u %u %16s",&nonce,&index,payload) == 3);
        // Hop 0 also occurs at the very last slot. The nonce disambiguates it.
        do {
            ++slot;
            assert(slot <= 4*HOPS);
        } while (slot/4 % HOPS != index || (uint8_t)slot != nonce);
        rc.ch[0] = ((slot-1)/320)&1 ? 1811 : 172;
        uint8_t data[8];
        packet(&link,slot,&rc,data);
        for (int i=0; i<8; ++i) snprintf(expected+2*i,3,"%02x",data[i]);
        assert(!strcmp(payload,expected));
        if (!count) first = slot;
        ++count;
    }
    assert(count > 0);
    printf("%u radio payloads match byte for byte, slots %u through %u\n",count,first,slot);
}
