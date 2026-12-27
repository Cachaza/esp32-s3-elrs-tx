// SPDX-License-Identifier: GPL-3.0-or-later
// Differential test: ExpressLRS TX firmware code against main/link.c.
#include "harness.h"

// ---- Firmware services used by the functions extracted from tx_main.cpp ----
typedef bool boolean;
#define LbtIsEnabled false
#define LbtCcaTimerStart()
#define switchDiversityAntennas()
#define DynamicPower_TelemetryUpdate(x) ((void)(x))
#define DYNPOWER_UPDATE_MISSED 0
#define injectBackpackPanTiltRollData(x) ((void)(x))
static struct {
    WORD_ALIGNED_ATTR uint8_t RXdataBuffer[16], RXdataBufferSecond[16];
    bool hasSecondRadioGotData = false;
    int8_t LastPacketSNRRaw = 0, LastPacketRSSI = 0, LastPacketRSSI2 = 0;
    bool isFirstRxIrq = false;
    uint8_t sent[8];
    unsigned count = 0;
    uint32_t reg = 0;
    void TXnb(uint8_t *d, SX12XX_Radio_Number_t) { memcpy(sent, d, 8); ++count; }
    void TXnb(uint8_t *d, bool, uint8_t *, SX12XX_Radio_Number_t r) { TXnb(d, r); }
    void SetFrequencyReg(uint32_t f, SX12XX_Radio_Number_t, bool) { reg = f; }
    void RXnb() {}
    void CheckForSecondPacket() {}
    void GetLastPacketStats() {}
    SX12XX_Radio_Number_t GetStrongestReceivingRadio() { return SX12XX_Radio_1; }
    SX12XX_Radio_Number_t GetProcessingPacketRadio() { return SX12XX_Radio_1; }
} mockRadio;
static struct {
    expresslrs_tlm_ratio_e tlm = TLM_RATIO_NO_TLM;
    uint8_t GetSwitchMode() { return smWideOr8ch; }
    uint8_t GetRate() { return rate_250(); }
    uint8_t GetTlm() { return tlm; }
    uint8_t GetLinkMode() { return TX_NORMAL_MODE; }
    uint8_t GetAntennaMode() { return TX_RADIO_MODE_ANT_1; }
    void SetAntennaMode(uint8_t) {}
    bool GetModelMatch() { return false; }
} config;
static struct {
    uint32_t GetRCdataLastRecv() { return 0; }
    void JustSentRFpacket() {}
    bool IsArmed() { return CRSF_to_BIT(ChannelData[4]); }
} mockHandset, *handset = &mockHandset;
static struct { uint8_t modelId = 0; } crsfTransmitter;
struct CRSFHandset { static uint8_t getModelID() { return 0; } };
static struct {
    void add() {} void inc() {}
    uint8_t getLQ() { return 0; }
    bool currentIsSet() { return true; }
} LqTQly, LQCalc;
static StubbornSender DataUlSender, MspSender;
static StubbornReceiver DataDlReceiver, TelemetryReceiver;
#if ELRS == 4
#define DL_RECEIVER DataDlReceiver
#else
#define DL_RECEIVER TelemetryReceiver
#endif
static FIFO<AP_MAX_BUF_LEN> apInputBuffer, apOutputBuffer;
static bool inGeminiMode() { return false; }
static uint8_t syncSpamCounter, syncSpamCounterAfterRateChange, BindingSendCount;
static enum { stbIdle, stbRequested, stbBoosting } syncTelemBoostState = stbIdle;
static uint32_t SyncPacketLastSent, LastTLMpacketRecv_Ms, LastTLMpacketRecvMillis;
static bool commitInProgress, busyTransmitting, NextPacketIsDataUl, NextPacketIsMspData;
static TxTlmRcvPhase_e TelemetryRcvPhase = ttrpTransmitting;

#define Radio mockRadio
#include "tx_main.inc"   // verbatim function bodies, see scripts/upstream_test.sh
#undef Radio

#if ELRS == 4
#include "elrs4_ota.h"
static GENERIC_CRC8 crsf_crc(CRSF_CRC_POLY);
struct CRSFRouter {
    void SetHeaderAndCrc(crsf_header_t *, crsf_frame_type_e, uint8_t);
    void makeLinkStatisticsPacket(crsf_header_t *);
};
#include "CRSFRouter.inc"
#endif

static void begin_link(link_t *l, unsigned n) {
    set_uid(n, l);
    // Same start as a freshly booted module: nonce 0, hop 0, on the sync channel.
    OtaNonce = 0;
    mockRadio.reg = FHSSgetInitialFreq();
    TelemetryRcvPhase = ttrpTransmitting;
    DL_RECEIVER.ResetState();
    connectionState = disconnected;
    ExpressLRS_currTlmDenom = TLMratioEnumToValue(config.tlm);
    STATS.uplink_TX_Power = 0;   // link.c always reports unavailable power
}

// Run timerCallback -> SendRCdataToRF -> TXdoneISR and compare every slot.
static unsigned long schedule(unsigned uids, bool early=false, bool band=false) {
    unsigned long sent = 0, syncs = 0, quiet = 0;
    enum { RUN = 2 * 4 * HOPS + 256 };  // two hop cycles and eight nonce wraps
    for (unsigned u = 0; u < uids; ++u) for (int tlm = early || band; tlm <= (ELRS == 4); ++tlm) {
        config.tlm = tlm ? TLM_RATIO_1_16 : TLM_RATIO_NO_TLM;
        link_t l;
        begin_link(&l, u);
        l.telemetry = tlm;
        l.early_sync = early;
        l.band_sync = band;
        for (unsigned slot = 1; slot <= RUN; ++slot) {
            rc_t rc;
            any_rc(&rc);
#if ELRS == 4
            isArmed = CRSF_to_BIT(ChannelData[4]);  // CH5 arming, TXModuleEndpoint.cpp
            // The confirm bit has its own closed-loop test in rx.cpp.
            uint8_t one = 0;
            if (rnd() & 1) DataDlReceiver.ReceiveData(ELRS4_DATA_DL_MAX_PACKAGES, &one, 1);
            l.ack = DataDlReceiver.GetCurrentConfirm();
#endif
            // link.c chooses to sync on slot 1 of each sync-channel visit. Ask upstream
            // for one sync there through its own rate-change path. millis() is frozen,
            // so its periodic path stays idle.
            if (slot % 4 == 1) syncSpamCounterAfterRateChange = 1;
            // Request exactly the experimental sync slots via the upstream
            // immediate-sync path. This tests packet equivalence, not its policy.
            if (early && slot >= 5 && slot <= 293 && (slot-5)%32==0) syncSpamCounter = 1;
            int offset_khz = 1000 * (int(FHSSsequence[(slot/4)%240])-40) + 400;
            if (band && slot<960 && slot%4==2 && slot%16!=14 && (slot/4)%80 &&
                abs(offset_khz)<7450) syncSpamCounter = 1;
            unsigned before = mockRadio.count;
            timerCallback();
            CHECK(OtaNonce == (uint8_t)slot, "nonce");
            CHECK(FHSSsequence[FHSSgetCurrIndex()] == channel(&l, slot), "hop at slot %u", slot);
            check_freq(mockRadio.reg, channel(&l, slot), slot);
            bool listen = tlm && slot % 16 == 0;
            CHECK((mockRadio.count - before == 1) == !listen, "transmission at slot %u", slot);
            if (listen) { ++quiet; continue; }
            uint8_t got[8];
            packet(&l, slot, &rc, got);
            CHECK(!memcmp(got, mockRadio.sent, 8), "uid %s slot %u tlm %d: link.c %s upstream %s",
                  uid_text(), slot, tlm, hex8(got), hex8(mockRadio.sent));
            syncs += (got[0] & 3) == PACKET_TYPE_SYNC;
            ++sent;
            TXdoneISR();
        }
    }
    printf("v%d TX schedule: %lu packets byte-exact (%lu sync), %lu listening slots, %u UIDs\n",
           ELRS, sent, syncs, quiet, uids);
    return sent;
}

static void hop_tables(unsigned uids) {
    for (unsigned u = 0; u < uids; ++u) {
        link_t l;
        set_uid(u, &l);
        CHECK(FHSSgetSequenceCount() == HOPS, "sequence length");
        CHECK(!memcmp(l.hop, FHSSsequence, HOPS), "hop table for uid %s", uid_text());
    }
    printf("v%d hop tables: %u UIDs identical\n", ELRS, uids);
}

// Every 11-bit value through every channel this mode carries.
static void sweep() {
    link_t l;
    begin_link(&l, 0);
    unsigned long tested = 0;
    for (unsigned nonce = 0; nonce < 16; ++nonce) for (unsigned ack = 0; ack <= (ELRS == 4); ++ack)
    for (unsigned v = 0; v < 2048; ++v) for (unsigned at = 0; at < CHANNELS; ++at) {
        unsigned slot = 4 + nonce;  // not a sync visit
        rc_t rc;
        for (int i = 0; i < CHANNELS; ++i) ChannelData[i] = rc.ch[i] = i == (int)at ? v : 992;
        OTA_Packet_s want = {};
        OtaNonce = slot;
        l.ack = ack;
#if ELRS == 4
        isArmed = CRSF_to_BIT(ChannelData[4]);
        OtaPackChannelData(&want, ChannelData, ack);
#else
        OtaPackChannelData(&want, ChannelData, ack, 1);
#endif
        OtaGeneratePacketCrc(&want);
        uint8_t got[8];
        packet(&l, slot, &rc, got);
        CHECK(!memcmp(got, &want, 8), "CH%u=%u nonce %u ack %u: link.c %s upstream %s",
              at + 1, v, slot, ack, hex8(got), hex8(&want));
        ++tested;
    }
    printf("v%d channel sweep: %lu encodings byte-exact\n", ELRS, tested);
}

// Frames built with upstream's channel struct and CRC8, read by link.c.
static void handset_frames() {
    GENERIC_CRC8 crc(CRSF_CRC_POLY);
    parser_t p = {};
    rc_t out;
    enum { FRAMES = 20000 };
    for (unsigned n = 0; n < FRAMES; ++n) {
        crsf_channels_t c = {};
        uint16_t v[16];
        for (auto &x : v) x = any_channel();
        c.ch0 = v[0]; c.ch1 = v[1]; c.ch2 = v[2]; c.ch3 = v[3]; c.ch4 = v[4]; c.ch5 = v[5];
        c.ch6 = v[6]; c.ch7 = v[7]; c.ch8 = v[8]; c.ch9 = v[9]; c.ch10 = v[10]; c.ch11 = v[11];
        c.ch12 = v[12]; c.ch13 = v[13]; c.ch14 = v[14]; c.ch15 = v[15];
        uint8_t f[RC_LEN] = {CRSF_ADDRESS_CRSF_TRANSMITTER, CRSF_FRAME_SIZE(sizeof(c)),
                             CRSF_FRAMETYPE_RC_CHANNELS_PACKED};
        static_assert(sizeof(c) + 4 == RC_LEN, "RC frame length");
        memcpy(f + 3, &c, sizeof(c));
        f[25] = crc.calc(f + 2, 23);
        bool bad = n % 8 == 7;
        if (bad) f[3 + rnd() % 23] ^= 1 << rnd() % 8;
        for (unsigned i = 0; i < RC_LEN; ++i)
            CHECK(crsf_push(&p, f[i], &out) == (i == RC_LEN - 1 && !bad), "frame %u byte %u", n, i);
        if (bad) p = {};
        else CHECK(!memcmp(out.ch, v, sizeof(v)), "frame %u channels", n);
    }
    printf("v%d handset frames: %u parsed or rejected as expected\n", ELRS, FRAMES);
#if ELRS == 4
    // TXModuleEndpoint.cpp accepts a trailing status byte. Arming is
    // deliberately disabled in the bench application regardless of the byte.
    uint8_t f[RC_MAX] = {CRSF_ADDRESS_CRSF_TRANSMITTER, CRSF_FRAME_SIZE(sizeof(crsf_channels_t) + 1),
                         CRSF_FRAMETYPE_RC_CHANNELS_PACKED};
    for (unsigned status=0; status<256; status++) {
        f[25] = status;
        f[26] = crc.calc(f + 2, 24);
        for (int bad=0;bad<=1;bad++) {
            f[25] ^= bad;
            for (unsigned i=0;i<sizeof(f);i++)
                CHECK(crsf_push(&p,f[i],&out)==(!bad && i==26), "status %u byte %u",status,i);
            if (!bad) for (auto v:out.ch) CHECK(!v,"unexpected channel %u",v);
        }
    }
    puts("v4 extended CRSF: 256 status bytes accepted and 256 corrupted frames rejected");
#endif
}

#if ELRS == 4
// valid_downlink() against OtaValidatePacketCrc for every type and nonce, with
// single-bit damage, then crsf_stats() against upstream's handset frame.
static void downlink(unsigned uids) {
    unsigned long good = 0, rejected = 0, frames = 0;
    for (unsigned u = 0; u < uids; ++u) {
        link_t l;
        begin_link(&l, u);
        STATS.rf_Mode = ExpressLRS_currAirRate_Modparams->enum_rate;
        for (unsigned nonce = 0; nonce < 256; ++nonce) for (unsigned type = 0; type < 4; ++type) {
            WORD_ALIGNED_ATTR uint8_t raw[sizeof(OTA_Packet_s)];
            for (auto &b : raw) b = rnd();
            raw[0] = type;
            OtaNonce = nonce;
            OtaGeneratePacketCrc((OTA_Packet_s *)raw);
            for (int flip = -1; flip < 64; ++flip) {
                uint8_t d[8];
                memcpy(d, raw, 8);
                if (flip >= 0) d[flip / 8] ^= 1 << flip % 8;
                WORD_ALIGNED_ATTR uint8_t check[sizeof(OTA_Packet_s)];
                memcpy(check, d, 8);
                // Upstream has no downlink handler for types 2 and 3.
                bool want = OtaValidatePacketCrc((OTA_Packet_s *)check) && (d[0] & 3) < 2;
                CHECK(valid_downlink(&l, nonce, d) == want, "uid %s nonce %u bit %d %s",
                      uid_text(), nonce, flip, hex8(d));
                want ? ++good : ++rejected;
            }
            OtaNonce = nonce + 1 + rnd() % 255;
            CHECK(!valid_downlink(&l, OtaNonce, raw) || type > 1, "stale nonce accepted");
            if (type) continue;
            OtaNonce = nonce;
            memcpy(mockRadio.RXdataBuffer, raw, 8);
            CHECK(ProcessDownlinkPacket(SX12xxDriverCommon::SX12XX_RX_OK), "upstream rejected");
            uint8_t want[14], got[14];
            CRSFRouter().makeLinkStatisticsPacket((crsf_header_t *)want);
            crsf_stats(raw, got);
            for (int i = 0; i < 14; ++i)
                CHECK(got[i] == want[i], "stats byte %d: link.c %02x upstream %02x from %s",
                      i, got[i], want[i], hex8(raw));
            ++frames;
        }
    }
    printf("v4 downlink: %lu accepted and %lu rejected as upstream, %lu handset stats frames equal\n",
           good, rejected, frames);
}
#endif

int main() {
    set_rate();
    DataUlSender.setMaxPackageIndex(ELRS_MSP_MAX_PACKAGES);
    MspSender.setMaxPackageIndex(ELRS_MSP_MAX_PACKAGES);
#if ELRS == 4
    DL_RECEIVER.setMaxPackageIndex(ELRS4_DATA_DL_MAX_PACKAGES);
    downlink(64);
#else
    DL_RECEIVER.setMaxPackageIndex(ELRS4_TELEMETRY_MAX_PACKAGES);
#endif
    hop_tables(20000);
    sweep();
    handset_frames();
    schedule(256);
#if ELRS == 4
    puts("Early sync experiment");
    schedule(256,true);
    puts("Search-band sync experiment");
    schedule(256,false,true);

    // Independent of the bench input, legal Wide values can encode the
    // unexpected trace bytes exactly. This does not identify their source.
    link_t observed;
    begin_link(&observed,1);
    OtaNonce = uint8_t(2908);
    ChannelData[0]=954; ChannelData[1]=1510; ChannelData[2]=1044;
    ChannelData[3]=1375; ChannelData[4]=1792; ChannelData[10]=1055;
    isArmed = CRSF_to_BIT(ChannelData[4]);
    OTA_Packet_s legal = {};
    OtaPackChannelData(&legal,ChannelData,true);
    OtaGeneratePacketCrc(&legal);
    CHECK(!memcmp(&legal,observed_2908,8),"unexpected Wide encoding %s",hex8(&legal));
    puts("v4 TX reproduced the rejected slot 2908 bytes from legal inputs");
#endif
}
