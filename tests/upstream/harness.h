// SPDX-License-Identifier: GPL-3.0-or-later
// Shared host environment for ExpressLRS source compiled as firmware code
// (TARGET_TX or TARGET_RX, never UNIT_TEST).
#pragma once
#include "targets.h"
#include "common.h"
#include "OTA.h"
#include "FHSS.h"
#include "stubborn_sender.h"
#include "stubborn_receiver.h"
#include "options.h"
extern "C" {
#include "link.h"
}
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifndef ELRS
#error "ELRS must be 3 or 4"
#endif
static_assert(OTA_VERSION_ID == ELRS, "wrong upstream tree");
#if ELRS == 4
#define STD_MIN CRSF_CHANNEL_VALUE_STD_MIN
#define STD_MAX CRSF_CHANNEL_VALUE_STD_MAX
#define STATS linkStats
#else
#define STD_MIN CRSF_CHANNEL_VALUE_MIN
#define STD_MAX CRSF_CHANNEL_VALUE_MAX
#define STATS CRSF::LinkStatistics
#endif
const char device_name[] = "host";
const char version[] = "0";

firmware_options_t firmwareOptions = {};
// common.cpp owns a real driver object. Nothing here touches the radio.
SX1280Driver::SX1280Driver() {}
SX1280Hal::SX1280Hal() {}
static HardwareSerial nullSerial;
Stream *BackpackOrLogStrm = &nullSerial;
#if defined(TARGET_TX)
Stream *TxBackpack = &nullSerial;
#endif
void debugPrintf(const char *, ...) {}
void devicesTriggerEvent(uint32_t) {}

#define CHECK(cond, ...) do { if (!(cond)) { \
    printf("FAIL v%d %s:%d: %s\n  ", ELRS, __FILE__, __LINE__, #cond); \
    printf(__VA_ARGS__); puts(""); exit(1); } } while (0)

// Deterministic on every host, unlike rand().
static uint64_t prng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd() {
    prng ^= prng << 13; prng ^= prng >> 7; prng ^= prng << 17;
    return prng >> 16;
}
static const char *hex8(const void *p, int n = 8) {
    static char s[4][17];
    static unsigned k;
    char *o = s[k++ & 3];
    for (int i = 0; i < n; ++i) snprintf(o + 2*i, 3, "%02x", ((const uint8_t *)p)[i]);
    return o;
}
static const char *uid_text() { return hex8(UID + 2, 4); }

// Boundary UIDs, then random ones. The last four bytes seed CRC, sync and FHSS.
static const uint8_t EDGE_UIDS[][4] = {
    {0x12,0x34,0x56,0x78}, {0x12,0x34,0x56,0x79}, {0,0,0,1}, {0,0,1,0}, {0,1,0,0},
    {1,0,0,0}, {255,255,255,255}, {0x80,0,0,0}, {0,0x80,0,0}, {0,0,0x80,0}, {0,0,0,0x80},
    {0x7f,0xff,0xff,0xff}, {0,0,0,3}, {0,0,0,4}, {0xff,0,0xff,0}, {0,0xff,0,0xff},
};
enum { EDGES = sizeof(EDGE_UIDS) / 4 };
static void set_uid(unsigned n, link_t *l) {
    for (int i = 0; i < 6; ++i) UID[i] = rnd();
    if (n < EDGES) memcpy(UID + 2, EDGE_UIDS[n], 4);
    link_init(l, UID + 2, ELRS);
    OtaUpdateCrcInitFromUid();
#if ELRS == 4
    FHSSrandomiseFHSSsequence(OtaGetUidSeed());
#else
    FHSSrandomiseFHSSsequence(uidMacSeedGet());
#endif
}

// Channels weighted toward every threshold in the encoders.
static uint16_t any_channel() {
    static const uint16_t edge[] = {0, 1, 171, 172, 173, 190, 191, 192, 991, 992, 993,
                                    1791, 1792, 1793, 1810, 1811, 1812, 1984, 2046, 2047};
    uint32_t r = rnd();
    return r & 1 ? edge[(r >> 1) % (sizeof(edge) / sizeof(*edge))] : (r >> 1) & 2047;
}
static void any_rc(rc_t *rc) {
    for (int i = 0; i < CHANNELS; ++i) ChannelData[i] = rc->ch[i] = any_channel();
}

static uint8_t rate_250() {
    for (uint8_t i = 0; i < RATE_MAX; ++i)
#if ELRS == 4
        if (get_elrs_airRateConfig(i)->enum_rate == RATE_LORA_2G4_250HZ) return i;
#else
        if (get_elrs_airRateConfig(i)->enum_rate == RATE_LORA_250HZ) return i;
#endif
    CHECK(false, "250 Hz missing from upstream rate table");
}
static void set_rate() {
    ExpressLRS_currAirRate_Modparams = get_elrs_airRateConfig(rate_250());
    ExpressLRS_currAirRate_RFperfParams = get_elrs_RFperfParams(rate_250());
    CHECK(ExpressLRS_currAirRate_Modparams->interval == SLOT_US
          && ExpressLRS_currAirRate_Modparams->FHSShopInterval == 4
          && ExpressLRS_currAirRate_Modparams->PayloadLength == 8
          && ExpressLRS_currAirRate_Modparams->sf == SX1280_LORA_SF6
          && ExpressLRS_currAirRate_Modparams->bw == SX1280_LORA_BW_0800
          && ExpressLRS_currAirRate_Modparams->cr == SX1280_LORA_CR_LI_4_8, "rate settings");
    OtaUpdateSerializers(smWideOr8ch, ExpressLRS_currAirRate_Modparams->PayloadLength);
}

// The app tunes to 2400 + channel() MHz with a fixed +400 kHz offset.
// Upstream truncates the start register (<1 step), the spread (<79/256 step)
// and the product (<1 step), so allow 2.31 steps of 198.36 Hz.
static void check_freq(uint32_t reg, unsigned ch, unsigned slot) {
    double error = reg * FREQ_STEP - (2400.4e6 + ch * 1e6);
    CHECK(fabs(error) < 2.31 * FREQ_STEP, "slot %u channel %u is off by %.0f Hz", slot, ch, error);
}

#if ELRS == 4
// CRC-valid, but contradicts the bench fixture. See docs/endurance.md.
static constexpr uint8_t observed_2908[] = {0xdc,0xe8,0x0d,0x0d,0xe2,0xbb,0xe2,0xcf};
#endif
