// Cross-check with a2chub's OTA4 encoder and villimikko's SX128x symbol encoder.
#include "link.h"
#include "wave.h"
#include "elrs4_ota.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#define ELRS_SLOW_HOST
#include "elrs_wave.h"

int main(void) {
    wave_t w;
    elrs4_tx_state_t ref;
    uint8_t uid[] = {0,0,0x12,0x34,0x56,0x78};
    link_t l;
    unsigned tested = 0;
    for (unsigned p = 0; p < 2; ++p) {
        uid[5] = 0x78 + p;
        elrs4_tx_init(&ref,uid,ELRS4_TLM_OFF);
        link_init(&l,uid+2,4);
        assert(!memcmp(ref.fhss_seq,l.hop,HOPS));
        wave_init(&w,p);
        for (unsigned n = 1; n <= 4*HOPS; ++n) {
            rc_t rc;
            for (int i = 0; i < CHANNELS; ++i) rc.ch[i] = rand() % 2048;
            uint8_t got[8], want[8];
            packet(&l,n,&rc,got);
            ref.ota_nonce = n;
            ref.fhss_ptr = n / 4 % HOPS;
            if (n%320 == 1) {
                elrs4_build_sync_packet(&ref,want);
                want[0] = 2;
                want[3] = 27; // change FLRC F1000 to SX128x LoRa 250 Hz
            } else {
                elrs4_build_rc_packet(&ref,rc.ch,rc.ch[4]>992,want);
                want[0] = 0;
                // The C5 demo scales auxiliary switches differently. Use
                // ExpressLRS's CRSF_to_N(64) from src/include/crsf_protocol.h.
                unsigned k = ((n&7)+((n>>3)&1))%8;
                if (k < 7) {
                    unsigned v = rc.ch[k+5];
                    want[6] = (want[6]&128) | (v<=191 ? 0 : v>=1792 ? 63 : (v-191)*64/1602);
                }
            }
            unsigned crc = elrs4_ota4_crc14(want,ref.crc_init ^ (want[0]==2 ? 0 : ref.ota_nonce));
            want[0] |= (crc >> 8) << 2;
            want[7] = crc;
            assert(!memcmp(got,want,8));
            wave_packet(&w,got);
            int16_t codes[WAVE_CODES];
            assert(wave_codes(got,8,6,8,14,codes)==SEGMENTS);
            for (int i = 0; i < SEGMENTS; ++i) {
                if (codes[i] < 0) assert(w.source[i]==w.down);
                else assert(w.source[i]==w.chirp+(codes[i]*640+6)/13);
            }
            ++tested;
        }
    }
    printf("v4 hop, OTA, CRC and all 43 waveform segments: %u packets matched\n",tested);
}
