// SPDX-License-Identifier: GPL-3.0-or-later
#include "telemetry.h"
#include "telemetry_filter.h"
#include "handset.h"
#include "lora_track.h"
#include "elrs4_ota.h"
#include <stdatomic.h>
#include "esp_sdr/esp_sdr.h"
#include "sdr_os.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

// The RX starts its reply about 200 us after the preceding 3328 us uplink,
// i.e. 472 us before our slot. The two alignment symbols are at +966 us.
// Retain 1.6 ms from +750 us: both aligners and >= 11 data symbols, plus
// about 1.65 ms left for filtering and preparing the next uplink.
// Measured profile filter maxima were ~0.82 ms scalar and ~0.14 ms S3 SIMD.
enum { START_US = 750, SPAN_US = 1600, RATE = 16, COUNT = SPAN_US * RATE,
       REPLIES = 4*HOPS / TLM_DENOM };
_Alignas(16) static iq16_t iq[COUNT/CHANNEL_DECIMATION];
static SemaphoreHandle_t ready, idle;
static link_t link_copy;
static unsigned size, peak, slot, captures, good, stats, largest, filter_max;
static uint8_t last[8];
static int timing;
#if BENCH_SOAK
// One hex digit per window. 0 is a miss. 1..9 name the successful
// alignment on the normal grid. The extra earlier look is diagnostic
// only: never advance the ACK, stats or CRSF state on this evidence.
static char attempts[64*REPLIES];
#endif
static elrs4_tx_state_t dl;
static atomic_bool ack;
static uint8_t received[ELRS4_CRSF_MAX_FRAME], received_len;

bool telemetry_ack(void) { return ack; }

static void decode(void *arg) {
    for (;;) {
        xSemaphoreTake(ready,portMAX_DELAY);
        // Initial grid centered on the ELRS reply delay. Half-symbol steps
        // cover two symbols of launch and oscillator uncertainty either way.
        static const int offsets[] = {0,-39,39,-78,78,-117,117,-156,156};
        for (unsigned i = 0; i < sizeof(offsets)/sizeof(*offsets); ++i) {
            lora_frame_t f;
            int32_t start = (offsets[i]-472-START_US)*2*LORA_TIME_ONE;
            if (!lora_receive(iq,size,peak,&start,&f) || f.failed ||
                !valid_downlink(&link_copy,slot,f.data)) continue;
            uint8_t frame[ELRS4_CRSF_MAX_FRAME], len;
            if (!elrs4_process_dl_packet_nonce(&dl,f.data,slot,frame,&len)) continue;
            ack = dl.dl_rx.telemetry_confirm;
            if (len) {
                memcpy(received,frame,len);
                received_len = len;
            }
            handset_reply(f.data,frame,len);
#if BENCH_SOAK
            attempts[captures-1]='1'+i;
#endif
            ++good;
            if ((f.data[0]&3)==0) {
                ++stats;
                memcpy(last,f.data,8);
            }
            timing = start/(2*LORA_TIME_ONE) + START_US;
            break;
        }
#if BENCH_SOAK
        if (attempts[captures-1]=='0') {
            // At -667 us the two reference symbols start at +771 us.
            // One further half-symbol would precede our +750 us capture.
            int32_t start = (-195-472-START_US)*2*LORA_TIME_ONE;
            lora_frame_t f;
            if (lora_receive(iq,size,peak,&start,&f) && !f.failed &&
                valid_downlink(&link_copy,slot,f.data)) attempts[captures-1]='a';
        }
#endif
        xSemaphoreGive(idle);
    }
}

void telemetry_init(void) {
    ready = xSemaphoreCreateBinary();
    idle = xSemaphoreCreateBinary();
    assert(ready && idle);
    xSemaphoreGive(idle);
    BaseType_t ok = xTaskCreatePinnedToCore(decode,"tlm",4096,NULL,4,NULL,0);
    assert(ok==pdPASS);
}

void telemetry_begin(const link_t *link) {
    lora_track_init();
    link_copy = *link;
    captures = good = stats = largest = filter_max = 0;
    timing = 0;
#if BENCH_SOAK
    memset(attempts,'0',sizeof attempts);
#endif
    received_len = 0;
    ack = false;
    uint8_t uid[6] = {0};
    memcpy(uid+2,link->uid,4);
    elrs4_tx_init(&dl,uid,ELRS4_TLM_1_16);
    memset(last,0,8);
}

int telemetry_capture(uint32_t n, uint32_t target) {
#if BENCH_SOAK
    if (captures>=sizeof attempts) return -ENOSPC;
#endif
    if (!xSemaphoreTake(idle,0)) return -EBUSY;
    int r = esp_sdr_set_freq(2396 + channel(&link_copy,n));
    if (r) goto error;
    struct esp_sdr_rx_span span;
    uint64_t t = sdr_cycles64();
    int32_t wait = (int32_t)(target + START_US*240 - (uint32_t)t);
    if (wait <= 0) { r = -ETIME; goto error; }
    r = esp_sdr_rx_capture_span_at(ESP_SDR_RATE_16MSPS,COUNT,t+wait,SLOT_US,NULL,NULL,&span);
    if (r) goto error;
    unsigned begin = sdr_cycles32();
    // At +4 MHz IF each input rotates by 90 degrees. Mix down with
    // four taps per output, dropping alternate groups to reach 2 MS/s.
    // Avoid a copy across the DMA seams and keep only tap A in a short group.
    unsigned out_size = 0, out_peak = 0, skip = 0;
    bool invert_im = !(link_copy.uid[3]&1);
    for (unsigned i=0; i<span.segs; ++i) {
        telemetry_decimate_seg(span.seg[i].words, span.seg[i].count, &skip,
                               iq, &out_size, COUNT/CHANNEL_DECIMATION,
                               &out_peak, invert_im);
    }
    size = out_size;
    peak = out_peak;
    unsigned elapsed = sdr_cycles32()-begin;
    if (elapsed > filter_max) filter_max = elapsed;
    if (peak > largest) largest = peak;
    slot = n;
    ++captures;
    xSemaphoreGive(ready);
    return 0;
error:
    xSemaphoreGive(idle);
    return r;
}

void telemetry_report(void) {
    xSemaphoreTake(idle,portMAX_DELAY);
    printf("TLM captures=%u valid=%u stats=%u peak=%u filter_cycles=%u start_us=%d",
           captures,good,stats,largest,filter_max,timing);
    if (stats) printf(" rssi=-%u lq=%u snr_q4=%d",last[2]&127,last[4]&127,(int8_t)last[5]);
    printf(" crsf=%lu",dl.rx_crsf_frames);
    if (received_len) {
        printf(" last=");
        for (int i=0; i<received_len; ++i) printf("%02x",received[i]);
    }
    puts("");
#if BENCH_SOAK
    for (unsigned i=0;i<captures;i+=REPLIES) {
        unsigned n=captures-i;
        printf("GRID %u %.*s\n",i,(int)(n<REPLIES?n:REPLIES),attempts+i);
    }
#endif
    xSemaphoreGive(idle);
}

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
// Exercise the exact compiled kernel on the S3, including both IQ polarities,
// every word alignment and every seam across eight vector batches.
// Synthetic input only. The console owns iq until a burst starts.
void telemetry_check(void) {
    enum { N = 8*32 };
    _Alignas(16) uint32_t samples[N+4];
    uint32_t seed=0x12345679;
    unsigned cases=0, checked=0;
    for (unsigned invert=0; invert<=1; ++invert) {
        for (unsigned offset=0; offset<4; ++offset) {
            uint32_t *p=samples+offset;
            for (unsigned seam=0; seam<=N; ++seam) {
                for (unsigned i=0; i<N; ++i) {
                    seed^=seed<<13; seed^=seed>>17; seed^=seed<<5;
                    p[i]=seed;
                }
                unsigned used=0, pk=0, skip=0, expected=0;
                telemetry_decimate_seg(p,seam,&skip,iq,&used,N/8,&pk,invert);
                telemetry_decimate_seg(p+seam,N-seam,&skip,iq,&used,N/8,&pk,invert);
                for (unsigned i=0; i<N; i+=8) {
                    // Original scalar mixer with a-only tails at DMA seams.
                    bool short_group = i<seam && seam-i<4;
                    uint32_t a=p[i], b=short_group?0:p[i+1];
                    uint32_t c=short_group?0:p[i+2], d=short_group?0:p[i+3];
                    int re=esp_sdr_rx_i(a)+esp_sdr_rx_q(b)-esp_sdr_rx_i(c)-esp_sdr_rx_q(d);
                    int im=esp_sdr_rx_q(a)-esp_sdr_rx_i(b)-esp_sdr_rx_q(c)+esp_sdr_rx_i(d);
                    if (invert) im=-im;
                    if ((unsigned)abs(re)>expected) expected=abs(re);
                    if ((unsigned)abs(im)>expected) expected=abs(im);
                    if (used!=N/8 || iq[i/8].re!=re || iq[i/8].im!=im) {
                        printf("MIXFAIL inv=%u offset=%u seam=%u i=%u n=%u got=%d,%d want=%d,%d\n",
                               invert,offset,seam,i,used,iq[i/8].re,iq[i/8].im,re,im);
                        return;
                    }
                    ++checked;
                }
                if (pk!=expected) {
                    printf("MIXFAIL case=%u peak=%u want=%u\n",cases,pk,expected);
                    return;
                }
                ++cases;
            }
        }
    }
    printf("MIXOK cases=%u outputs=%u pie=%u\n",cases,checked,TELEMETRY_FILTER_USE_PIE);
}
#endif
