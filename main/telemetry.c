// SPDX-License-Identifier: GPL-3.0-or-later
#include "telemetry.h"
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
enum { START_US = 750, SPAN_US = 1600, RATE = 16, COUNT = SPAN_US * RATE,
       REPLIES = 4*HOPS / TLM_DENOM };
static iq16_t iq[COUNT/CHANNEL_DECIMATION];
static SemaphoreHandle_t ready, idle;
static link_t link_copy;
static unsigned size, peak, slot, captures, good, stats, largest, filter_max;
static uint8_t last[8];
static int timing;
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
                handset_data(frame,len);
            }
            ++good;
            if ((f.data[0]&3)==0) {
                ++stats;
                // LINKSTATS can also finish a sensor fragment. There is only
                // one pending UART reply, so keep the completed sensor frame.
                if (!len) handset_stats(f.data);
                memcpy(last,f.data,8);
            }
            timing = start/(2*LORA_TIME_ONE) + START_US;
            break;
        }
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
    received_len = 0;
    ack = false;
    uint8_t uid[6] = {0};
    memcpy(uid+2,link->uid,4);
    elrs4_tx_init(&dl,uid,ELRS4_TLM_1_16);
    memset(last,0,8);
}

int telemetry_capture(uint32_t n, uint32_t target) {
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
    // Avoid a copy across the DMA seams and skip any incomplete group.
    size = 0;
    peak = 0;
    unsigned skip = 0;
    for (unsigned i=0; i<span.segs; ++i) {
        const uint32_t *p = span.seg[i].words;
        unsigned len = span.seg[i].count;
        unsigned at = skip;
        for (; at < len && size < COUNT/8; at += 8) {
            uint32_t a = p[at], b = 0, c = 0, d = 0;
            if (at+3 < len) { b = p[at+1]; c = p[at+2]; d = p[at+3]; }
            int re = esp_sdr_rx_i(a)+esp_sdr_rx_q(b)-esp_sdr_rx_i(c)-esp_sdr_rx_q(d);
            int im = esp_sdr_rx_q(a)-esp_sdr_rx_i(b)-esp_sdr_rx_q(c)+esp_sdr_rx_i(d);
            if (!(link_copy.uid[3]&1)) im = -im;
            iq[size++] = (iq16_t){re,im};
            if ((unsigned)abs(re) > peak) peak = abs(re);
            if ((unsigned)abs(im) > peak) peak = abs(im);
        }
        skip = at-len;
    }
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
    xSemaphoreGive(idle);
}
