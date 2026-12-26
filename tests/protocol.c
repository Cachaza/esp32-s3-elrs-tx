// SPDX-License-Identifier: GPL-3.0-or-later
#include "link.h"
#include "wave.h"
#include "handset.h"
#include "elrs4_ota.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static unsigned sensor_count, stats_count;
static const uint8_t battery[] = {0xc8,10,8,0,84,0,0,0,0,0,77,0xee};

void handset_data(const uint8_t *msg, unsigned len) {
    assert(len==sizeof(battery) && !memcmp(msg,battery,len));
    ++sensor_count;
}

void handset_stats(const uint8_t packet[8]) {
    assert((packet[0]&3)==0);
    ++stats_count;
}

static void test_fragment_priority(void) {
    elrs4_tx_state_t state;
    elrs4_tx_init(&state,(const uint8_t[]){0,0,0x12,0x34,0x56,0x79},ELRS4_TLM_1_16);
    uint8_t packets[][8] = {{1,1},{1,2},{0,3},{0,0}};
    memcpy(packets[0]+2,battery,5);
    memcpy(packets[1]+2,battery+5,5);
    for (unsigned i=0; i<4; ++i) {
        uint8_t *p = packets[i], nonce = 16*(i+1);
        if (i>=2) p[6] = battery[8+i];
        unsigned crc = elrs4_ota4_crc14(p,state.crc_init^nonce);
        p[0] |= (crc>>8)<<2;
        p[7] = crc;
        uint8_t frame[ELRS4_CRSF_MAX_FRAME], len;
        assert(elrs4_process_dl_packet_nonce(&state,p,nonce,frame,&len));
        handset_reply(p,frame,len);
        assert(sensor_count==(i==3) && stats_count==(i>=2));
    }
}

int main(void) {
    test_fragment_priority();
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
