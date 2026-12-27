// SPDX-License-Identifier: GPL-3.0-or-later
#include "link.h"
#include "wave.h"
#include "handset.h"
#include "esp_cpu.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>

#if BENCH_RF
#include "esp_sdr/esp_sdr.h"
#include "telemetry.h"
// NoModem private driver state. Only the pinned bench task owns the radio.
extern int32_t esp_sdr_fofs_khz;
extern bool esp_sdr_turn_retune;
_Static_assert(SEAM * 6 == ESP_SDR_SEAM_CYCLES && WORDS <= ESP_SDR_SAMPLES_MAX, "Check DAC timings");
#else
// Match the three 64 KiB banks in the RF build without linking a radio driver.
#include "heap_memory_layout.h"
SOC_RESERVE_MEMORY_REGION(0x3fcb0000, 0x3fce0000, dry_banks);
#endif
enum { CPU = CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, CYCLES_PER_SAMPLE = CPU / 40,
       BANK_CYCLES = STRIDE * CYCLES_PER_SAMPLE, SLOTS = 4 * HOPS,
       // The stream re-arms 20 us before its trigger, masks 10 us early,
       // and reserves one more us for returning from the callback.
       DEADLINE = BANK_CYCLES - 31 * CPU };
_Static_assert(CPU == 240, "NoModem timing requires a 240 MHz CPU");
static wave_t wave;
static link_t link_state;
static uint32_t *banks[3];
static uint32_t worst, misses, fills, completed;
static inline uint32_t now(void) { return esp_cpu_get_cycle_count(); }

#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS || (BENCH_MODULE && BENCH_RF)
#include "hal/temperature_sensor_ll.h"
extern int16_t phy_get_tsens_value(void);
#endif
#if BENCH_MODULE
#include "module.h"
#include "esp_system.h"
#if !CONFIG_ESP_TASK_WDT_PANIC || !CONFIG_ESP_TASK_WDT_CHECK_IDLE_TASK_CPU1 || CONFIG_ESP_TASK_WDT_TIMEOUT_S != 5
#error "Module requires the 5 s panic watchdog on idle 1"
#endif
_Static_assert(configTICK_RATE_HZ==1000, "module requires 1 ms ticks");
static int64_t session_since, last_age;
static unsigned periods, windows, max_age, low, high, min_yield;
static bool restarted;
static int temp10;
static uint8_t witness[8];
#if MODULE_CHECK && BENCH_RF
// The generator and the radio start on independent clocks. Preserve actual
// CH1 and ACK choices plus a digest of every byte handed to wave_packet.
static uint16_t axis[MODULE_PERIOD/16], confirms[MODULE_PERIOD/16];
static uint32_t tx_digest=2166136261u;
static void record_input(unsigned slot, const uint8_t d[8]) {
    unsigned i=(slot-1)/16;
    uint16_t mask=1u<<((slot-1)%16);
    if (!(d[0]&3)) {
        if (d[1]==255) axis[i]|=mask;
        if (d[6]&64) confirms[i]|=mask;
    }
    for (unsigned j=0;j<8;++j) tx_digest=(tx_digest^d[j])*16777619u;
}
#endif
static int module_check(void) {
    // Same 60 C bench trip and 3.84 s sampling period as the soak image.
#if BENCH_RF
    temp10=10*phy_get_tsens_value()-temperature_sensor_ll_load_calib_param();
    if (temp10>=600) return -EOVERFLOW;
#endif
    return 0;
}
static bool cancelled(void) {
    int c=getchar();
    clearerr(stdin);
    return c!=EOF;
}
#endif
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#if BENCH_SOAK
#include "soak.h"
enum { MAX_SLOTS = SLOTS };
#elif BENCH_ENDURANCE
// 256 nonce slots and 960 frequency slots first repeat together after 3840.
enum { MAX_SLOTS = SLOTS*4 };
// One checksum and the actual ACK bits per 15 uplinks. A complete raw copy
// (28,800 bytes) would overlap the radio banks on the current SRAM layout.
static uint32_t tx_hash[MAX_SLOTS/16];
static uint16_t tx_ack[MAX_SLOTS/16];
static void observe_packet(unsigned slot, const uint8_t d[8]) {
    const unsigned i = (slot-1)/16, bit = (slot-1)%16;
    uint32_t h = bit ? tx_hash[i] : 2166136261u;
    for (unsigned j=0; j<8; ++j) h = (h ^ d[j]) * 16777619u;
    tx_hash[i] = h;
    if (!bit) tx_ack[i] = 0;
    if ((d[0]&3)==0 && (d[6]&64)) tx_ack[i] |= 1u<<bit;
}
#else
enum { MAX_SLOTS = SLOTS };
#endif
static uint16_t age_us[MAX_SLOTS];
static uint32_t idle_time(unsigned core) {
    TaskStatus_t status;
    vTaskGetInfo(xTaskGetIdleTaskHandleForCore(core),&status,pdFALSE,eInvalid);
    return status.ulRunTimeCounter;
}
static void profile(uint32_t begin, uint32_t idle0, uint32_t idle1, bool tx, bool fixture, unsigned slots) {
    uint32_t elapsed = esp_timer_get_time() - begin;
    uint32_t a = idle_time(0)-idle0, b = idle_time(1)-idle1;
    printf("PROFILE us=%lu idle0=%lu idle1=%lu heap=%u minheap=%u stack=%u",
           (unsigned long)elapsed,(unsigned long)a,(unsigned long)b,
           (unsigned)esp_get_free_heap_size(),(unsigned)esp_get_minimum_free_heap_size(),
           (unsigned)uxTaskGetStackHighWaterMark(NULL));
    // A failed radio setup can return before the PHY powers TSENS.
    if (tx && completed) printf(" temp10=%d",10*phy_get_tsens_value()-temperature_sensor_ll_load_calib_param());
    puts("");
    if (fixture && tx) {
        // 16 slots per line, one telemetry period. Zero marks an unused slot.
        for (int i=0; i<slots; i+=16) {
            printf("AGE %d ",i+1);
            for (int j=0; j<16; j++) printf("%04x",age_us[i+j]);
            puts("");
        }
    }
}
#endif

static void fill(unsigned k) {
    uint32_t begin = now();
    wave_bank(&wave, k, banks[k%3]);
    uint32_t duration = now() - begin;
    if (duration > worst) worst = duration;
    ++fills;
    if (duration >= DEADLINE) ++misses;
}

#if BENCH_RF
static enum esp_sdr_tx_slot next_bank(void *arg, uint32_t k, uint32_t deadline) {
    if (k + 1 == BANKS || misses) return ESP_SDR_TX_SLOT_STOP;
    fill(k + 1);
    if ((int32_t)(deadline - now()) <= 0) ++misses;
    return misses ? ESP_SDR_TX_SLOT_STOP : ESP_SDR_TX_SLOT_PLAY;
}

// NoModem phy10_ul uses this faster settle for cached uplink retunes.
enum { TX_SETTLE_US = 125 };
static int rx_gain = 63;
static int32_t min_lead, min_rx_spare;
static unsigned setup_max, close_max;
static int prepare_radio(void) {
    min_lead = min_rx_spare = INT32_MAX;
    setup_max = close_max = 0;
    int r = esp_sdr_init();
    if (r) return r;
    if (link_state.telemetry) {
        r = esp_sdr_rx_set_gain(rx_gain);
        if (r) return r;
    }
    esp_sdr_fofs_khz = 400;
    esp_sdr_fastlock_reset();
    esp_sdr_fastlock_enable(1);
    for (unsigned mhz = 2396; mhz < 2480; ++mhz) {
        r = esp_sdr_set_freq(mhz);
        if (r) return r;
    }
    // Returning to idle RX needs no retune. No receive samples are consumed.
    esp_sdr_fastlock_set_settle(TX_SETTLE_US);
    esp_sdr_turn_retune = false;
    return esp_sdr_tx_set_gain(0);
}

static int fire(uint32_t target) {
    const size_t counts[] = {WORDS, WORDS, WORDS};
    struct esp_sdr_tx_stream_stats stats;

    int32_t lead = (int32_t)(target - now());
    if (lead < min_lead) min_lead = lead;
    int r = esp_sdr_tx_fire_stream(counts, target, next_bank, NULL, &stats);
    uint32_t t = now();
    esp_sdr_fastlock_set_settle(0);
    esp_sdr_tx_loop_end();
    esp_sdr_fastlock_set_settle(TX_SETTLE_US);
    unsigned close = now()-t;
    if (close > close_max) close_max = close;
    if (r) return r;
    return stats.played == BANKS && !stats.late && !stats.skipped ? 0 : -ETIME;
}
#endif

static int run(bool transmit, bool live, bool fixture, fixture_mode_t mode, unsigned slots) {
    worst = misses = fills = completed = 0;
    for (unsigned i = 0; i < 3; ++i) {
#if BENCH_RF
        size_t capacity;
        banks[i] = esp_sdr_tx_loop_buf(i, &capacity);
        if (!banks[i] || capacity < WORDS) return -ENOSPC;
#else
        banks[i] = (uint32_t *)(0x3fcd0000u - i*0x10000u);
#endif
    }
    wave_init(&wave, link_state.uid[3] & 1);
#if BENCH_RF
    if (transmit) {
        int r = prepare_radio();
        if (r) return r;
#if BENCH_MODULE
        if ((r=module_check())) return r;
        handset_return(MODULE_RETURN);
#endif
#if BENCH_ENDURANCE
        // The PHY powers TSENS. Reading it earlier hangs on a cold boot.
        if (mode == FIX_CYCLE) {
            int temp10 = 10*phy_get_tsens_value()-temperature_sensor_ll_load_calib_param();
            printf("PREFLIGHT temp10=%d\n",temp10);
#if BENCH_SOAK
            soak_init(temp10);
#endif
            if (temp10 >= 600) return -EOVERFLOW;
        }
#endif
    }
#endif
    if (fixture) fixture_start(mode, slots);
    input_t in = {0};
    for (int i = 0; i < CHANNELS; ++i) in.rc.ch[i] = 992;
#if BENCH_MODULE
    // At least one full idle tick even on an immediate reconnect. Start close
    // to the next tick boundary for the periodic one-tick telemetry yield.
    vTaskDelay(2);
    if (cancelled()) return -ECANCELED;
#endif
    // Use the same setup window on the first frame as between frames.
    uint32_t target = now() + SLOT_US * CPU - BANKS * BANK_CYCLES;
#if BENCH_MODULE
    for (unsigned slot = 1; ; slot=module_next(slot), target += SLOT_US * CPU) {
#else
    for (unsigned slot = 1; slot <= slots; ++slot, target += SLOT_US * CPU) {
#endif
        if (live) {
            bool fresh=handset_fresh(&in);
#if BENCH_MODULE
            last_age=esp_timer_get_time()-in.at;
            restarted=in.since!=session_since;
            if (restarted || last_age>STALE_US) return -ENODATA;
#if MODULE_CHECK && BENCH_RF
            if (periods) return -ETIMEDOUT;
#endif
            if (fresh && last_age>max_age) max_age=last_age;
#endif
            if (!fresh) {
#if !BENCH_RF
                if (fixture && in.at)
                    printf("CUTOFF age_us=%lld slot=%u\n",esp_timer_get_time()-in.at,slot);
#endif
                return -ENODATA;
            }
        } else {
            // Alternating endpoints on CH1, once per 80-channel block.
            in.rc.ch[0] = ((slot-1) / 320) & 1 ? 1811 : 172;
        }
        in.rc.ch[2] = in.rc.ch[4] = 172; // no throttle or arm in this fixture
#if BENCH_MODULE
        if (slot%MODULE_REPLY_SLOT==0) {
            if (cancelled()) return -ECANCELED;
            if (slot%SLOTS==0) {
                uint32_t t=now();
                vTaskDelay(1);
                uint32_t elapsed=now()-t;
                if (elapsed<min_yield) min_yield=elapsed;
            }
            if (slot==MODULE_PERIOD) ++periods;
            ++windows;
#if !BENCH_RF
            while ((int32_t)(target+BANKS*BANK_CYCLES-now())>0) {}
            continue;
#endif
        }
#endif
#if BENCH_RF
        if (link_state.telemetry) link_state.ack = telemetry_ack();
        if (link_state.telemetry && slot % TLM_DENOM == 0) {
#if BENCH_SOAK
            // Yield once per hop sequence. After the preceding uplink the
            // 750 us capture offset leaves ~1.35 ms before the ADC trigger.
            if (mode==FIX_CYCLE && slot%SLOTS==0) vTaskDelay(1);
#endif
            int r = telemetry_capture(slot,target);
            if (r) return r;
#if BENCH_MODULE
            if (slot%SLOTS==0 && (r=module_check())) return r;
#endif
            // Give the decoder the saved mixer time before preparing TX.
            // Resume at the nominal end of nine banks. An ordinary uplink
            // also has a radio close step that a listening slot skips.
#if BENCH_ENDURANCE
#if BENCH_SOAK
            if (mode==FIX_CYCLE && (r=supervise(slot))) return r;
#else
            // A host cancellation (or any queued byte) ends this fixture
            // at the next reply window, at most 16 slots apart.
            if (mode==FIX_CYCLE) {
                if (getchar()!=EOF) return -ECANCELED;
                clearerr(stdin);
            }
            // Check in a listening slot every 3.84 s, including the end.
            if (mode==FIX_CYCLE && slot%SLOTS==0 &&
                10*phy_get_tsens_value()-temperature_sensor_ll_load_calib_param() >= 600)
                return -EOVERFLOW;
#endif
#endif
            if (!slots || slot < slots) {
                uint32_t resume = target + BANKS * BANK_CYCLES;
                int32_t spare = (int32_t)(resume - now());
                if (spare < min_rx_spare) min_rx_spare = spare;
                while ((int32_t)(resume - now()) > 0) {}
            }
            continue;
        }
#endif
        uint8_t d[8];
        packet(&link_state, slot, &in.rc, d);
#if BENCH_MODULE
        if (!module_packet_ok(slot,d)) return -EBADMSG;
        if (slot==2908) memcpy(witness,d,sizeof witness);
#if MODULE_CHECK && BENCH_RF
        record_input(slot,d);
#endif
        if (!(d[0]&3)) {
            low+=in.rc.ch[0]==172;
            high+=in.rc.ch[0]==1811;
        }
#endif
#if BENCH_ENDURANCE
        if (mode==FIX_CYCLE) observe_packet(slot,d);
#endif
        wave_packet(&wave, d);
#if BENCH_RF
        if (transmit) {
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
            if (fixture) {
                int64_t age = esp_timer_get_time()-in.at;
                age += (int32_t)(target-now())/CPU;
                if (age <= 0 || age > UINT16_MAX) return -ETIME;
                if (slot<=MAX_SLOTS) age_us[slot-1] = age;
            }
#endif
            // End of the previous stream returned all three banks to the CPU.
            // Prepare before starting the RF front end to shorten carrier time.
            fill(0);
            if (misses) return -ETIME;
            unsigned mhz = 2400 + channel(&link_state, slot);
            uint32_t t = now();
            int r = esp_sdr_tx_loop_begin_on(ESP_SDR_RATE_40MSPS, mhz);
            if (r) return r;
            unsigned setup = now()-t;
            if (setup > setup_max) setup_max = setup;
            r = fire(target);
            if (r) return r;
        } else
#endif
        {
            fill(0);
            // Reserve the measured setup+close maxima (66260+11374 cycles)
            // and the 10 us driver arming lead from fixture2.
            if ((int32_t)(target-now()) < 66260+11374+10*CPU) ++misses;
            for (unsigned k = 1; k < BANKS; ++k) {
                uint32_t at = target + (k-1)*BANK_CYCLES;
                while ((int32_t)(at-now()) > 0) {}
                fill(k);
                if ((int32_t)(now() - at) >= DEADLINE) ++misses;
            }
            while ((int32_t)(target + BANKS*BANK_CYCLES - now()) > 0) {}
#if BENCH_MODULE
            if (misses) return -ETIME;
#endif
        }
        ++completed;
    }
    return misses ? -ETIME : 0;
}

#if !BENCH_MODULE
static bool hex(const char *s, uint8_t *out, unsigned n) {
    if (strlen(s) != 2*n) return false;
    for (unsigned i = 0; i < 2*n; ++i) {
        int c = s[i];
        if (c >= '0' && c <= '9') c -= '0';
        else if (c >= 'a' && c <= 'f') c -= 'a'-10;
        else return false;
        if (!(i&1)) out[i/2] = c << 4;
        else out[i/2] |= c;
    }
    return true;
}

static void command(char *s) {
    uint8_t uid[4], bytes[RC_MAX];
    input_t in;
    if (!strcmp(s,"STATUS")) {
        bool have = handset_fresh(&in);
        printf("STATUS rf_build=%d uart=%s", BENCH_RF,
               have ? "fresh" : "stale");
        if (have) for (int i = 0; i < CHANNELS; ++i) printf(" %u", in.rc.ch[i]);
        puts("");
    } else if (!strcmp(s,"BUILD")) {
        const uint8_t *hash = esp_app_get_description()->app_elf_sha256;
        printf("BUILD elf=");
        for (int i=0; i<32; ++i) printf("%02x",hash[i]);
#if BENCH_RF
        printf(" rxgain=%d",rx_gain);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        printf(" pattern=late");
#if BENCH_SOAK
        printf(" soak=%u grid=1",SOAK_MAX);
#elif BENCH_ENDURANCE
        printf(" cycle=3840 input=1");
#endif
#endif
#endif
        puts("");
#if BENCH_RF
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
    } else if (!strcmp(s,"MIXCHECK")) {
        telemetry_check();
#endif
    } else if (!strncmp(s,"RXGAIN ",7) && strlen(s)==9 &&
               s[7]>='0' && s[7]<='9' && s[8]>='0' && s[8]<='9' &&
               10*(s[7]-'0')+(s[8]-'0') <= 63) {
        // Index only affects the receive path. TX remains at gain zero.
        rx_gain = 10*(s[7]-'0')+(s[8]-'0');
        puts("OK");
#endif
    } else if (!strcmp(s,"INVERT 1") || !strcmp(s,"INVERT 0")) {
        handset_invert(s[7]=='1');
        puts("OK");
#if !BENCH_RF
    } else if (!strcmp(s,"PADTEST DISCONNECTED")) {
        fixture_pad();
    } else if (!strncmp(s,"LOOP ",5) && (hex(s+5,bytes,RC_LEN) || hex(s+5,bytes,RC_MAX))) {
        fixture_once(bytes,strlen(s+5)/2);
    } else if (!strncmp(s,"WAVE ",5) && hex(s+5,bytes,8)) {
        wave_init(&wave,true);
        wave_packet(&wave,bytes);
        uint32_t *buf = (uint32_t *)0x3fcd0000;
        printf("WAVE");
        for (int k = 0; k < BANKS; ++k) {
            wave_bank(&wave,k,buf);
            uint32_t hash = 2166136261u;
            for (int i = 0; i < WORDS; ++i) hash = (hash ^ buf[i]) * 16777619u;
            printf(" %08lx",hash);
        }
        puts("");
#endif
    } else if (!strncmp(s,"RC ",3) && (hex(s+3,bytes,RC_LEN) || hex(s+3,bytes,RC_MAX))) {
        parser_t p = {0};
        for (unsigned i = 0; i < strlen(s+3)/2; ++i) {
            if (!crsf_push(&p, bytes[i], &in.rc)) continue;
            printf("RC");
            for (int j = 0; j < CHANNELS; ++j) printf(" %u", in.rc.ch[j]);
            puts("");
            return;
        }
        puts("BAD RC");
    } else {
        bool tx = false, live = false, tlm = false;
        bool fixture = false, radio = false, early = false, band = false;
        fixture_mode_t mode = FIX_NORMAL;
        const char *id = NULL;
        if (!strncmp(s,"DROP ",5)) { live = fixture = true; mode = FIX_DROP; id = s+5; }
#if !BENCH_RF
        if (!strncmp(s,"BADCRC ",7)) { live = fixture = true; mode = FIX_BAD_CRC; id = s+7; }
        if (!strncmp(s,"LOSS ",5)) { live = fixture = true; mode = FIX_ALTERNATE; id = s+5; }
#endif
        if (!strncmp(s,"DRY ",4)) id = s+4;
        if (!strncmp(s,"UART ",5)) { id = s+5; live = true; }
#if BENCH_RF
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
#if BENCH_SOAK
        unsigned repeats=0;
        if (!strncmp(s,"SHIELDED SOAK ",14) && strlen(s)==27 && !strncmp(s+16," 4 ",3) &&
            s[14]>='0' && s[14]<='9' && s[15]>='0' && s[15]<='9') {
            repeats=10*(s[14]-'0')+s[15]-'0';
            if (!repeats || repeats>SOAK_MAX/JOINT) { puts("SOAK range 01..16"); return; }
            tx = tlm = live = fixture = true;
            mode = FIX_CYCLE;
            id = s+17;
        }
#elif BENCH_ENDURANCE
        if (!strncmp(s,"SHIELDED CYCLE 4 ",17)) {
            tx = tlm = live = fixture = true;
            mode = FIX_CYCLE;
            id = s+15;
        }
#endif
        if (!strcmp(s,"SHIELDED BAND 4 12345679")) {
            tx = tlm = live = fixture = band = true;
            id = "4 12345679";
        }
        if (!strcmp(s,"SHIELDED ACQUIRE 4 12345679")) {
            tx = tlm = live = fixture = early = true;
            id = "4 12345679";
        }
#endif
        if (!strncmp(s,"SHIELDED FIXTURE 4 ",19)) { tx = tlm = live = fixture = true; id = s+17; }
        if (!strncmp(s,"SHIELDED RADIO 4 ",17)) { tx = tlm = live = radio = true; id = s+15; }
        if (!strncmp(s,"SHIELDED TLM 4 ",15)) { tx = tlm = true; id = s+13; }
        if (!strncmp(s,"SHIELDED TEST ",14)) { tx = true; id = s+14; }
        if (!strncmp(s,"SHIELDED UART ",14)) { tx = live = true; id = s+14; }
#endif
        if (!id || (id[0] != '3' && id[0] != '4') || id[1] != ' ' ||
            !hex(id+2,uid,4) || !(uid[0]|uid[1]|uid[2]|uid[3])) {
            puts("INVALID");
            return;
        }
        link_init(&link_state,uid,id[0]-'0');
        link_state.telemetry = tlm;
        link_state.early_sync = early;
        link_state.band_sync = band;
#if BENCH_RF
        if (tlm) telemetry_begin(&link_state);
#endif
        int64_t start = esp_timer_get_time();
        handset_return(radio);
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        memset(age_us,0,sizeof age_us);
        uint32_t idle0 = idle_time(0), idle1 = idle_time(1);
        uint32_t begin = esp_timer_get_time();
#endif
        unsigned slots=SLOTS;
#if BENCH_ENDURANCE
        if (mode==FIX_CYCLE) {
#if BENCH_SOAK
            slots=repeats*JOINT;
#else
            slots=MAX_SLOTS;
#endif
            printf("CYCLE uid=%s slots=%u\n",id+2,slots);
        }
#endif
        int r = run(tx,live,fixture,mode,slots);
        handset_return(false);
        if (fixture) fixture_stop();
#if BENCH_RF
        if (tlm) telemetry_report();
        if (tx) printf("CYCLES setup_max=%u close_max=%u min_lead=%ld\n",setup_max,close_max,min_lead);
        if (tx && tlm && min_rx_spare != INT32_MAX)
            printf("TURN min_spare_cycles=%ld\n",min_rx_spare);
#endif
#if CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS
        profile(begin,idle0,idle1,tx,fixture && slots<=MAX_SLOTS,slots);
#if BENCH_SOAK
        if (mode==FIX_CYCLE) soak_report(slots,r);
#elif BENCH_ENDURANCE
        if (mode==FIX_CYCLE && !r) {
            for (unsigned i=0; i<MAX_SLOTS/16; i+=8) {
                printf("INPUT %u ",i*16+1);
                for (unsigned j=i; j<i+8; ++j)
                    printf("%04x%08lx",tx_ack[j],tx_hash[j]);
                puts("");
            }
        }
#endif
        if (tx && fixture) printf("STARTUP extra=%u\n",link_state.band_sync ? 3u : link_state.early_sync);
#endif
        // A second queued command must not launch another cycle.
        while (getchar() != EOF) {}
        clearerr(stdin);
        vTaskDelay(1);
        printf("RESULT tx=%d rc=%d frames=%lu fills=%lu misses=%lu worst_cycles=%lu budget=%d us=%lld\n",
               tx,r,completed,fills,misses,worst,DEADLINE,esp_timer_get_time()-start);
    }
}

static void console(void *arg) {
    char line[sizeof("LOOP ")+2*RC_MAX];
    unsigned used = 0;
    bool bad = false;
    for (;;) {
        int c = getchar();
        if (c == EOF) { clearerr(stdin); vTaskDelay(1); continue; }
        if (c == '\r' || c == '\n') {
            line[used] = 0;
            if (bad) puts("INVALID");
            else if (used) command(line);
            used = 0;
            bad = false;
        } else if (c < 32 || c > 126 || used == sizeof(line)-1) bad = true;
        else line[used++] = c;
    }
}

#else
#include "module_task.h"
#endif

void app_main(void) {
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    handset_init();
#if BENCH_RF
    telemetry_init();
#endif
    BaseType_t ok = xTaskCreatePinnedToCore(console,"bench",8192,NULL,5,NULL,1);
    assert(ok == pdPASS);
#if BENCH_MODULE
    // IDF logs "Returned from app_main" concurrently with the identity
    // banner on core 1. End this task here to keep the serial line intact.
    vTaskDelete(NULL);
#endif
}
