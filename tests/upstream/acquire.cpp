// SPDX-License-Identifier: GPL-3.0-or-later
// Offline ExpressLRS 4.x stock receiver acquisition, tracking, loss and
// reacquisition test against main/link.c's normal sync schedule.
//
// Runs unmodified ExpressLRS 4.x RX state machine functions (extracted verbatim
// from upstream/ExpressLRS/src/src/rx_main.cpp) together with upstream's real
// PFD, LPF, LQCALC, MeanAccumulator, OTA, FHSS, CRC and common rate tables.
// The radio air interface, discrete-event clock/drift model and host hwTimer
// backend are explicitly modeled below.
#include "harness.h"
#include "wave.h"
#include "PFD.h"
#include "LowPassFilter.h"
#include "LQCALC.h"
#include "MeanAccumulator.h"
#include "hwTimer.h"
#include "helpers.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

static_assert(ELRS == 4, "acquire.cpp tests ExpressLRS 4.x only");

// ---- Upstream rx_main.cpp constants and pin configuration ----
#define PACKET_TO_TOCK_SLACK 200
#define DIVERSITY_ANTENNA_INTERVAL 5
#define DIVERSITY_ANTENNA_RSSI_TRIGGER 5
#define RFmodeCycleMultiplierSlow 10
#define GPIO_PIN_ANT_CTRL UNDEF_PIN
#define GPIO_PIN_ANT_GROUP UNDEF_PIN
#define digitalWrite(p, v) ((void)(p), (void)(v))
#define LbtEnableIfRequired()
#define LbtCcaTimerStart()
#define LbtChannelIsClear(x) (x)
#define deferExecutionMicros(...)
#define sendImmediateRC()
#define servoNewChannelsAvailable()
#define devicesUpdate(x) ((void)(x))
#define handleSerialIO()
#define checkRebootTime(x) ((void)(x))
#define CheckConfigChangePending()
#define executeDeferredFunction(x) ((void)(x))
#define checkSendLinkStatsToFc(x) ((void)(x))
#define updateBindingMode(x) ((void)(x))
#define DynamicPower_UpdateRx(x) ((void)(x))
#define debugRcvrLinkstats()
#define debugRcvrSignalStats(x) ((void)(x))
#define DataUlReceiveComplete()

// ---- Host simulation clock, hwTimer backend and SX1280 radio model ----
static constexpr int64_t SLOT_NS = (int64_t)SLOT_US * 1000LL;
static constexpr int64_t HWTIMER_TICKS_PER_US = 5;  // matches ESP32_hwTimer.cpp (0.2 us/tick)
static constexpr int64_t DEFAULT_RESUME_DELAY_US = 20;  // ESP8266 resume delay, an assumed ISR delay on ESP32

struct SimEnv {
    int64_t sim_ns = 0;          // True TX-reference wall-clock time (ns)
    int64_t rx_origin_ns = 0;    // True time at which RX clock == 0
    int32_t drift_ppm = 0;       // RX clock error vs TX (+ppm = RX runs faster)
    int64_t resume_delay_us = DEFAULT_RESUME_DELAY_US;
    int64_t timer_next_ns = INT64_MAX;
    int64_t tx_done_ns = INT64_MAX;
    bool in_isr = false;
    int64_t last_non_isr_micros_ns = INT64_MIN;

    // Instrumentation
    unsigned rc_frames = 0;
    unsigned rc_missed = 0;
    unsigned dl_sent = 0;
    unsigned dl_valid = 0;
    int64_t first_tentative_ns = -1;
    int64_t first_connected_ns = -1;
    int64_t first_tim_locked_ns = -1;
    int64_t first_rc_ns = -1;
    unsigned lost_count = 0;
    int64_t resumed_rc_ns = -1;
    unsigned rate_changes = 0;
    bool check_rc_values = true;
    const link_t *active_link = nullptr;
    rc_t last_tx_rc = {};
    uint32_t last_tx_slot = 0;
    bool has_last_tx_rc = false;

    int64_t rx_us_at(int64_t t_ns) const {
        __int128 num = (__int128)(t_ns - rx_origin_ns) * (1000000LL + drift_ppm);
        if (num >= 0) return (int64_t)(num / 1000000000LL);
        return -(int64_t)((-num + 999999999LL) / 1000000000LL);
    }

    int64_t ticks_to_true_ns(int64_t ticks) const {
        // 1 tick = 200 RX ns = 200 / (1 + drift_ppm * 1e-6) true ns
        __int128 den = 1000000LL + drift_ppm;
        __int128 num = (__int128)ticks * 200000000LL + (den / 2);
        return (int64_t)(num / den);
    }

    int64_t rx_ms_to_true_ns(int64_t rx_ms) const {
        // Earliest true_ns such that rx_us_at(true_ns) / 1000 >= rx_ms
        __int128 target_us = (__int128)rx_ms * 1000LL;
        __int128 den = 1000000LL + drift_ppm;
        __int128 num = target_us * 1000000000LL;
        int64_t delta = (int64_t)((num + den - 1) / den);
        int64_t t = rx_origin_ns + delta;
        while (rx_us_at(t) / 1000 < rx_ms) t += 1000;
        return t;
    }

    void sync_millis() const {
        nativeClockMs() = (unsigned long)(rx_us_at(sim_ns) / 1000);
    }
};

static SimEnv sim;

// Forward declarations for hwTimer & mock_micros
static void (*sim_hwtimer_fire)() = nullptr;
static void fire_hwtimer_event();
static void fire_txdone_event();

static unsigned long mock_micros() {
    // LostConnection() spins on `while(micros() - PFDloop.getIntEventTime() > 250);`
    // waiting for the next Tock ISR to fire. Advance our discrete-event timer when
    // polled repeatedly at the same non-ISR timestamp.
    if (!sim.in_isr && hwTimer::running && sim.sim_ns == sim.last_non_isr_micros_ns) {
        int guard = 0;
        while (hwTimer::running && guard++ < 4) {
            if (sim.tx_done_ns <= sim.timer_next_ns && sim.tx_done_ns < INT64_MAX) {
                sim.sim_ns = sim.tx_done_ns;
                sim.sync_millis();
                fire_txdone_event();
                continue;
            }
            if (sim.timer_next_ns == INT64_MAX) break;
            sim.sim_ns = sim.timer_next_ns;
            sim.sync_millis();
            fire_hwtimer_event();
            if (!hwTimer::isTick) continue; // just fired Tick; wait for Tock
            break;
        }
    }
    if (!sim.in_isr) sim.last_non_isr_micros_ns = sim.sim_ns;
    return (unsigned long)sim.rx_us_at(sim.sim_ns);
}

// ---- Upstream hwTimer host implementation (ESP32_hwTimer.cpp semantics) ----
void (*hwTimer::callbackTick)() = nullptr;
void (*hwTimer::callbackTock)() = nullptr;
volatile bool hwTimer::running = false;
volatile bool hwTimer::isTick = false;
volatile uint32_t hwTimer::HWtimerInterval = TimerIntervalUSDefault * HWTIMER_TICKS_PER_US;
volatile int32_t hwTimer::PhaseShift = 0;
volatile int32_t hwTimer::FreqOffset = 0;

void hwTimer::init(void (*cbTick)(), void (*cbTock)()) {
    callbackTick = cbTick;
    callbackTock = cbTock;
    sim_hwtimer_fire = &hwTimer::callback;
    running = false;
    isTick = false;
    PhaseShift = 0;
    FreqOffset = 0;
    sim.timer_next_ns = INT64_MAX;
}

void hwTimer::stop() {
    running = false;
    sim.timer_next_ns = INT64_MAX;
}

void hwTimer::resume() {
    if (!running) {
        isTick = false;
        running = true;
        sim.timer_next_ns = sim.sim_ns + sim.ticks_to_true_ns(sim.resume_delay_us * HWTIMER_TICKS_PER_US);
    }
}

void hwTimer::updateInterval(uint32_t time_us) {
    HWtimerInterval = time_us * HWTIMER_TICKS_PER_US;
}

void hwTimer::phaseShift(int32_t newPhaseShift) {
    int32_t minTicks = -(int32_t)(HWtimerInterval >> 2);
    int32_t maxTicks = (int32_t)(HWtimerInterval >> 2);
    int32_t newTicks = newPhaseShift * HWTIMER_TICKS_PER_US;
    PhaseShift = constrain(newTicks, minTicks, maxTicks);
}

void hwTimer::callback() {
    if (!running) return;
    // Matches ESP32_hwTimer.cpp: consume PhaseShift at the start of Tock before callbackTock()
    // so updatePhaseLock()'s new phaseShift() takes effect on the following Tock.
    int32_t nextTicks = (int32_t)(HWtimerInterval >> 1) + FreqOffset;
    if (isTick) {
        sim.timer_next_ns = sim.sim_ns + sim.ticks_to_true_ns(nextTicks);
        isTick = false;
        callbackTick();
    } else {
        nextTicks += PhaseShift;
        PhaseShift = 0;
        if (nextTicks < 5) nextTicks = 5;
        sim.timer_next_ns = sim.sim_ns + sim.ticks_to_true_ns(nextTicks);
        isTick = true;
        callbackTock();
    }
}

// ---- Mock SX1280 radio driver ----
static struct {
    void (*TXdoneCallback)() = nullptr;
    bool (*RXdoneCallback)(SX12xxDriverCommon::rx_status) = nullptr;
    WORD_ALIGNED_ATTR uint8_t RXdataBuffer[16] = {};
    WORD_ALIGNED_ATTR uint8_t RXdataBufferSecond[16] = {};
    WORD_ALIGNED_ATTR uint8_t sent[sizeof(OTA_Packet_s)] = {};
    bool hasSecondRadioGotData = false;
    int8_t LastPacketRSSI = -60;
    int8_t LastPacketRSSI2 = -60;
    int8_t LastPacketSNRRaw = 40;
    int8_t FuzzySNRThreshold = 0;

    // Modeled RF receiver state
    uint32_t currFreq = 0;
    uint8_t bw = 0, sf = 0, cr = 0, preambleLen = 0, payloadLen = 0;
    bool invertIQ = false;
    RadioBandMod::Combined radio_type = RadioBandMod::Combined::LORA_2G4;
    bool rx_active = false;
    bool tx_active = false;
    uint64_t rx_epoch = 0;

    void Config(uint8_t bw_, uint8_t sf_, uint8_t cr_, uint32_t freq_,
                uint8_t preambleLen_, bool invertIQ_, uint8_t payloadLen_,
                uint32_t /*uidSeed*/, uint16_t /*crcInit*/, RadioBandMod::Combined rt_) {
        bw = bw_; sf = sf_; cr = cr_; currFreq = freq_;
        preambleLen = preambleLen_; invertIQ = invertIQ_;
        payloadLen = payloadLen_; radio_type = rt_;
        rx_active = false;
        tx_active = false;
        sim.tx_done_ns = INT64_MAX;
        ++rx_epoch;
        ++sim.rate_changes;
    }

    void SetFrequencyReg(uint32_t f, SX12XX_Radio_Number_t, bool) {
        if (currFreq != f) {
            currFreq = f;
            ++rx_epoch;
        }
    }

    void RXnb() {
        rx_active = true;
        tx_active = false;
        ++rx_epoch;
    }

    void TXnb(uint8_t *d, bool, uint8_t *, SX12XX_Radio_Number_t) {
        memcpy(sent, d, 8);
        rx_active = false;
        tx_active = true;
        ++rx_epoch;
        ++sim.dl_sent;
        if (sim.active_link && valid_downlink(sim.active_link, OtaNonce, sent)) {
            ++sim.dl_valid;
        }
        int64_t toa_ns = (int64_t)ExpressLRS_currAirRate_RFperfParams->TOA * 1000LL;
        sim.tx_done_ns = sim.sim_ns + toa_ns;
    }

    void CheckForSecondPacket() { hasSecondRadioGotData = false; }
    void GetLastPacketStats() {}
    bool FrequencyErrorAvailable() { return false; }
    bool GetFrequencyErrorbool(SX12XX_Radio_Number_t) { return false; }
    SX12XX_Radio_Number_t GetProcessingPacketRadio() { return SX12XX_Radio_1; }
    SX12XX_Radio_Number_t GetStrongestReceivingRadio() { return SX12XX_Radio_1; }
} mockRadio;

static struct {
    uint8_t rateInitialIdx = 0;
    uint8_t powerOnCounter = 0;
    uint8_t GetModelId() { return 0xff; }
    eSerialProtocol GetSerialProtocol() { return PROTOCOL_CRSF; }
    void SetSerialProtocol(eSerialProtocol) {}
    uint8_t GetAntennaMode() { return 0; }
    void SetAntennaMode(uint8_t) {}
    uint8_t GetAntennaGroup() { return 0; }
    uint8_t GetPowerOnCounter() { return powerOnCounter; }
    void SetPowerOnCounter(uint8_t v) { powerOnCounter = v; }
    uint8_t GetRateInitialIdx() { return rateInitialIdx; }
    void SetRateInitialIdx(uint8_t v) { rateInitialIdx = v; }
    bool GetForceTlmOff() { return false; }
} config;

static struct {
    bool GetNextPayload(uint8_t *, uint8_t *) { return false; }
} otaConnector;

struct SerialAirPort {
    FIFO<AP_MAX_BUF_LEN> apInputBuffer, apOutputBuffer;
    bool isTlmQueued() { return false; }
};
struct SerialMavlink {
    bool GetNextPayload(uint8_t *, uint8_t *) { return false; }
};
static void *serialIO = nullptr;
static SerialMavlink *serialMavlink = nullptr;

// ---- Real unmodified upstream state objects ----
static PFD PFDloop;
static LPF LPF_Offset(2);
static LPF LPF_OffsetDx(4);
static LQCALC<100> LQCalc;
static LQCALC<100> LQCalcDVDA;
static LPF LPF_UplinkRSSI0(5);
static LPF LPF_UplinkRSSI1(5);
static MeanAccumulator<int32_t, int8_t, -16> SnrMean;
static StubbornSender DataDlSender;
static StubbornReceiver DataUlReceiver;
static uint8_t DataDlBuffer[CRSF_MAX_PACKET_LEN];

static uint8_t antenna = 0;
static uint8_t geminiMode = 0;
static uint8_t uplinkLQ = 0;
static uint8_t scanIndex = 0;
static uint8_t ExpressLRS_nextAirRateIndex = 0;
static int8_t SwitchModePending = 0;
static int32_t PfdPrevRawOffset = 0;
static RXtimerState_e RXtimerState = tim_disconnected;
static uint32_t GotConnectionMillis = 0;
static const uint32_t ConsiderConnGoodMillis = 1000;
static bool doStartTimer = false;
static bool alreadyTLMresp = false;
static eSerialProtocol protocolBeforeMavlink = PROTOCOL_CRSF;
static uint32_t LastValidPacket = 0;
static uint32_t LastSyncPacket = 0;
static uint32_t cycleInterval = 0;
static uint32_t RFmodeLastCycled = 0;
static uint8_t RFmodeCycleMultiplier = 1;
static bool LockRFmode = false;
static uint8_t NextTelemetryType = PACKET_TYPE_LINKSTATS;
static uint8_t telemetryBurstCount = 0;
static uint8_t telemetryBurstMax = 0;
static bool telemBurstValid = false;
static bool webserverPreventAutoStart = false;

static void ProcessRfPacket_DataUl(OTA_Packet_s const * const) {}

static void crsfRCFrameAvailable() {
    CHECK(connectionState == connected, "RC frame emitted while state=%d", (int)connectionState);
    if (sim.first_rc_ns < 0) sim.first_rc_ns = sim.sim_ns;
    if (sim.lost_count && sim.resumed_rc_ns<0) sim.resumed_rc_ns=sim.sim_ns;
    ++sim.rc_frames;
    if (sim.check_rc_values && sim.has_last_tx_rc) {
        CHECK(isArmed == (sim.last_tx_rc.ch[4] > CRSF_CHANNEL_VALUE_MID), "arm mismatch");
        for (int i = 0; i < 4; ++i) {
            int want = constrain((int)sim.last_tx_rc.ch[i], (int)STD_MIN, (int)STD_MAX);
            int got = (int)ChannelData[i];
            CHECK(abs(want - got) <= 1, "CH%d sent %d decoded %d at slot %u",
                  i + 1, want, got, sim.last_tx_slot);
        }
    }
}

static void crsfRCFrameMissed() { ++sim.rc_missed; }

// ---- Verbatim upstream ExpressLRS 4.x RX functions ----
#define Radio mockRadio
#define micros mock_micros
#include "rx_acquire.inc"
#undef micros
#undef Radio

static void fire_hwtimer_event() {
    sim.in_isr = true;
    sim_hwtimer_fire();
    sim.in_isr = false;
}

static void fire_txdone_event() {
    sim.tx_done_ns = INT64_MAX;
    sim.in_isr = true;
    TXdoneISR();
    sim.in_isr = false;
}

// ---- Receiver initialization helpers ----
static void reset_rx_common(link_t *tx, unsigned uid_idx, bool telemetry,
                            bool lock_on_first = false, int32_t drift_ppm = 0,
                            int64_t resume_delay_us = DEFAULT_RESUME_DELAY_US) {
    set_uid(uid_idx, tx);
    tx->telemetry = telemetry;
    tx->early_sync = false;
    tx->band_sync = false;
    tx->ack = false;

    firmwareOptions = {};
    firmwareOptions.lock_on_first_connection = lock_on_first;

    sim = SimEnv{};
    sim.drift_ppm = drift_ppm;
    sim.resume_delay_us = resume_delay_us;
    sim.active_link = tx;
    sim.sync_millis();

    mockRadio = decltype(mockRadio){};
    mockRadio.RXdoneCallback = &RXdoneISR;
    mockRadio.TXdoneCallback = &TXdoneISR;
    config = decltype(config){};

    PFDloop.reset();
    LPF_Offset.init(0);
    LPF_OffsetDx.init(0);
    LPF_UplinkRSSI0.reset();
    LPF_UplinkRSSI1.reset();
    LQCalc.reset100();
    LQCalcDVDA.reset100();
    SnrMean.reset();
    DataDlSender.ResetState();
    DataUlReceiver.ResetState();

    connectionState = disconnected;
    connectionHasModelMatch = false;
    teamraceHasModelMatch = true;
    InBindingMode = false;
    ExpressLRS_currTlmDenom = 1;
    SwitchModePending = 0;
    PfdPrevRawOffset = 0;
    RXtimerState = tim_disconnected;
    GotConnectionMillis = 0;
    doStartTimer = false;
    alreadyTLMresp = false;
    LastValidPacket = 0;
    LastSyncPacket = 0;
    RFmodeLastCycled = 0;
    LockRFmode = false;
    NextTelemetryType = PACKET_TYPE_LINKSTATS;
    telemetryBurstCount = 0;
    telemetryBurstMax = 0;
    telemBurstValid = false;
    FreqCorrection = 0;
    FreqCorrection_2 = 0;
    OtaNonce = 0;
    FHSSsetCurrIndex(0);
    ChannelDataReset();
    OtaResetChannelDataComplete();
    hwTimer::init(HWtimerCallbackTick, HWtimerCallbackTock);
}

// Configure RX as if freshly booted via setupRadio() with saved initial rate.
static void boot_rx(link_t *tx, unsigned uid_idx, uint8_t initial_rate,
                    bool telemetry, bool lock_on_first = false,
                    int32_t drift_ppm = 0, int64_t resume_delay_us = DEFAULT_RESUME_DELAY_US) {
    reset_rx_common(tx, uid_idx, telemetry, lock_on_first, drift_ppm, resume_delay_us);
    config.SetRateInitialIdx(initial_rate);
    scanIndex = config.GetRateInitialIdx();
    SetRFLinkRate(scanIndex, false);
    RFmodeCycleMultiplier = RFmodeCycleMultiplierSlow / 2;  // setupRadio()
    mockRadio.RXnb();
    RFmodeLastCycled = millis();
}

// Configure RX already in steady-state fast scan (RFmodeCycleMultiplier == 1),
// positioned at `phase_ms` (0 .. cycle_ms - 1) from the start of rate_250().
struct ScanTable {
    unsigned cycle_ms = 0;
    unsigned dwell_ms[RATE_MAX] = {};
    unsigned start_ms[RATE_MAX] = {};
};

static ScanTable measure_nominal_fast_scan() {
    link_t dummy;
    reset_rx_common(&dummy, 0, true);
    // Enter steady-state fast scan starting at rate_250()
    scanIndex = rate_250();
    SetRFLinkRate(scanIndex, false);
    scanIndex = (scanIndex + 1) % RATE_MAX;
    RFmodeCycleMultiplier = 1;
    mockRadio.RXnb();
    RFmodeLastCycled = 0;

    ScanTable tab;
    unsigned visited = 0;
    uint8_t cur_rate = ExpressLRS_currAirRate_Modparams->index;
    unsigned cur_start = 0;
    for (unsigned ms = 0; ms < 20000 && visited < RATE_MAX; ++ms) {
        sim.sim_ns = (int64_t)ms * 1000000LL;
        sim.sync_millis();
        loop();
        if (ExpressLRS_currAirRate_Modparams->index != cur_rate) {
            tab.start_ms[cur_rate] = cur_start;
            tab.dwell_ms[cur_rate] = ms - cur_start;
            ++visited;
            cur_rate = ExpressLRS_currAirRate_Modparams->index;
            cur_start = ms;
        }
    }
    CHECK(visited == RATE_MAX, "scan table visited %u rates", visited);
    for (unsigned i = 0; i < RATE_MAX; ++i) tab.cycle_ms += tab.dwell_ms[i];
    // Verify sum matches arithmetic cycleInterval + 1 per rate (due to strict `>` in cycleRfMode)
    unsigned arith = 0;
    for (unsigned i = 0; i < RATE_MAX; ++i) {
        const auto *r = get_elrs_airRateConfig(i);
        unsigned ci = 11u * FHSSgetChannelCount() * r->FHSShopInterval * r->interval / 10000u;
        CHECK(tab.dwell_ms[i] == ci + 1, "rate %u dwell %u != %u", i, tab.dwell_ms[i], ci + 1);
        arith += ci;
    }
    CHECK(arith == 13435 && tab.cycle_ms == 13445, "unexpected scan cycle %u/%u", arith, tab.cycle_ms);
    return tab;
}

static void start_rx_in_fast_scan(link_t *tx, unsigned uid_idx, const ScanTable &tab,
                                  unsigned phase_ms, bool telemetry,
                                  bool lock_on_first = false, int32_t drift_ppm = 0,
                                  int64_t resume_delay_us = DEFAULT_RESUME_DELAY_US) {
    reset_rx_common(tx, uid_idx, telemetry, lock_on_first, drift_ppm, resume_delay_us);
    // Place RX at `phase_ms` into the 10-rate steady-state fast-scan cycle whose
    // origin (phase_ms == 0) is the entry into rate_250().
    phase_ms %= tab.cycle_ms;
    uint8_t r = rate_250();
    unsigned elapsed = 0;
    for (unsigned step = 0; step < RATE_MAX; ++step) {
        uint8_t idx = (rate_250() + step) % RATE_MAX;
        if (phase_ms < elapsed + tab.dwell_ms[idx]) {
            r = idx;
            break;
        }
        elapsed += tab.dwell_ms[idx];
    }
    unsigned into_rate_ms = phase_ms - elapsed;
    // Start RX millis() at a non-zero offset >= into_rate_ms so RFmodeLastCycled never underflows.
    sim.rx_origin_ns = -(int64_t)(into_rate_ms + 10000u) * 1000000LL;
    sim.sim_ns = 0;
    sim.sync_millis();
    SetRFLinkRate(r, false);
    scanIndex = (r + 1) % RATE_MAX;
    RFmodeCycleMultiplier = 1;
    RFmodeLastCycled = millis() - into_rate_ms;
    LastSyncPacket = RFmodeLastCycled;
    mockRadio.RXnb();
}

// ---- Discrete-event link runner ----
struct DropRule {
    // Drop TX uplinks whose start time is inside any [start_ns, end_ns) window.
    std::vector<std::pair<int64_t, int64_t>> windows;
    // Optional explicit slot drop set
    std::vector<uint32_t> slots;
    // Optional random loss percent (0..100)
    unsigned random_loss_pct = 0;

    bool dropped(uint32_t slot, int64_t t_start_ns) const {
        for (const auto &w : windows)
            if (t_start_ns >= w.first && t_start_ns < w.second) return true;
        for (uint32_t s : slots)
            if (s == slot) return true;
        if (random_loss_pct && (rnd() % 100) < random_loss_pct) return true;
        return false;
    }
};

struct RunConfig {
    int64_t tx_start_offset_ns = 0; // When TX slot `start_slot` begins on air
    uint32_t start_slot = 1;
    uint32_t max_slots = 0;         // 0 = unlimited until max_time_ns
    int64_t max_time_ns = 0;
    bool stop_on_first_rc = false;
    bool fast_forward_idle = true;  // Exact skip across non-250Hz disconnected dwells
    DropRule drops;
    // Optional foreign-UID sync injection at a chosen slot
    uint32_t foreign_sync_slot = 0;
    link_t foreign_link = {};
};

struct RunResult {
    connectionState_e end_state = disconnected;
    RXtimerState_e end_timer_state = tim_disconnected;
    int64_t tentative_ns = -1;
    int64_t connected_ns = -1;
    int64_t tim_locked_ns = -1;
    int64_t first_rc_ns = -1;
    unsigned rc_frames = 0;
    unsigned dl_sent = 0;
    unsigned dl_valid = 0;
    unsigned lost_count = 0;
    int64_t worst_locked_ns = -1;
    int32_t final_freq_offset = 0;
    int32_t final_lpf_offset = 0;
    int32_t final_lpf_dx = 0;
    uint8_t final_lq = 0;
    uint8_t final_rate = 0;
};

static bool radio_tuned_to_250_channel(const link_t *tx, uint32_t slot) {
    if (!mockRadio.rx_active || mockRadio.tx_active) return false;
    if (mockRadio.radio_type != RadioBandMod::Combined::LORA_2G4) return false;
    if (mockRadio.bw != SX1280_LORA_BW_0800 || mockRadio.sf != SX1280_LORA_SF6 ||
        mockRadio.cr != SX1280_LORA_CR_LI_4_8 || mockRadio.payloadLen != 8) return false;
    if (mockRadio.invertIQ != (bool)(tx->uid[3] & 1)) return false;
    unsigned ch = channel(tx, slot);
    double err = fabs(mockRadio.currFreq * FREQ_STEP - (2400.4e6 + ch * 1e6));
    return err < 2.31 * FREQ_STEP;
}

static RunResult run_sim(link_t *tx, const RunConfig &cfg) {
    const int64_t toa_ns = FRAME * 25LL; // Actual S3 sample count at 40 MS/s
    const uint8_t target_rate = rate_250();

    uint32_t cur_slot = cfg.start_slot;
    uint32_t slots_done = 0;
    int64_t pkt_start_ns = cfg.tx_start_offset_ns;
    int64_t pkt_end_ns = INT64_MAX;
    bool in_flight = false;
    uint64_t in_flight_epoch = 0;
    uint8_t in_flight_bytes[8] = {};
    rc_t in_flight_rc = {};
    uint32_t in_flight_slot = 0;
    bool in_flight_is_rc = false;

    int64_t next_loop_rx_ms = sim.rx_us_at(sim.sim_ns) / 1000;
    int64_t next_loop_ns = sim.sim_ns;
    int64_t worst_locked_ns = -1;
    connectionState_e prev_state = connectionState;

    auto record_state = [&]() {
        if (connectionState == tentative && sim.first_tentative_ns < 0)
            sim.first_tentative_ns = sim.sim_ns;
        if (connectionState == connected && sim.first_connected_ns < 0)
            sim.first_connected_ns = sim.sim_ns;
        if (RXtimerState == tim_locked && sim.first_tim_locked_ns < 0)
            sim.first_tim_locked_ns = sim.sim_ns;
        if (prev_state != disconnected && connectionState == disconnected)
            ++sim.lost_count;
        prev_state = connectionState;
    };

    while (sim.sim_ns <= cfg.max_time_ns) {
        if (cfg.stop_on_first_rc && sim.first_rc_ns >= 0) break;

        // Exact fast-forward when disconnected on a non-250Hz rate:
        // No packets can be demodulated, hwTimer is stopped, and loop() only acts
        // when `millis() - RFmodeLastCycled > cycleInterval * RFmodeCycleMultiplier`.
        if (cfg.fast_forward_idle && connectionState == disconnected &&
            !hwTimer::running && !mockRadio.tx_active && !in_flight &&
            ExpressLRS_currAirRate_Modparams->index != target_rate &&
            !LockRFmode && !InBindingMode && cfg.foreign_sync_slot == 0) {
            int64_t switch_rx_ms = (int64_t)RFmodeLastCycled +
                                   (int64_t)cycleInterval * RFmodeCycleMultiplier + 1;
            if (switch_rx_ms > next_loop_rx_ms + 1) {
                int64_t jump_ns = sim.rx_ms_to_true_ns(switch_rx_ms);
                if (jump_ns > cfg.max_time_ns) {
                    sim.sim_ns = cfg.max_time_ns;
                    sim.sync_millis();
                    break;
                }
                // Advance TX slot counter to first slot starting at or after jump_ns
                if (pkt_start_ns < jump_ns && (!cfg.max_slots || slots_done < cfg.max_slots)) {
                    int64_t skip = (jump_ns - pkt_start_ns + SLOT_NS - 1) / SLOT_NS;
                    if (cfg.max_slots && slots_done + (uint32_t)skip > cfg.max_slots) {
                        skip = cfg.max_slots - slots_done;
                    }
                    cur_slot += (uint32_t)skip;
                    slots_done += (uint32_t)skip;
                    pkt_start_ns += skip * SLOT_NS;
                    if (cfg.max_slots && slots_done >= cfg.max_slots) pkt_start_ns = INT64_MAX;
                }
                next_loop_rx_ms = switch_rx_ms;
                next_loop_ns = jump_ns;
                sim.sim_ns = jump_ns;
                sim.sync_millis();
                loop();
                record_state();
                ++next_loop_rx_ms;
                next_loop_ns = sim.rx_ms_to_true_ns(next_loop_rx_ms);
                continue;
            }
        }

        // Choose earliest pending event.
        int64_t next_pkt_start = (cfg.max_slots && slots_done >= cfg.max_slots) ? INT64_MAX : pkt_start_ns;
        int64_t t_next = std::min({next_loop_ns, sim.timer_next_ns, sim.tx_done_ns, next_pkt_start, pkt_end_ns});
        if (t_next > cfg.max_time_ns) break;
        CHECK(t_next >= sim.sim_ns, "simulation clock reversed");
        sim.sim_ns = t_next;
        sim.sync_millis();

        // Dispatch in deterministic order at equal timestamps:
        // 1. TXdoneISR (radio finishes telemetry TX and re-enters RX)
        if (sim.tx_done_ns == sim.sim_ns) {
            fire_txdone_event();
        }
        // 2. TX packet start
        if (next_pkt_start == sim.sim_ns) {
            bool tlm_slot = tx->telemetry && (cur_slot % 16 == 0);
            if (!tlm_slot && !cfg.drops.dropped(cur_slot, sim.sim_ns)) {
                const link_t *sender = tx;
                if (cfg.foreign_sync_slot && cur_slot == cfg.foreign_sync_slot) {
                    sender = &cfg.foreign_link;
                }
                rc_t rc;
                for (int i = 0; i < CHANNELS; ++i)
                    rc.ch[i] = (uint16_t)(200 + ((cur_slot * 37 + i * 113) % 1600));
                uint8_t bytes[8];
                packet(sender, cur_slot, &rc, bytes);
                if (radio_tuned_to_250_channel(sender, cur_slot)) {
                    in_flight = true;
                    in_flight_epoch = mockRadio.rx_epoch;
                    memcpy(in_flight_bytes, bytes, 8);
                    in_flight_rc = rc;
                    in_flight_slot = cur_slot;
                    in_flight_is_rc = ((bytes[0] & 3) == PACKET_TYPE_RCDATA) && (sender == tx);
                    pkt_end_ns = sim.sim_ns + toa_ns;
                }
            }
            ++cur_slot;
            ++slots_done;
            pkt_start_ns += SLOT_NS;
        }
        // 3. TX packet end (RXdoneISR) — checked before Tock on exact ties
        if (pkt_end_ns == sim.sim_ns) {
            pkt_end_ns = INT64_MAX;
            if (in_flight && in_flight_epoch == mockRadio.rx_epoch && mockRadio.rx_active) {
                memcpy(mockRadio.RXdataBuffer, in_flight_bytes, 8);
                if (in_flight_is_rc) {
                    sim.last_tx_rc = in_flight_rc;
                    sim.last_tx_slot = in_flight_slot;
                    sim.has_last_tx_rc = true;
                }
                sim.in_isr = true;
                RXdoneISR(SX12xxDriverCommon::SX12XX_RX_OK);
                sim.in_isr = false;
                record_state();
            }
            in_flight = false;
        }
        // 4. hwTimer Tick/Tock
        if (sim.timer_next_ns == sim.sim_ns) {
            // Compare actual Tock edges to the packet-end + slack reference.
            // PhaseShift and FreqOffset both feed the timer, so neither the
            // last nor an individual frequency step estimates total drift.
            if (!hwTimer::isTick && RXtimerState == tim_locked) {
                int64_t phase = (sim.sim_ns - cfg.tx_start_offset_ns - toa_ns -
                                 PACKET_TO_TOCK_SLACK * 1000LL) % SLOT_NS;
                phase = std::abs(phase);
                worst_locked_ns = std::max(worst_locked_ns, std::min(phase, SLOT_NS-phase));
            }
            fire_hwtimer_event();
            record_state();
        }
        // 5. Main loop() at 1 ms RX clock ticks
        if (next_loop_ns == sim.sim_ns) {
            loop();
            record_state();
            // LostConnection spins through the next Tock, stops the timer
            // and reconfigures the radio. Model that reset as a deaf interval.
            // Never replay a packet from inside the interval after the reset.
            if (sim.sim_ns > next_loop_ns) {
                CHECK(!hwTimer::running, "unexpected clock advance while tracking");
                in_flight = false;
                pkt_end_ns = INT64_MAX;
                while (pkt_start_ns < sim.sim_ns && (!cfg.max_slots || slots_done < cfg.max_slots)) {
                    ++cur_slot;
                    ++slots_done;
                    pkt_start_ns += SLOT_NS;
                }
            }
            // Advance next_loop_rx_ms past current RX ms (LostConnection spin may have advanced clock)
            int64_t cur_rx_ms = sim.rx_us_at(sim.sim_ns) / 1000;
            next_loop_rx_ms = std::max(next_loop_rx_ms + 1, cur_rx_ms + 1);
            next_loop_ns = sim.rx_ms_to_true_ns(next_loop_rx_ms);
        }
    }

    RunResult r;
    r.end_state = connectionState;
    r.end_timer_state = RXtimerState;
    r.tentative_ns = sim.first_tentative_ns;
    r.connected_ns = sim.first_connected_ns;
    r.tim_locked_ns = sim.first_tim_locked_ns;
    r.first_rc_ns = sim.first_rc_ns;
    r.rc_frames = sim.rc_frames;
    r.dl_sent = sim.dl_sent;
    r.dl_valid = sim.dl_valid;
    r.lost_count = sim.lost_count;
    r.worst_locked_ns = worst_locked_ns;
    r.final_freq_offset = hwTimer::getFreqOffset();
    r.final_lpf_offset = LPF_Offset.value();
    r.final_lpf_dx = LPF_OffsetDx.value();
    r.final_lq = LQCalc.getLQ();
    r.final_rate = ExpressLRS_currAirRate_Modparams->index;
    return r;
}

static int64_t percentile(std::vector<int64_t> &v, double p) {
    std::sort(v.begin(), v.end());
    size_t idx = (size_t)floor(p * (double)(v.size() - 1));
    return v[idx];
}

// ---- Test 1: Prove idle fast-forward matches brute-force 1 ms loop() bit-for-bit ----
static void test_fast_forward_equivalence(const ScanTable &tab) {
    std::vector<unsigned> phases;
    // Boundary phases around 250 Hz entry, exit, and other rate transitions
    for (unsigned i = 0; i < RATE_MAX; ++i) {
        unsigned s = tab.start_ms[i];
        for (int d = -2; d <= 2; ++d)
            phases.push_back((s + tab.cycle_ms + d) % tab.cycle_ms);
    }
    for (unsigned k = 0; k < 14; ++k) phases.push_back((k * 997u) % tab.cycle_ms);

    for (unsigned p : phases) {
        link_t tx1, tx2;
        start_rx_in_fast_scan(&tx1, 0, tab, p, true);
        RunConfig c1;
        c1.max_time_ns = 15000LL * 1000000LL;
        c1.stop_on_first_rc = true;
        c1.fast_forward_idle = true;
        RunResult r1 = run_sim(&tx1, c1);

        start_rx_in_fast_scan(&tx2, 0, tab, p, true);
        RunConfig c2 = c1;
        c2.fast_forward_idle = false;
        RunResult r2 = run_sim(&tx2, c2);

        CHECK(r1.tentative_ns == r2.tentative_ns && r1.connected_ns == r2.connected_ns &&
              r1.first_rc_ns == r2.first_rc_ns && r1.end_state == r2.end_state,
              "fast-forward mismatch at phase %u: (%" PRId64 ",%" PRId64 ",%" PRId64 ") vs (%" PRId64 ",%" PRId64 ",%" PRId64 ")",
              p, r1.tentative_ns, r1.connected_ns, r1.first_rc_ns,
              r2.tentative_ns, r2.connected_ns, r2.first_rc_ns);
    }
    printf("v4 ACQ fast-forward equivalence: %zu boundary/sampled phases bit-exact vs 1 ms loop\n",
           phases.size());
}

// ---- Test 2: Complete nominal start-phase coverage (all 13,445 ms phases) ----
static void test_full_phase_sweep(const ScanTable &tab) {
    // 2a. Continuous normal TX (TLM 1:16): every starting phase must acquire on first 250 Hz pass.
    std::vector<int64_t> t_tent, t_conn, t_rc, t_lock_dur;
    t_tent.reserve(tab.cycle_ms);
    t_conn.reserve(tab.cycle_ms);
    t_rc.reserve(tab.cycle_ms);
    t_lock_dur.reserve(tab.cycle_ms);

    for (unsigned p = 0; p < tab.cycle_ms; ++p) {
        link_t tx;
        start_rx_in_fast_scan(&tx, 0, tab, p, true);
        RunConfig cfg;
        cfg.max_time_ns = 14000LL * 1000000LL; // < 1 full scan + 1 sync period + lock
        cfg.stop_on_first_rc = true;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.tentative_ns >= 0 && r.connected_ns >= 0 && r.first_rc_ns >= 0,
              "phase %u/%u failed continuous acquisition: state=%d tent=%" PRId64 " conn=%" PRId64,
              p, tab.cycle_ms, (int)r.end_state, r.tentative_ns, r.connected_ns);
        CHECK(r.lost_count == 0, "phase %u had unexpected disconnect", p);
        t_tent.push_back(r.tentative_ns);
        t_conn.push_back(r.connected_ns);
        t_rc.push_back(r.first_rc_ns);
        t_lock_dur.push_back(r.connected_ns - r.tentative_ns);
    }
    printf("v4 ACQ continuous full phase sweep: %u/%u (100%%) locked | "
           "connected min/med/p95/max = %.2f/%.2f/%.2f/%.2f ms | "
           "first-RC max = %.2f ms | tent->conn min/max = %.2f/%.2f ms\n",
           tab.cycle_ms, tab.cycle_ms,
           percentile(t_conn, 0.0) / 1e6, percentile(t_conn, 0.5) / 1e6,
           percentile(t_conn, 0.95) / 1e6, percentile(t_conn, 1.0) / 1e6,
           percentile(t_rc, 1.0) / 1e6,
           percentile(t_lock_dur, 0.0) / 1e6, percentile(t_lock_dur, 1.0) / 1e6);

    // 2b. Single 3.84 s burst (960 slots, syncs at slots 1, 321, 641): modeled RX yield across all 13,445 phases.
    unsigned burst_tent = 0, burst_conn = 0, burst_rc = 0;
    for (unsigned p = 0; p < tab.cycle_ms; ++p) {
        link_t tx;
        start_rx_in_fast_scan(&tx, 0, tab, p, true);
        RunConfig cfg;
        cfg.max_slots = 4 * HOPS; // 960 slots = 3.84 s
        cfg.max_time_ns = (int64_t)4 * HOPS * SLOT_NS + 10000000LL;
        cfg.stop_on_first_rc = true;
        RunResult r = run_sim(&tx, cfg);
        if (r.tentative_ns >= 0) ++burst_tent;
        if (r.connected_ns >= 0) ++burst_conn;
        if (r.first_rc_ns >= 0) ++burst_rc;
    }
    // Every phase that catches any of the 3 syncs (at 0, 1280, 2560 ms) has >= 1276 ms left
    // in the 3.84 s burst, so tentative == connected == first_rc.
    CHECK(burst_tent == burst_conn && burst_conn == burst_rc,
          "3.84s burst mismatch: tent=%u conn=%u rc=%u", burst_tent, burst_conn, burst_rc);
    // Regression count measured with the pinned table and deterministic event ordering.
    CHECK(burst_rc == 3966, "unexpected 3.84s burst phase yield %u/%u",
          burst_rc, tab.cycle_ms);
    printf("v4 ACQ 3.84s burst full phase sweep: %u/%u phases (%.2f%%) tentative/connected/RC "
           "(vs idealized 3968/13435 = 29.53%% zero-TOA opportunity model)\n",
           burst_rc, tab.cycle_ms, 100.0 * burst_rc / tab.cycle_ms);

    // 2c. Sub-millisecond phase sweep (400 offsets, 10 us step across full 4 ms slot)
    //     + all 12 sync-channel visits (start_slot = 1 + 320*k) + 16 UIDs (both IQ parities) + TLM off/1:16.
    unsigned subms_ok = 0;
    for (unsigned us = 0; us < SLOT_US; us += 10) {
        link_t tx;
        // Start right at the 250 Hz dwell exit boundary (phase = dwell - 1) so sub-ms TOA edge is stressed.
        start_rx_in_fast_scan(&tx, us % EDGES, tab, tab.dwell_ms[rate_250()] - 1, true);
        RunConfig cfg;
        cfg.tx_start_offset_ns = (int64_t)us * 1000LL;
        cfg.max_time_ns = 15000LL * 1000000LL;
        cfg.stop_on_first_rc = true;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.first_rc_ns >= 0,
              "sub-ms offset %u us failed to lock", us);
        ++subms_ok;
    }

    unsigned visit_ok = 0;
    for (unsigned k = 0; k < 12; ++k) {
        for (unsigned u = 0; u < EDGES; ++u) {
            for (int tlm = 0; tlm <= 1; ++tlm) {
                link_t tx;
                start_rx_in_fast_scan(&tx, u, tab, (k * 1093u + u * 211u) % tab.cycle_ms, tlm != 0);
                RunConfig cfg;
                cfg.start_slot = 1 + 320 * k;
                cfg.max_time_ns = 15000LL * 1000000LL;
                cfg.stop_on_first_rc = false;
                // Run ~400 ms after lock to exercise hopping & telemetry replies too
                RunResult r = run_sim(&tx, cfg);
                CHECK(r.end_state == connected && r.first_rc_ns >= 0 && r.rc_frames > 20,
                      "visit %u uid %u tlm %d failed: state=%d rc=%u",
                      k, u, tlm, (int)r.end_state, r.rc_frames);
                if (tlm) CHECK(r.dl_sent > 0 && r.dl_valid == r.dl_sent,
                               "invalid downlink on visit %u uid %u: %u/%u", k, u, r.dl_valid, r.dl_sent);
                ++visit_ok;
            }
        }
    }

    // Resume-delay sensitivity check (5 us, 20 us, 50 us between RXdoneISR beginProcessing and first Tock)
    for (int64_t rdelay : {5LL, 20LL, 50LL}) {
        link_t tx;
        boot_rx(&tx, 0, rate_250(), true, false, 0, rdelay);
        RunConfig cfg;
        cfg.max_time_ns = 2500LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.end_timer_state == tim_locked && r.rc_frames > 400,
              "resume_delay %lld us failed: state=%d tim=%d rc=%u",
              (long long)rdelay, (int)r.end_state, (int)r.end_timer_state, r.rc_frames);
    }
    printf("v4 ACQ sub-ms & multi-UID sweep: %u/400 sub-ms edge phases + %u/384 (12 visits x 16 UIDs x TLM off/1:16) + 3 resume delays locked\n",
           subms_ok, visit_ok);
}

// ---- Test 3: Boot with saved initial rate (setupRadio slow-start dwell) ----
static void test_boot_initial_rate() {
    // 3a. Saved rate == 250 Hz: 5x dwell (7,041 ms) catches first sync for every TX phase in [0, 1280) ms.
    int64_t worst_conn_ns = 0;
    for (unsigned tx_delay_ms = 0; tx_delay_ms < 1280; ++tx_delay_ms) {
        link_t tx;
        boot_rx(&tx, 0, rate_250(), true);
        RunConfig cfg;
        cfg.tx_start_offset_ns = (int64_t)tx_delay_ms * 1000000LL;
        cfg.max_time_ns = 3000LL * 1000000LL;
        cfg.stop_on_first_rc = true;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.first_rc_ns >= 0,
              "boot@250Hz tx_delay %u ms failed", tx_delay_ms);
        // Time from TX start to connected should be <= 30 ms (catches slot 1!)
        int64_t since_tx = r.connected_ns - cfg.tx_start_offset_ns;
        CHECK(since_tx >= 0 && since_tx < 40LL * 1000000LL,
              "boot@250Hz tx_delay %u ms took %.2f ms from TX start", tx_delay_ms, since_tx / 1e6);
        worst_conn_ns = std::max(worst_conn_ns, since_tx);
    }

    // 3b. Saved rate == 0 (FLRC 1000 Hz, fresh receiver): slow-start 5x dwell (881 ms),
    //     re-dwells rate 0 for 1x (177 ms) per setupRadio/cycleRfMode, then scans rates 1..5 -> locks on rate 6 (250 Hz).
    link_t tx;
    boot_rx(&tx, 1, 0, true);
    RunConfig cfg;
    cfg.max_time_ns = 6000LL * 1000000LL;
    RunResult r = run_sim(&tx, cfg);
    CHECK(r.end_state == connected && r.end_timer_state == tim_locked && r.final_rate == rate_250(),
          "boot@rate0 failed: state=%d rate=%u", (int)r.end_state, r.final_rate);
    // Rates 0(5x=881) + 0(1x=177) + 1(353) + 2(177) + 3(177) + 4(705) + 5(1058) = 3,528 ms before entering 250 Hz.
    CHECK(r.tentative_ns >= 3528LL * 1000000LL && r.connected_ns < 5000LL * 1000000LL,
          "boot@rate0 timing unexpected: tent=%.2f ms conn=%.2f ms",
          r.tentative_ns / 1e6, r.connected_ns / 1e6);

    printf("v4 ACQ boot initial rate: saved-250Hz 1280/1280 TX delays locked in <=%.2f ms from TX start; "
           "saved-rate0 scanned to 250Hz and locked at %.2f ms (tim_locked at %.2f ms)\n",
           worst_conn_ns / 1e6, r.connected_ns / 1e6, r.tim_locked_ns / 1e6);
}

// ---- Test 4: Clock drift envelope, tim_locked FreqOffset tracking, and foreign sync rejection ----
static void test_clock_drift(const ScanTable &tab) {
    const int32_t drifts[] = {0, 20, -20, 50, -50, 100, -100, 200, -200, 300, -300, 500, -500};
    int64_t peak = 0;
    for (int32_t ppm : drifts) {
        link_t tx;
        // Start mid-scan (rate 5, ~200 ms before 250 Hz) so we test disconnected scan + lock + tracking under drift.
        start_rx_in_fast_scan(&tx, 1, tab, tab.cycle_ms - 200, true, false, ppm);
        RunConfig cfg;
        cfg.max_time_ns = 10000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.end_timer_state == tim_locked && r.lost_count == 0,
              "drift %d ppm failed: state=%d tim=%d lost=%u fo=%d lpf=%d dx=%d",
              ppm, (int)r.end_state, (int)r.end_timer_state, r.lost_count,
              r.final_freq_offset, r.final_lpf_offset, r.final_lpf_dx);
        CHECK(r.dl_sent > 50 && r.dl_valid == r.dl_sent,
              "drift %d ppm downlink error: %u/%u", ppm, r.dl_valid, r.dl_sent);
        // A Tock early by the entire upstream slack would precede RXdone.
        CHECK(r.worst_locked_ns >= 0 && r.worst_locked_ns < PACKET_TO_TOCK_SLACK * 1000LL,
              "drift %d ppm: peak Tock error %lld ns", ppm, (long long)r.worst_locked_ns);
        peak = std::max(peak, r.worst_locked_ns);
    }

    // A foreign sync at the start of the run must be ignored.
    {
        link_t tx;
        boot_rx(&tx, 0, rate_250(), true);
        uint8_t bad_uid[4];
        memcpy(bad_uid, tx.uid, 4);
        bad_uid[3] ^= 0x55;
        RunConfig cfg;
        link_init(&cfg.foreign_link, bad_uid, 4);
        cfg.foreign_link.telemetry = true;
        cfg.foreign_sync_slot = 1; // Slot 1 is foreign -> must stay disconnected until real sync at slot 321!
        cfg.max_time_ns = 3000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.tentative_ns >= 1280LL * 1000000LL && r.end_state == connected && r.lost_count == 0,
              "foreign sync at slot 1 accepted or broke lock: tent=%.2f ms state=%d",
              r.tentative_ns / 1e6, (int)r.end_state);
    }

    printf("v4 ACQ clock drift: 13 simulated offsets from -500 to +500 ppm locked, "
           "peak locked Tock error %.3f us, foreign sync ignored\n", peak / 1000.0);
}

// ---- Test 5: Burst drops, tentative abort, ride-through, disconnect & reacquisition ----
static void test_burst_drops_and_reacquisition(const ScanTable &tab) {
    // 5a. Short burst drops immediately after slot-1 sync while in `tentative`:
    // Include a known failure where the modeled timer gets ahead of RXdone.
    for (int32_t ppm : {0, 50, -50}) {
        for (int64_t drop_ms : {40LL, 200LL, 800LL}) {
            link_t tx;
            boot_rx(&tx, 2, rate_250(), true, false, ppm);
            RunConfig cfg;
            // Drop starts at slot 2 (4 ms) for drop_ms
            cfg.drops.windows.push_back({SLOT_NS, SLOT_NS + drop_ms * 1000000LL});
            // 30 s covers two full scan periods. With 50 ppm drift the
            // gap costs 40 us, larger than the assumed 20 us resume delay.
            cfg.max_time_ns = 30000LL * 1000000LL;
            RunResult r = run_sim(&tx, cfg);
            if (ppm==50 && drop_ms==800) {
                CHECK(r.end_state==tentative && r.connected_ns<0 && !r.rc_frames &&
                      r.tentative_ns>=0 && !r.lost_count, "recheck tentative stall");
                boot_rx(&tx,2,rate_250(),true,false,ppm,50);
                auto later=run_sim(&tx,cfg);
                CHECK(later.end_state==connected && later.first_rc_ns>=0,
                      "50 us timer resume did not recover");
                boot_rx(&tx,2,rate_250(),true,false,ppm);
                cfg.drops.slots={321}; // allow tentative timeout before next sync
                auto skipped=run_sim(&tx,cfg);
                CHECK(skipped.lost_count==1 && skipped.end_state==connected &&
                      skipped.first_rc_ns>=2560000000LL,"missed sync control failed");
                printf("v4 ACQ known stall: +50 ppm, 800 ms loss after sync, 20 us resume: "
                       "no RC in 30 s. First RC at %.3f ms with 50 us resume or %.3f ms "
                       "if slot 321 also dropped.\n",later.first_rc_ns/1e6,skipped.first_rc_ns/1e6);
                continue;
            }
            CHECK(r.tentative_ns >= 0 && r.tentative_ns < 5000000LL &&
                  r.end_state == connected && r.lost_count == 0,
                  "tentative %lld ms drop at %d ppm failed: state=%d lost=%u",
                  (long long)drop_ms, ppm, (int)r.end_state, r.lost_count);
            CHECK(r.connected_ns > SLOT_NS + drop_ms * 1000000LL,
                  "connected before tentative drop ended");
        }
    }

    // 5b. Tentative timeout (> RxLockTimeoutMs = 2,500 ms) -> LostConnection -> reacquire on next sync (slot 961 = 3,840 ms).
    {
        link_t tx;
        boot_rx(&tx, 3, rate_250(), true);
        RunConfig cfg;
        // Catch slot 1 sync, then drop [4 ms, 2,600 ms) -> blanks slot 321 sync (1,280 ms) and triggers abort at ~2,501 ms.
        cfg.drops.windows.push_back({SLOT_NS, 2600LL * 1000000LL});
        cfg.max_time_ns = 5500LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.tentative_ns < 5000000LL && r.lost_count == 1 &&
              r.end_state == connected && r.connected_ns >= 3840LL * 1000000LL &&
              r.connected_ns < 3950LL * 1000000LL,
              "tentative timeout+reacq unexpected: lost=%u state=%d conn=%.2f ms",
              r.lost_count, (int)r.end_state, r.connected_ns / 1e6);
    }

    // 5c. Connected ride-through burst drops (< DisconnectTimeoutMs = 3,000 ms) after tim_locked,
    //     under 0, +-100, +-200 ppm drift (FreqOffset holdover!).
    for (int32_t ppm : {0, 100, -100, 200, -200}) {
        for (int64_t drop_ms : {500LL, 1500LL, 2500LL}) {
            link_t tx;
            boot_rx(&tx, 4, rate_250(), true, false, ppm);
            RunConfig cfg;
            // Let RX reach tim_locked and converge FreqOffset (~4 s), then drop for drop_ms
            cfg.drops.windows.push_back({4000LL * 1000000LL, (4000LL + drop_ms) * 1000000LL});
            cfg.max_time_ns = 9000LL * 1000000LL;
            RunResult r = run_sim(&tx, cfg);
            CHECK(r.end_state == connected && r.lost_count == 0 && r.dl_valid == r.dl_sent,
                  "connected ride-through %lld ms at %d ppm failed: state=%d lost=%u fo=%d",
                  (long long)drop_ms, ppm, (int)r.end_state, r.lost_count, r.final_freq_offset);
        }
    }

    // 5d. Connected disconnect (> DisconnectTimeoutMs = 3,000 ms) + reacquisition:
    //     Compare ALL THREE real upstream regimes!
    //     (i) Short session (< 14.08 s since tentative): stays on 250 Hz after LostConnection, fast reacquire.
    int64_t reacq_short_ms = 0;
    {
        link_t tx;
        start_rx_in_fast_scan(&tx, 5, tab, 0, true, false, 100);
        RunConfig cfg;
        // Connect at ~24 ms; blackout [2,000 ms, 5,200 ms) -> disconnect at ~5,001 ms (< 14,080 ms dwell!)
        cfg.drops.windows.push_back({2000LL * 1000000LL, 5200LL * 1000000LL});
        cfg.max_time_ns = 8000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.lost_count == 1 && r.end_state == connected && r.final_rate == rate_250(),
              "short-session disconnect+reacq failed: lost=%u state=%d rate=%u",
              r.lost_count, (int)r.end_state, r.final_rate);
        // Next normal sync after 5,200 ms is slot 1601 at 6,400 ms (5 * 1,280 ms) -> reacquired < 6,500 ms.
        CHECK(sim.resumed_rc_ns>=6400000000LL && sim.resumed_rc_ns<6500000000LL,
              "first RC after blackout %lld ns",(long long)sim.resumed_rc_ns);
        reacq_short_ms = (sim.resumed_rc_ns+999999)/1000000 - 5200;
        CHECK(r.rc_frames > 700, "short-session reacq too slow: rc=%u", r.rc_frames);
    }

    //     (ii) Long session (> 14.08 s since tentative, lock_on_first_connection = false):
    //          LostConnection does not refresh RFmodeLastCycled, so cycleRfMode immediately steps
    //          to scanIndex (rate 7, 150 Hz) and scans all other 9 rates (~12 s) before returning to 250 Hz!
    unsigned rate_changes_long_unlocked = 0;
    {
        link_t tx;
        start_rx_in_fast_scan(&tx, 5, tab, 0, true, false, 0);
        RunConfig cfg;
        // Connect at ~24 ms, stay connected for 16 s (> 14.08 s), blackout [16,000, 19,200) -> disconnect at ~19,001 ms
        cfg.drops.windows.push_back({16000LL * 1000000LL, 19200LL * 1000000LL});
        cfg.max_time_ns = 35000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        rate_changes_long_unlocked = sim.rate_changes;
        CHECK(r.lost_count == 1 && r.end_state == connected && r.final_rate == rate_250(),
              "long-session unlocked disconnect+reacq failed: lost=%u state=%d rate=%u",
              r.lost_count, (int)r.end_state, r.final_rate);
        // Must have cycled through all 9 other rates + back to 250 Hz (>= 10 rate changes after initial).
        CHECK(rate_changes_long_unlocked >= 11,
              "expected full scan after long-session disconnect, got %u rate changes",
              rate_changes_long_unlocked);
    }

    //     (iii) Long session (> 14.08 s, lock_on_first_connection = true):
    //           GotConnection sets LockRFmode = true, so RX stays locked on 250 Hz and reacquires on first sync!
    unsigned rate_changes_long_locked = 0;
    {
        link_t tx;
        start_rx_in_fast_scan(&tx, 5, tab, 0, true, true, 0);
        RunConfig cfg;
        cfg.drops.windows.push_back({16000LL * 1000000LL, 19200LL * 1000000LL});
        cfg.max_time_ns = 22000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        rate_changes_long_locked = sim.rate_changes;
        CHECK(r.lost_count == 1 && r.end_state == connected && r.final_rate == rate_250(),
              "long-session locked disconnect+reacq failed: lost=%u state=%d rate=%u",
              r.lost_count, (int)r.end_state, r.final_rate);
        // Only initial SetRFLinkRate + LostConnection's SetRFLinkRate (2 total, never left 250 Hz!).
        CHECK(rate_changes_long_locked == 2,
              "lock_on_first_connection left 250 Hz (%u rate changes)", rate_changes_long_locked);
    }

    // 5e. Missed sync on first scan pass -> scans full cycle and locks on second pass.
    {
        link_t tx;
        // Phase 0 enters 250 Hz at t=0; only sync inside [0, 1409) ms is slot 1 (0 ms) and slot 321 (1280 ms).
        // Drop both slot 1 and slot 321 -> RX must scan the other 9 rates and lock on pass 2 (~14,080 ms).
        start_rx_in_fast_scan(&tx, 6, tab, 0, true);
        RunConfig cfg;
        cfg.drops.slots = {1, 321};
        cfg.max_time_ns = 18000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.end_state == connected && r.tentative_ns >= (int64_t)tab.cycle_ms * 1000000LL,
              "missed-sync-pass-1 unexpected: state=%d tent=%.2f ms",
              (int)r.end_state, r.tentative_ns / 1e6);
    }

    // 5f. Three consecutive disconnect/reacquire cycles under +-100 ppm drift + random loss acquisition.
    for (int32_t ppm : {100, -100}) {
        link_t tx;
        boot_rx(&tx, 7, rate_250(), true, true, ppm);
        RunConfig cfg;
        cfg.drops.windows = {
            {3000LL * 1000000LL,  6200LL * 1000000LL},
            {11000LL * 1000000LL, 14200LL * 1000000LL},
            {19000LL * 1000000LL, 22200LL * 1000000LL},
        };
        cfg.max_time_ns = 26000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        CHECK(r.lost_count == 3 && r.end_state == connected && r.end_timer_state == tim_locked &&
              r.dl_valid == r.dl_sent,
              "3-cycle loss/reacq at %d ppm failed: lost=%u state=%d tim=%d",
              ppm, r.lost_count, (int)r.end_state, (int)r.end_timer_state);
    }

    unsigned lossy_ok = 0;
    // Freeze the failing loss sequence from the original sweep independently
    // of how many randomized test cases ran earlier. 839 ms spaces 16 starts
    // across the 13,445 ms scan. Skipped non-channel dwells draw no losses.
    for (unsigned u = 0; u < EDGES; ++u) {
        link_t tx;
        start_rx_in_fast_scan(&tx, u, tab, (u * 839u) % tab.cycle_ms, true, true, (u & 1) ? 100 : -100);
        RunConfig cfg;
        cfg.drops.random_loss_pct = 20;
        if (!u) prng=6292516023813676214ULL;
        const uint64_t before=prng;
        cfg.max_time_ns = 30000LL * 1000000LL;
        RunResult r = run_sim(&tx, cfg);
        if (r.end_state!=connected) {
            CHECK((u==1 || u==5) && r.first_rc_ns<0 && r.end_state==disconnected,
                  "unexpected scan failure at 30 s, UID index %u",u);
            const uint64_t after=prng;
            start_rx_in_fast_scan(&tx, u, tab, (u * 839u) % tab.cycle_ms, true, true, (u & 1) ? 100 : -100);
            prng=before;
            cfg.max_time_ns*=2;
            auto retry=run_sim(&tx,cfg);
            CHECK(retry.end_state==connected && retry.first_rc_ns>30000000000LL &&
                  retry.rc_frames>100 && retry.dl_valid==retry.dl_sent,
                  "extended scan failed at 60 s, UID index %u",u);
            printf("v4 ACQ no RC by 30 s for UID index %u, seed %llu. First RC at %.3f ms\n",
                   u,(unsigned long long)before,retry.first_rc_ns/1e6);
            prng=after;
            continue;
        }
        CHECK(r.end_state == connected && r.rc_frames > 100 && r.dl_valid == r.dl_sent,
              "20%% lossy acquisition uid %u failed: state=%d rc=%u",
              u, (int)r.end_state, r.rc_frames);
        ++lossy_ok;
    }

    CHECK(lossy_ok==14, "recheck fixed 20%% loss cases: %u/16 at 30 s",lossy_ok);
    printf("v4 ACQ burst drops & reacquisition: 8/9 tentative drop cases recovered; "
           "tentative >2500ms aborted & reacquired at 3.84s; connected 500/1500/2500ms rode through at 0/+-100/+-200ppm; "
           "long-session disconnect scanned (%u rate cfgs) vs lock_on_first_connection (%u rate cfgs); "
           "3-cycle reacq at +-100ppm & %u/16 20%%-loss scans locked (short reacq wait <=%lld ms)\n",
           rate_changes_long_unlocked, rate_changes_long_locked, lossy_ok, (long long)reacq_short_ms);
}

int main() {
    ScanTable tab = measure_nominal_fast_scan();
    printf("v4 ACQ nominal SX1280 fast-scan table: %u rates, %u ms cycle (%u ms at 250 Hz, 1 ms loop)\n",
           unsigned(RATE_MAX), tab.cycle_ms, tab.dwell_ms[rate_250()]);
    test_fast_forward_equivalence(tab);
    test_full_phase_sweep(tab);
    test_boot_initial_rate();
    test_clock_drift(tab);
    test_burst_drops_and_reacquisition(tab);
    return 0;
}
