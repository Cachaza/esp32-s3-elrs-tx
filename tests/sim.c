// SPDX-License-Identifier: GPL-3.0-or-later
#include "link.h"
#include "wave.h"
#include "lora_rx.h"
#include "elrs_link.h"
#include <assert.h>
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

static wave_t wave;
static uint32_t samples[BANKS*STRIDE];
enum { PAD = 400, COUNT = FRAME/20 + PAD*2 };
static int8_t iq[2*COUNT];
static double noise(void) {
    return sqrt(-2*log(1-drand48()))*cos(6.28318530718*drand48());
}
static int8_t adc(double v) {
    return lround(fmax(-127, fmin(127, v)));
}
static int unpack(unsigned v) { return (int)((v&1023)^512)-512; }

static bool receive(void *scratch, const uint8_t expected[8], bool positive, double cfo, double sigma) {
    // Integrate over 20 DAC samples per 2 MS/s input. Normalize polarity as
    // a receiver configured for this binding UID would. Apply CFO and AWGN.
    for (int n = 0; n < COUNT; ++n) {
        double i = 0, q = 0;
        if (n >= PAD && n < COUNT-PAD) {
            for (int j = 0; j < 20; ++j) {
                uint32_t word = samples[20*(n-PAD)+j];
                i += unpack(word);
                q += unpack(word >> 10);
            }
        }
        i /= 100;
        q /= positive ? 100 : -100;
        double a = 6.28318530718*cfo*n/2e6;
        iq[2*n] = adc(i*cos(a)-q*sin(a)+sigma*noise());
        iq[2*n+1] = adc(-q*cos(a)-i*sin(a)+sigma*noise());
    }
    lora_packet_t result[4];
    unsigned count = lora_rx_decode(iq, COUNT, 6, result, 4, scratch);
    for (unsigned i = 0; i < count; ++i)
        if (!result[i].failed && !memcmp(expected, result[i].data, 8)) return true;
    return false;
}

int main(void) {
    void *scratch = malloc(lora_rx_scratch(6));
    assert(scratch);
    srand48(42);
    unsigned total = 0;
    for (int polarity = 0; polarity < 2; ++polarity) {
        uint8_t uid[] = {0x12,0x34,0x56,0x78+polarity}, reference[HOPS];
        link_t link;
        link_init(&link, uid, 3);
        elrs_hop_sequence(uid, reference);
        assert(!memcmp(reference, link.hop, HOPS));
        wave_init(&wave, polarity);
        unsigned ok[3] = {0}, trials = 0;
        for (unsigned slot = 1; slot <= 4*HOPS; ++slot) {
            rc_t rc;
            for (int j = 0; j < CHANNELS; ++j) rc.ch[j] = drand48()*2048;
            uint8_t d[8];
            packet(&link, slot, &rc, d);
            bool sync = slot%320 == 1;
            assert(elrs_check(d, uid, 4) == (sync ? 0 : (int)(1+slot%4)));
            if (sync) {
                assert((d[0]&3)==2 && d[1]==slot/4 && d[2]==(uint8_t)slot && d[3]==0x60);
                assert(!memcmp(d+4, uid+1, 3));
            } else {
                assert((d[0]&3)==0);
                uint16_t pulse[12] = {0};
                elrs_channels(d, slot, 1, false, pulse);
                for (int j = 0; j < 4; ++j) {
                    double v = fmin(1811,fmax(172,rc.ch[j]));
                    assert(fabs(pulse[j] - (988 + (v-172)*1024/1639)) < 1.5);
                }
                assert((pulse[4] > 1500) == (rc.ch[4] > 992));
                unsigned turn = (slot + ((slot >> 3)&1)) & 7;
                if (turn < 7) {
                    double v = fmin(1792,fmax(191,rc.ch[5+turn]));
                    assert(fabs(pulse[5+turn] - (988 + (v-172)*1024/1639)) < 10);
                }
            }
            wave_packet(&wave, d);
            assert(wave.end[SEGMENTS-1] == FRAME);
            for (int b = 0; b < BANKS; ++b) wave_bank(&wave, b, samples + b*STRIDE);
            assert(receive(scratch,d,polarity,0,0));
            ++total;
            if (slot%4 == 1) {
                ++trials;
                double offset = drand48()*80000 - 40000;
                for (int j = 0; j < 3; ++j)
                    ok[j] += receive(scratch,d,polarity,offset,10*(1<<j));
            }
        }
        printf("UID parity %d, CFO uniform +/-40 kHz, ADC noise sigma 10/20/40: %u/%u/%u of %u\n",
               polarity, ok[0],ok[1],ok[2],trials);
    }
    printf("ChiplessLRS blind decode + CRC + hop and field checks: %u/%u clean\n",total,total);
    free(scratch);
}
