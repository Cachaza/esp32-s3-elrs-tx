// SPDX-License-Identifier: GPL-3.0-or-later
#include "module.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    input_t in={.since=1000,.at=1000+STALE_US-1};
    assert(!module_ready(&in));
    ++in.at;
    assert(module_ready(&in));
    input_stamp(&in,in.at+STALE_US);
    assert(in.since==1000 && module_ready(&in));
    input_stamp(&in,in.at+STALE_US+1);
    assert(in.since==in.at && !module_ready(&in));
    const uint8_t uid[]={0x12,0x34,0x56,0x79};
    link_t l;
    link_init(&l,uid,4);
    l.telemetry=true;
    rc_t rc={0};
    for (unsigned n=1,phase=1;n<=MODULE_PERIOD*3;++n,phase=module_next(phase)) {
        uint8_t expected[8],actual[8];
        assert(channel(&l,n)==channel(&l,phase));
        if (n%16==0) continue;
        rc.ch[0]=n&2047;
        l.ack=n&1;
        packet(&l,n,&rc,expected);
        packet(&l,phase,&rc,actual);
        assert(!memcmp(expected,actual,8));
        assert(module_packet_ok(phase,actual));
        if (n%320==1) continue;
        for (int bit=20; bit<=29; ++bit) {
            actual[1+bit/8]^=1<<(bit%8);
            assert(!module_packet_ok(phase,actual));
            actual[1+bit/8]^=1<<(bit%8);
        }
        actual[6]|=128;
        assert(!module_packet_ok(phase,actual));
    }
    const uint8_t wrong[]={0xdc,0xe8,0x0d,0x0d,0xe2,0xbb,0xe2,0xcf};
    assert(valid_downlink(&l,(uint8_t)2908,wrong)); // same nonce-dependent checksum
    assert(!module_packet_ok(2908,wrong));
    puts("Module phase wraps, start gate and payload clamps passed");
}
