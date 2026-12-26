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

// Only ten startup RC slots may change. The Wide rotation must continue
// updating every auxiliary even though these syncs replace some CH11 slots.
static void test_early_sync(void) {
    rc_t rc = {0};
    for (unsigned version=3; version<=4; ++version) {
        for (unsigned tlm=0; tlm<=1; ++tlm) {
            link_t normal;
            link_init(&normal,(const uint8_t[]){0x12,0x34,0x56,0x79},version);
            assert(!normal.early_sync);
            normal.telemetry=tlm;
            link_t early=normal;
            early.early_sync=true;
            unsigned extra=0, aux[7]={0}, previous=0;
            for (unsigned slot=1;slot<=2*HOPS*4;++slot) {
                uint8_t a[8],b[8];
                packet(&normal,slot,&rc,a);
                packet(&early,slot,&rc,b);
                if (version!=4 || !tlm || slot!=5+32*extra || extra>=10) {
                    assert(memcmp(a,b,8)==0);
                } else {
                    assert((a[0]&3)==0 && (b[0]&3)==2 && b[1]==slot/4 && b[2]==(uint8_t)slot);
                    ++extra;
                }
                if ((tlm && slot%16==0) || (b[0]&3)!=0) continue;
                // At most a reply + the normal sync back to back.
                assert(slot-previous<=3);
                previous=slot;
                unsigned index=(slot+((slot>>3)&1))&7;
                if (index<7) {
                    // There is at least one of each Wide switch in each
                    // telemetry period, even when the extra sync takes CH11.
                    assert(slot-aux[index]<=16);
                    aux[index]=slot;
                }
            }
            assert(extra==(version==4 && tlm ? 10 : 0));
            for (unsigned i=0;i<7;i++) assert(2*HOPS*4-aux[i]<=16);
        }
    }
}

// A block contains one visit per channel. Exhaust every slot including
// the following sequence to catch unintended repeats and Wide starvation.
static void test_band_sync(void) {
    rc_t rc = {0};
    for (unsigned v=3; v<=4; ++v) for (unsigned t=0; t<=1; ++t) {
        link_t normal;
        link_init(&normal,(const uint8_t[]){0x12,0x34,0x56,0x79},v);
        normal.telemetry=t;
        link_t band=normal;
        band.band_sync=true;
        unsigned changes=0, previous=0, aux[7]={0};
        for (unsigned n=1; n<=2*HOPS*4; ++n) {
            uint8_t a[8],b[8];
            packet(&normal,n,&rc,a);
            packet(&band,n,&rc,b);
            int khz=1000*(channel(&normal,n)-40)+400;
            if (v==4 && t && n<960 && n%4==2 && n%16!=14 && (n/4)%80 && khz>-7450 && khz<7450) {
                assert((a[0]&3)==0 && (b[0]&3)==2 && b[1]==n/4 && b[2]==(uint8_t)n);
                ++changes;
            } else assert(!memcmp(a,b,8));
            if ((t && n%16==0) || (b[0]&3)!=0) continue;
            assert(n-previous<=3);
            previous=n;
            unsigned index=(n+((n>>3)&1))&7;
            if (index<7) {
                assert(n-aux[index]<=16);
                aux[index]=n;
            }
        }
        assert(changes==(v==4 && t ? 30 : 0));
    }
}

int main(void) {
    test_early_sync();
    test_band_sync();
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
