// SPDX-License-Identifier: GPL-3.0-or-later
// Interoperability test: main/link.c packets into ExpressLRS RX firmware code.
#include "harness.h"

// ---- Firmware services used by the functions extracted from rx_main.cpp ----
#define LbtCcaTimerStart()
#define LbtChannelIsClear(x) (x)
#define deferExecutionMicros(...)
#define crsfRCFrameAvailable()
#define servoNewChannelsAvailable()
static struct {
    void (*TXdoneCallback)() = nullptr;
    WORD_ALIGNED_ATTR uint8_t sent[sizeof(OTA_Packet_s)];
    unsigned count = 0;
    uint32_t reg = 0;
    void TXnb(uint8_t *d, bool, uint8_t *, SX12XX_Radio_Number_t) { memcpy(sent, d, 8); ++count; }
    void SetFrequencyReg(uint32_t f, SX12XX_Radio_Number_t, bool) { reg = f; }
    SX12XX_Radio_Number_t GetStrongestReceivingRadio() { return SX12XX_Radio_1; }
} mockRadio;
static struct {
    uint8_t GetModelId() { return 0xff; }   // model match off
    uint8_t GetSerialProtocol() { return PROTOCOL_CRSF; }
    void SetSerialProtocol(uint8_t) {}
    void SetAntennaMode(uint8_t) {}
    uint8_t GetPowerOnCounter() { return 0; }
    void SetPowerOnCounter(uint8_t) {}
    void SetRateInitialIdx(uint8_t) {}
    bool GetForceTlmOff() { return false; }
} config;
static struct {
    void reset() {} void init(int) {} void add() {}
    bool currentIsSet() { return true; }
    unsigned getCount() { return 1; }
    int8_t mean() { return -13; }
    int8_t previousMean() { return 0; }
} PFDloop, LPF_Offset, SnrMean, LQCalcDVDA;
static StubbornSender DataDlSender, TelemetrySender;
static StubbornReceiver DataUlReceiver, MspReceiver;
static FIFO<AP_MAX_BUF_LEN> apInputBuffer;
struct SerialAirPort { FIFO<AP_MAX_BUF_LEN> apInputBuffer; bool isTlmQueued() { return false; } };
static void *serialIO;
static uint32_t LastSyncPacket, RFmodeLastCycled;
static int32_t PfdPrevRawOffset;
static uint8_t ExpressLRS_nextAirRateIndex, antenna, NextTelemetryType,
               telemetryBurstCount, telemetryBurstMax, protocolBeforeMavlink;
static int8_t SwitchModePending;
static bool telemBurstValid, geminiMode, alreadyFHSS, alreadyTLMresp;
static RXtimerState_e RXtimerState;

#define Radio mockRadio
#include "rx_main.inc"   // verbatim function bodies, see scripts/upstream_test.sh
#undef Radio

// One receiver timer period, in the order of upstream's ISRs.
static void tick() {
#if ELRS == 4
    OtaNonce++;             // HWtimerCallbackTock
    HandleFHSS();
    HandleSendDataDl();
    alreadyTLMresp = false; // HWtimerCallbackTick
#else
    HandleFHSS();           // RXdoneISR, or HWtimerCallbackTock on a missed packet
    OtaNonce++;             // HWtimerCallbackTick
    alreadyFHSS = false;
#endif
}

static void power_on(link_t *l, unsigned n) {
    set_uid(n, l);
    connectionState = disconnected;
    connectionHasModelMatch = false;
    SwitchModePending = 0;
    ExpressLRS_currTlmDenom = 1;
    ExpressLRS_nextAirRateIndex = 0xff;
    // A receiver knows neither value until it hears a sync packet.
    OtaNonce = rnd();
    FHSSsetCurrIndex(rnd());
    alreadyFHSS = alreadyTLMresp = false;
}

static bool hear_sync(uint8_t *d) {
    OTA_Packet_s *p = (OTA_Packet_s *)d;
    if (!OtaValidatePacketCrc(p) || p->std.type != PACKET_TYPE_SYNC) return false;
    return ProcessRfPacket_SYNC(0, &p->std.sync);
}

// Cold acquisition from one sync packet, then a full session with random packet loss.
static void sessions(unsigned uids, bool early=false, bool band=false) {
    unsigned long received = 0, lost = 0, foreign = 0;
    for (unsigned u = 0; u < uids; ++u) {
        link_t l, other;
        power_on(&l, u);
        l.early_sync = early;
        l.band_sync = band;
        l.telemetry = early || band || (ELRS == 4 && (u & 1));
        rc_t rc;
        any_rc(&rc);
        // Join at any of the 12 sync visits within the 256-hop nonce period.
        unsigned start = (early || band) ? 1 : 1 + 320 * (rnd() % 12);
        WORD_ALIGNED_ATTR uint8_t d[sizeof(OTA_Packet_s)];
        // A sync for a different bound UID must not connect.
        uint8_t uid[4];
        memcpy(uid, UID + 2, 4);
        uid[2] ^= 1 + rnd() % 255;
        link_init(&other, uid, ELRS);
        packet(&other, start, &rc, d);
        CHECK(!hear_sync(d) && connectionState == disconnected, "foreign sync accepted");
        ++foreign;

        packet(&l, start, &rc, d);
        CHECK(hear_sync(d), "uid %s: sync at slot %u rejected: %s", uid_text(), start, hex8(d));
        CHECK(connectionState == tentative && connectionHasModelMatch, "model match");
        CHECK(!SwitchModePending, "Wide mode not announced");
        CHECK(ExpressLRS_nextAirRateIndex == rate_250(), "announced rate");
        CHECK(ExpressLRS_currTlmDenom == (l.telemetry ? 16 : 1), "announced telemetry ratio");
        mockRadio.reg = FHSSgetInitialFreq();
        check_freq(mockRadio.reg, channel(&l, start), start);
        connectionState = connected;  // GotConnection() is timer-lock logic, outside link.c

        uint32_t held[CHANNELS];
        bool seen[CHANNELS] = {};
        for (unsigned slot = start + 1; slot <= start + 4 * HOPS + 256; ++slot) {
            tick();
            CHECK(OtaNonce == (uint8_t)slot, "nonce");
            check_freq(mockRadio.reg, channel(&l, slot), slot);
            if (l.telemetry && slot % 16 == 0) continue;
            if (rnd() % 10 == 0) { ++lost; continue; }
            for (auto &c : rc.ch) c = any_channel();
            l.ack = ELRS == 4 && (rnd() & 1);
            packet(&l, slot, &rc, d);
            OTA_Packet_s *p = (OTA_Packet_s *)d;
            uint8_t type = d[0] & 3;
            CHECK(OtaValidatePacketCrc(p), "uid %s slot %u CRC rejected", uid_text(), slot);
            ++received;
            if (type == PACKET_TYPE_SYNC) {
                CHECK(!ProcessRfPacket_SYNC(0, &p->std.sync) && connectionState == connected,
                      "receiver lost alignment at slot %u", slot);
                continue;
            }
            CHECK(type == PACKET_TYPE_RCDATA, "type");
#if ELRS == 4
            bool ack = OtaUnpackChannelData(p, ChannelData);
            CHECK(ack == l.ack, "ack at slot %u", slot);
            CHECK(isArmed == (rc.ch[4] > CRSF_CHANNEL_VALUE_MID), "arm");
#else
            OtaUnpackChannelData(p, ChannelData, ExpressLRS_currTlmDenom);
            CHECK(ChannelData[4] == (rc.ch[4] > CRSF_CHANNEL_VALUE_MID ? CRSF_CHANNEL_VALUE_2000
                                     : CRSF_CHANNEL_VALUE_1000), "CH5");
#endif
            for (int i = 0; i < 4; ++i) {
                int want = constrain(rc.ch[i], STD_MIN, STD_MAX), got = ChannelData[i];
                // 1639 input steps share 1023 codes, so each decode is within one step.
                CHECK(abs(want - got) <= 1, "CH%d sent %d received %d", i + 1, want, got);
                CHECK((want != STD_MIN && want != STD_MAX) || want == got, "CH%d endpoint", i + 1);
            }
            unsigned sw = ((slot & 7) + ((slot >> 3) & 1)) % 8;
            if (sw < 7) {
                int want = constrain(rc.ch[5 + sw], CRSF_CHANNEL_VALUE_1000, CRSF_CHANNEL_VALUE_2000);
                int got = ChannelData[5 + sw], bins = ELRS == 4 ? 64 : 128;
                // Floor to a bin, spread over bins-1: under one output step each way.
                CHECK(abs(want - got) <= 1601 / (bins - 1) + 1, "CH%u sent %d received %d",
                      sw + 6, want, got);
                CHECK((want != CRSF_CHANNEL_VALUE_1000 && want != CRSF_CHANNEL_VALUE_2000)
                      || want == got, "CH%u endpoint", sw + 6);
                held[5 + sw] = got;
                seen[5 + sw] = true;
            }
            // A packet must update only its own switch.
            for (int i = 5; i < 12; ++i)
                CHECK(!seen[i] || ChannelData[i] == held[i], "CH%d changed at slot %u", i + 1, slot);
        }
        for (int i = 5; i < 12; ++i) CHECK(seen[i], "CH%d never sent", i + 1);
    }
    printf("v%d RX sessions: %u %s, %lu packets decoded, %lu dropped, %lu foreign syncs ignored\n",
           ELRS, uids, (early || band) ? "joins at slot 1 with additional syncs" : "cold starts",
           received, lost, foreign);
}

#if ELRS == 4
// Deliberately tune the mock radio to each off-channel sync, then lose the
// receiver's hop counter. This isolates ProcessRfPacket_SYNC from scanning.
static void pretuned_syncs(unsigned uids, bool band=false) {
    unsigned joins=0;
    for (unsigned u=0; u<uids; ++u) {
        link_t l;
        set_uid(u,&l);
        l.telemetry=true; l.early_sync=!band; l.band_sync=band;
        rc_t rc={};
        for (unsigned slot=5; slot<960; ++slot) {
            if (band) {
                int offset_khz=1000*(int(FHSSsequence[slot/4])-40)+400;
                if (slot%4!=2 || slot%16==14 || !(slot/4%80) || abs(offset_khz)>=7450) continue;
            } else if (slot>=320 || (slot-5)%32) continue;
            connectionState=disconnected;
            connectionHasModelMatch=false;
            OtaNonce=0;
            SwitchModePending=0;
            ExpressLRS_currTlmDenom=1;
            FHSSsetCurrIndex(slot/4-1);
            mockRadio.reg=FHSSgetNextFreq();
            check_freq(mockRadio.reg,channel(&l,slot),slot);
            FHSSsetCurrIndex(0);
            WORD_ALIGNED_ATTR uint8_t d[sizeof(OTA_Packet_s)];
            packet(&l,slot,&rc,d);
            CHECK(hear_sync(d) && connectionState==tentative && connectionHasModelMatch,
                  "pre-tuned sync slot %u",slot);
            CHECK(FHSSgetCurrIndex()==slot/4 && OtaNonce==(uint8_t)slot &&
                  ExpressLRS_currTlmDenom==16, "pre-tuned sync fields");
            ++joins;
        }
    }
    printf("v4 RX pre-tuned to each extra sync: %u accepted, no scan simulated\n",joins);
}

#include "elrs4_ota.h"
// Upstream StubbornSender -> HandleSendDataDl -> the bench's validation and
// reassembly (valid_downlink + elrs4_process_dl_packet_nonce, as in
// main/telemetry.c) -> packet() ack bit -> upstream ConfirmCurrentPayload.
static void acknowledgements(unsigned uids) {
    unsigned long delivered = 0, replies = 0, dropped = 0;
    GENERIC_CRC8 crc(CRSF_CRC_POLY);
    for (unsigned u = 0; u < uids; ++u) {
        // Loss percentage in each direction.
        const unsigned loss = u % 4 * 10;
        link_t l;
        power_on(&l, u);
        l.telemetry = true;
        rc_t rc;
        any_rc(&rc);
        WORD_ALIGNED_ATTR uint8_t d[sizeof(OTA_Packet_s)];
        packet(&l, 1, &rc, d);
        CHECK(hear_sync(d), "sync");
        connectionState = connected;
        DataDlSender.ResetState();
        DataUlReceiver.ResetState();
        NextTelemetryType = PACKET_TYPE_LINKSTATS;
        telemBurstValid = false;
        updateTelemetryBurst();
        elrs4_tx_state_t bench;
        elrs4_tx_init(&bench, UID, ELRS4_TLM_1_16);
        StubbornReceiver oracle;
        uint8_t assembled[ELRS4_CRSF_MAX_FRAME];
        oracle.setMaxPackageIndex(ELRS4_DATA_DL_MAX_PACKAGES);
        oracle.SetDataToReceive(assembled, sizeof(assembled));
        uint8_t message[ELRS4_CRSF_MAX_FRAME];
        unsigned length = 0, got = 0, started = 0;
        // 4 * 960 slots is 240 replies, about 15 s of air time.
        for (unsigned slot = 2; slot <= 4 * 4 * HOPS; ++slot) {
            if (!DataDlSender.IsActive()) {
                CHECK(got == started, "uid %s loss %u%% slot %u: sender finished message %u, bench holds %u",
                      uid_text(), loss, slot, started, got);
                length = 4 + rnd() % (ELRS4_CRSF_MAX_FRAME - 3);
                message[0] = CRSF_SYNC_BYTE;
                message[1] = length - 2;
                for (unsigned i = 2; i < length - 1; ++i) message[i] = rnd();
                message[length - 1] = crc.calc(message + 2, length - 3);
                DataDlSender.SetDataToTransmit(message, length);
                ++started;
            }
            unsigned before = mockRadio.count;
            tick();
            bool reply = slot % 16 == 0;
            CHECK(mockRadio.count - before == reply, "reply schedule at slot %u", slot);
            if (reply) {
                ++replies;
                if (rnd() % 100 < loss) { ++dropped; continue; }
                CHECK(valid_downlink(&l, slot, mockRadio.sent), "reply rejected at slot %u", slot);
                uint8_t frame[ELRS4_CRSF_MAX_FRAME], n;
                CHECK(elrs4_process_dl_packet_nonce(&bench, mockRadio.sent, slot, frame, &n), "bench");
                OTA_Packet4_s *p = (OTA_Packet4_s *)mockRadio.sent;
                if (p->type == PACKET_TYPE_LINKSTATS)
                    oracle.ReceiveData(p->data_dl.packageIndex, p->data_dl.ul_link_stats.payload,
                                       sizeof(p->data_dl.ul_link_stats.payload));
                else oracle.ReceiveData(p->data_dl.packageIndex, p->data_dl.payload,
                                        sizeof(p->data_dl.payload));
                CHECK(bench.dl_rx.telemetry_confirm == oracle.GetCurrentConfirm(),
                      "uid %s slot %u loss %u%%: confirm bit differs from StubbornReceiver, packet %s",
                      uid_text(), slot, loss, hex8(mockRadio.sent));
                CHECK((n != 0) == oracle.HasFinishedData(), "completion at slot %u", slot);
                if (n) {
                    CHECK(n == length && !memcmp(frame, message, n)
                          && !memcmp(assembled, message, n), "message %u damaged", started);
                    ++got;
                    ++delivered;
                    CHECK(got == started, "message %u delivered twice", started);
                    oracle.Unlock();
                }
                l.ack = bench.dl_rx.telemetry_confirm;
                continue;
            }
            packet(&l, slot, &rc, d);
            if (rnd() % 100 < loss) { ++dropped; continue; }
            OTA_Packet_s *p = (OTA_Packet_s *)d;
            CHECK(OtaValidatePacketCrc(p), "uplink CRC");
            if (p->std.type == PACKET_TYPE_RCDATA) ProcessRfPacket_RC(p);
        }
        // The sender borrows message storage. End any partial transfer before it expires.
        DataDlSender.ResetState();
        CHECK(got > 5, "uid %s: only %u messages at %u%% loss", uid_text(), got, loss);
    }
    printf("v4 ack loop: %lu CRSF messages intact over %lu replies, %lu packets dropped\n",
           delivered, replies, dropped);
}
#endif

#if ELRS == 4
// Deliberately idealized scan model. Read the actual SX1280 table and
// use the nominal dwell formula in rx_main.cpp, without loop overhead.
// Exposure to a sync opportunity alone cannot establish connection.
static void scan_model() {
    unsigned cycle = 0, dwell = 0;
    for (unsigned i=0; i<RATE_MAX; ++i) {
        const auto *rate = get_elrs_airRateConfig(i);
        unsigned ms = 11u * FHSSgetChannelCount() * rate->FHSShopInterval * rate->interval / 10000;
        cycle += ms;
        if (i == rate_250()) dwell = ms;
    }
    CHECK(cycle > dwell && dwell > 0, "missing scan table");
    link_t link;
    power_on(&link,0);
    uint8_t bytes[8];
    rc_t channels = {};
    unsigned visible = 0;
    // Rotate the scan so the dwell at the target rate starts at phase 0.
    for (unsigned phase=0;phase<cycle;phase++) {
        for (unsigned n=1;n<=4*HOPS;n++) {
            if (n%4 != 1 || channel(&link,n)!=link.hop[0]) continue;
            packet(&link,n,&channels,bytes);
            if ((bytes[0]&3)==2 && (phase+(n-1)*SLOT_US/1000)%cycle<dwell) {
                ++visible;
                break;
            }
        }
    }
    const auto *perf=get_elrs_RFperfParams(rate_250());
    printf("v4 nominal SX1280 scan: %u rates, %u ms cycle, %u ms at 250 Hz, %u/%u starting phases see sync, disconnect after >%u ms, tentative timeout >%u ms\n",
           unsigned(RATE_MAX),cycle,dwell,visible,cycle,perf->DisconnectTimeoutMs,perf->RxLockTimeoutMs);
}
#endif

int main() {
    set_rate();
    sessions(256);
#if ELRS == 4
    DataDlSender.setMaxPackageIndex(ELRS4_DATA_DL_MAX_PACKAGES);
    DataUlReceiver.setMaxPackageIndex(ELRS_MSP_MAX_PACKAGES);
    acknowledgements(256);
    scan_model();
    puts("Early sync experiment");
    sessions(256,true);
    puts("Search-band sync experiment");
    sessions(256,false,true);
    pretuned_syncs(256);
    pretuned_syncs(256,true);

    link_t observed;
    set_uid(1,&observed);
    CHECK(FHSSsequence[2908/4%240]==38,"unexpected hop");
    OtaNonce = uint8_t(2908);
    OTA_Packet_s bad = {};
    memcpy(&bad,observed_2908,8);
    CHECK(OtaValidatePacketCrc(&bad),"fixture mismatch should pass OTA CRC");
    isArmed = false;
    bool ack = OtaUnpackChannelData(&bad,ChannelData);
    CHECK(ack && isArmed && ChannelData[2]>CRSF_CHANNEL_VALUE_MID,"wrong decode of slot 2908");
    puts("v4 RX accepted CRC and unpacked arm high at slot 2908");
#endif
}
