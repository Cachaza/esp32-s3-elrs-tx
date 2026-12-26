// SPDX-License-Identifier: GPL-3.0-or-later
#include "link.h"
#include "wave.h"
#include "elrs4_ota.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    parser_t p = {0};
    rc_t rc = {0};
    uint8_t input[RC_LEN] = {0xee,24,0x16};
    memset(input+3,0xff,22);
    input[25] = elrs4_crsf_crc8(input+2,23);
    for (unsigned cut=0; cut<RC_LEN; ++cut) {
        for (unsigned i=0; i<cut; ++i) assert(!crsf_push(&p,input[i],&rc));
        for (unsigned i=0; i<RC_LEN; ++i) assert(crsf_push(&p,input[i],&rc)==(i==25));
        for (int i=0; i<CHANNELS; ++i) assert(rc.ch[i]==2047);
    }
    input[25] ^= 1;
    for (unsigned i=0; i<RC_LEN; ++i) assert(!crsf_push(&p,input[i],&rc));

    link_t l;
    link_init(&l,(const uint8_t[]){0x12,0x34,0x56,0x79},4);
    l.telemetry = true;
    uint8_t d[8];
    packet(&l,1,&rc,d);
    assert(d[3]==27 && d[4]==8);
    l.ack = true;
    packet(&l,2,&rc,d);
    assert(d[6]==255);
    uint8_t stats[] = {0,126,76,128,98,108,0,0};
    unsigned crc = elrs4_ota4_crc14(stats,0x5679 ^ 0x400 ^ 16);
    stats[0] = (crc>>8)<<2;
    stats[7] = crc;
    assert(valid_downlink(&l,16,stats));
    assert(!valid_downlink(&l,32,stats));
    uint8_t msg[14];
    crsf_stats(stats,msg);
    assert(msg[0]==0xc8 && msg[1]==12 && msg[2]==0x14 && (int8_t)msg[3]==-76);
    assert(msg[5]==98 && msg[6]==27 && msg[13]==elrs4_crsf_crc8(msg+2,11));
    stats[4] ^= 1;
    assert(!valid_downlink(&l,16,stats));
    wave_t w;
    wave_init(&w,true);
    assert((w.chirp[1]>>10)&512);  // first slope from negative frequency
    wave_init(&w,false);
    assert(!((w.chirp[1]>>10)&512));
    puts("CRSF resync, corruption, telemetry nonce, acknowledgement and chirp direction passed");
}
