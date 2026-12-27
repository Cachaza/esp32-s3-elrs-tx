// SPDX-License-Identifier: GPL-3.0-or-later
// Standalone, deterministic long-duration digital reliability test for the
// 250 Hz ExpressLRS 4.x normal Wide schedule in main/link.c.
//
// Compares main/link.c against an independent stateful reference derived from
// pinned ExpressLRS 4.x (upstream/ExpressLRS ae3e588bd24490777c651413b37b9572468883c5):
//   - Stateful OtaNonce (uint8_t) and FHSSptr (uint8_t, mod 240)
//   - ExpressLRS TXdoneISR hop & telemetry reservation state machine
//   - Table-driven OTA4 CRC-14 (poly 0x2e57) and CRSF CRC-8 (poly 0xd5)
//   - Byte-by-byte 4x10-bit stick packing and HybridWide switch rotation
//   - Independent RC unpacker and downlink validator/formatter checks
//
// Scope: digital schedule, hopping, packet encoding/CRC, telemetry slot
// reservation, downlink validation, CRSF parsing/stats, and rollover arithmetic
// only. Does not simulate RF propagation, LoRa chirps/IQ, timing jitter, or
// ESP-IDF tasks/hardware.

#include "link.h"
#include <inttypes.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "FAIL %s:%d: %s\n  ", __FILE__, __LINE__, #cond); \
            fprintf(stderr, __VA_ARGS__);                                    \
            fputc('\n', stderr);                                             \
            exit(1);                                                         \
        }                                                                    \
    } while (0)

enum {
    REF_OTA_VERSION = 4u,
    REF_CRC14_POLY = 0x2e57u,
    REF_RATE_LORA_2G4_250HZ = 27u,
    REF_FHSS_USABLE = 80u,
    REF_SYNC_CH = 40u,
    REF_HOP_INTERVAL = 4u,
    REF_TLM_DENOM = 16u,
    REF_FHSS_CYCLE_SLOTS = HOPS * REF_HOP_INTERVAL,  /* 960 slots = 3.84 s */
    REF_SUPERCYCLE_SLOTS = 3840u,                    /* lcm(960, 256) = 15.36 s */
    REF_CPU_MHZ = 240u,
    REF_SLOT_CYCLES = SLOT_US * REF_CPU_MHZ,         /* 960,000 cycles at 240 MHz */
    FLEET_EDGE_UIDS = 16u,
    FLEET_EXHAUSTIVE_UIDS = 256u,
    FLEET_TOTAL_UIDS = FLEET_EDGE_UIDS + FLEET_EXHAUSTIVE_UIDS, /* 272 UIDs */
    FLEET_SLOTS_PER_MODE = 2u * REF_SUPERCYCLE_SLOTS,           /* 7,680 slots = 30.72 s */
    /* 24h at 250 Hz = 21,600,000 slots = 5,625 supercycles.
     * Run 5,626 supercycles = 21,603,840 slots = 24h 00m 15.36s (> 24h). */
    ENDURANCE_SLOTS = 5626u * REF_SUPERCYCLE_SLOTS
};

/* ---------------- Deterministic PRNG (xorshift64*) ---------------- */

static uint64_t g_prng = 0x9e3779b97f4a7c15ULL;

static uint32_t rnd32(void) {
    uint64_t x = g_prng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    g_prng = x;
    return (uint32_t)((x * 0x2545f4914f6cdd1dULL) >> 32);
}

static uint16_t next_channel_val(void) {
    static const uint16_t edges[] = {
        0, 1, 171, 172, 173, 190, 191, 192,
        991, 992, 993, 1791, 1792, 1793, 1810, 1811, 1812, 1984, 2046, 2047
    };
    uint32_t r = rnd32();
    if (r & 1u) {
        return edges[(r >> 1) % (sizeof(edges) / sizeof(edges[0]))];
    }
    return (uint16_t)((r >> 1) & 2047u);
}

static void next_rc(rc_t *rc) {
    for (unsigned i = 0; i < CHANNELS; ++i) {
        rc->ch[i] = next_channel_val();
    }
}

static void fmt_uid(const uint8_t uid[4], char out[9]) {
    snprintf(out, 9, "%02x%02x%02x%02x", uid[0], uid[1], uid[2], uid[3]);
}

static void fmt_pkt(const uint8_t p[8], char out[17]) {
    for (unsigned i = 0; i < 8; ++i) {
        snprintf(out + 2u * i, 3, "%02x", p[i]);
    }
}

/* ---------------- Independent ExpressLRS 4.x Reference ---------------- */

static uint16_t ref_crc14_tab[256];
static uint8_t ref_crc8_tab[256];

static void ref_init_tables(void) {
    for (unsigned i = 0; i < 256u; ++i) {
        unsigned c14 = i << 6;
        for (unsigned b = 0; b < 8u; ++b) {
            c14 = (c14 << 1) ^ ((c14 & (1u << 13)) ? REF_CRC14_POLY : 0u);
        }
        ref_crc14_tab[i] = (uint16_t)c14;

        unsigned c8 = i;
        for (unsigned b = 0; b < 8u; ++b) {
            c8 = (c8 << 1) ^ ((c8 & 0x80u) ? 0xd5u : 0u);
        }
        ref_crc8_tab[i] = (uint8_t)c8;
    }
}

static uint16_t ref_crc14(const uint8_t data[7], uint16_t init) {
    uint16_t crc = init;
    for (unsigned i = 0; i < 7u; ++i) {
        crc = (uint16_t)((crc << 8) ^ ref_crc14_tab[((crc >> 6) ^ data[i]) & 0xffu]);
    }
    return (uint16_t)(crc & 0x3fffu);
}

static uint8_t ref_crc8(const uint8_t *data, size_t len) {
    uint8_t crc = 0;
    for (size_t i = 0; i < len; ++i) {
        crc = ref_crc8_tab[crc ^ data[i]];
    }
    return crc;
}

static uint32_t ref_uid_seed(const uint8_t uid[4]) {
    return ((uint32_t)uid[0] << 24) + ((uint32_t)uid[1] << 16) +
           ((uint32_t)uid[2] << 8) + (uint32_t)(uid[3] ^ REF_OTA_VERSION);
}

static uint16_t ref_crc_init_from_uid(const uint8_t uid[4]) {
    return (uint16_t)((((uint16_t)uid[2] << 8) | uid[3]) ^ (REF_OTA_VERSION << 8));
}

/* Matches FHSSrandomiseFHSSsequenceBuild in ExpressLRS 4.x FHSS.cpp */
static void ref_fhss_build(const uint8_t uid[4], uint8_t seq[HOPS]) {
    uint32_t seed = ref_uid_seed(uid);
    for (unsigned i = 0; i < HOPS; ++i) {
        uint8_t idx = (uint8_t)(i % REF_FHSS_USABLE);
        if (idx == 0u) {
            seq[i] = REF_SYNC_CH;
        } else if (idx == REF_SYNC_CH) {
            seq[i] = 0u;
        } else {
            seq[i] = idx;
        }
    }
    for (unsigned i = 0; i < HOPS; ++i) {
        if ((i % REF_FHSS_USABLE) != 0u) {
            unsigned block_offset = (i / REF_FHSS_USABLE) * REF_FHSS_USABLE;
            seed = (214013u * seed + 2531011u) % 2147483648u;
            unsigned r = 1u + ((seed >> 16) % (REF_FHSS_USABLE - 1u));
            uint8_t tmp = seq[i];
            seq[i] = seq[block_offset + r];
            seq[block_offset + r] = tmp;
        }
    }
}

static void check_fhss_invariants(const uint8_t seq[HOPS], const uint8_t uid[4]) {
    char us[9];
    fmt_uid(uid, us);
    for (unsigned base = 0; base < HOPS; base += REF_FHSS_USABLE) {
        CHECK(seq[base] == REF_SYNC_CH,
              "uid %s block %u first entry is %u, expected sync ch %u",
              us, base / REF_FHSS_USABLE, seq[base], REF_SYNC_CH);
        uint8_t seen[REF_FHSS_USABLE];
        memset(seen, 0, sizeof(seen));
        for (unsigned j = 0; j < REF_FHSS_USABLE; ++j) {
            uint8_t ch = seq[base + j];
            CHECK(ch < REF_FHSS_USABLE,
                  "uid %s block %u offset %u out-of-range channel %u",
                  us, base / REF_FHSS_USABLE, j, ch);
            CHECK(seen[ch] == 0u,
                  "uid %s block %u duplicate channel %u",
                  us, base / REF_FHSS_USABLE, ch);
            seen[ch] = 1u;
        }
    }
}

/* Matches CRSF_to_UINT10 / CRSF_to_N(64) / CRSF_to_BIT in ExpressLRS 4.x */
static uint16_t ref_crsf_to_uint10(uint16_t v) {
    if (v < 172u) v = 172u;
    if (v > 1811u) v = 1811u;
    return (uint16_t)(((uint32_t)(v - 172u) * 1023u + (1639u / 2u)) / 1639u);
}

static uint8_t ref_crsf_to_n64(uint16_t v) {
    if (v <= 191u) return 0u;
    if (v >= 1792u) return 63u;
    return (uint8_t)(((uint32_t)(v - 191u) * 64u) / (1792u - 191u + 1u));
}

static uint8_t ref_hybrid_wide_switch_idx(uint8_t nonce) {
    return (uint8_t)(((nonce & 7u) + ((nonce >> 3) & 1u)) % 8u);
}

typedef enum {
    REF_TLM_TRANSMITTING = 0,
    REF_TLM_PRE_RECEIVE_GAP = 1,
    REF_TLM_EXPECTING_TELEM = 2
} ref_tlm_phase_t;

typedef struct {
    uint8_t uid[4];
    uint8_t fhss_seq[HOPS];
    uint16_t crc_init;
    uint8_t ota_nonce;
    uint8_t fhss_ptr;
    uint8_t tlm_denom;
    bool telemetry;
    ref_tlm_phase_t tlm_phase;
} ref_tx_t;

static void ref_tx_init(ref_tx_t *r, const uint8_t uid[4], bool telemetry) {
    memcpy(r->uid, uid, 4);
    ref_fhss_build(uid, r->fhss_seq);
    r->crc_init = ref_crc_init_from_uid(uid);
    r->ota_nonce = 0u;
    r->fhss_ptr = 0u;
    r->telemetry = telemetry;
    r->tlm_denom = telemetry ? REF_TLM_DENOM : 1u;
    r->tlm_phase = REF_TLM_TRANSMITTING;
}

/* Position reference state just before `start_slot` (start_slot >= 1) so
 * high-slot windows (e.g. near UINT32_MAX) can be stepped without iterating
 * billions of intermediate slots. */
static void ref_tx_seek_before(ref_tx_t *r, uint32_t start_slot) {
    uint32_t prev = start_slot - 1u;
    r->ota_nonce = (uint8_t)prev;
    r->fhss_ptr = (uint8_t)((start_slot / REF_HOP_INTERVAL) % HOPS);
    if (r->telemetry && (start_slot % REF_TLM_DENOM) == 0u) {
        r->tlm_phase = REF_TLM_PRE_RECEIVE_GAP;
    } else if (r->telemetry && prev != 0u && (prev % REF_TLM_DENOM) == 0u) {
        r->tlm_phase = REF_TLM_EXPECTING_TELEM;
    } else {
        r->tlm_phase = REF_TLM_TRANSMITTING;
    }
}

/* Execute one 250 Hz timer tick + SendRCdataToRF + TXdoneISR in the order of
 * ExpressLRS 4.x tx_main.cpp. Reports active nonce, hop index, hop channel,
 * whether this slot is reserved for telemetry RX, and (when transmitting) the
 * expected 8-byte OTA4 packet. */
typedef struct {
    uint8_t nonce;
    uint8_t fhss_ptr;
    uint8_t hop_ch;
    bool is_tlm_slot;
    bool is_sync;
    uint8_t pkt[8];
} ref_slot_t;

static void ref_tx_step(ref_tx_t *r, const rc_t *rc, bool ack, ref_slot_t *out) {
    /* timerCallback(): advance OtaNonce first. */
    r->ota_nonce = (uint8_t)(r->ota_nonce + 1u);
    out->nonce = r->ota_nonce;
    out->fhss_ptr = r->fhss_ptr;
    out->hop_ch = r->fhss_seq[r->fhss_ptr];

    /* Telemetry listening slot skips uplink transmission and TXdoneISR. */
    if (r->tlm_phase == REF_TLM_PRE_RECEIVE_GAP) {
        r->tlm_phase = REF_TLM_EXPECTING_TELEM;
        out->is_tlm_slot = true;
        out->is_sync = false;
        memset(out->pkt, 0, sizeof(out->pkt));
        return;
    }

    r->tlm_phase = REF_TLM_TRANSMITTING;
    out->is_tlm_slot = false;

    bool on_sync = (r->fhss_seq[r->fhss_ptr] == REF_SYNC_CH);
    bool do_sync = on_sync && ((r->ota_nonce % REF_HOP_INTERVAL) == 1u);
    out->is_sync = do_sync;

    uint8_t p[8];
    memset(p, 0, sizeof(p));

    if (do_sync) {
        p[0] = 2u; /* PACKET_TYPE_SYNC */
        p[1] = r->fhss_ptr;
        p[2] = r->ota_nonce;
        p[3] = REF_RATE_LORA_2G4_250HZ;
        /* switchEncMode=0 (Wide), newTlmRatio=(TLM_1_16 - TLM_OFF)=4 or 0 */
        p[4] = r->telemetry ? (uint8_t)(4u << 1) : 0u;
        p[5] = r->uid[2];
        p[6] = r->uid[3];
        uint16_t crc = ref_crc14(p, r->crc_init); /* sync nonceValidator = 0 */
        p[0] = (uint8_t)((p[0] & 3u) | (((unsigned)crc >> 8) << 2));
        p[7] = (uint8_t)(crc & 0xffu);
    } else {
        p[0] = 0u; /* PACKET_TYPE_RCDATA */
        /* PackUInt11ToChannels4x10 (byte-by-byte, independent of link.c uint64 shift) */
        uint8_t *dest = &p[1];
        unsigned dest_shift = 0u;
        *dest = 0u;
        for (unsigned ch = 0; ch < 4u; ++ch) {
            uint16_t v = ref_crsf_to_uint10(rc->ch[ch]);
            *dest++ |= (uint8_t)(v << dest_shift);
            unsigned src_bits_left = 10u - 8u + dest_shift;
            *dest = (uint8_t)(v >> (10u - src_bits_left));
            dest_shift = src_bits_left;
        }
        uint8_t sw_idx = ref_hybrid_wide_switch_idx(r->ota_nonce);
        uint8_t sw_val = (sw_idx < 7u) ? ref_crsf_to_n64(rc->ch[5u + sw_idx]) : 0u;
        unsigned armed = (rc->ch[4] > 992u) ? 1u : 0u;
        p[6] = (uint8_t)((armed << 7) | ((ack ? 1u : 0u) << 6) | (sw_val & 0x3fu));

        uint16_t crc = ref_crc14(p, (uint16_t)(r->crc_init ^ r->ota_nonce));
        p[0] = (uint8_t)((p[0] & 3u) | (((unsigned)crc >> 8) << 2));
        p[7] = (uint8_t)(crc & 0xffu);
    }
    memcpy(out->pkt, p, 8);

    /* TXdoneISR(): hop after every 4th packet; arm telemetry RX when next is TLM. */
    uint8_t next_nonce = (uint8_t)(r->ota_nonce + 1u);
    if ((next_nonce % REF_HOP_INTERVAL) == 0u) {
        r->fhss_ptr = (uint8_t)((r->fhss_ptr + 1u) % HOPS);
    }
    if (r->tlm_denom != 1u && (next_nonce % r->tlm_denom) == 0u) {
        r->tlm_phase = REF_TLM_PRE_RECEIVE_GAP;
    }
}

static void ref_build_downlink(const uint8_t uid[4], uint8_t nonce, uint8_t type,
                               const uint8_t payload[6], uint8_t out[8]) {
    out[0] = (uint8_t)(type & 3u);
    memcpy(out + 1, payload, 6);
    uint16_t init = (uint16_t)(ref_crc_init_from_uid(uid) ^ nonce);
    uint16_t crc = ref_crc14(out, init);
    out[0] = (uint8_t)((out[0] & 3u) | (((unsigned)crc >> 8) << 2));
    out[7] = (uint8_t)(crc & 0xffu);
}

static bool ref_validate_ota4_crc(const uint8_t uid[4], uint8_t nonce, const uint8_t pkt[8]) {
    uint8_t tmp[8];
    memcpy(tmp, pkt, 8);
    uint8_t type = (uint8_t)(tmp[0] & 3u);
    uint16_t got_crc = (uint16_t)((((uint16_t)(tmp[0] >> 2)) << 8) | tmp[7]);
    tmp[0] = type;
    uint16_t init = ref_crc_init_from_uid(uid);
    if (type != 2u) {
        init = (uint16_t)(init ^ nonce);
    }
    return ref_crc14(tmp, init) == got_crc;
}

static void ref_check_crsf_stats(const uint8_t dl_pkt[8]) {
    uint8_t got[14];
    crsf_stats(dl_pkt, got);
    CHECK(got[0] == 0xc8u && got[1] == 12u && got[2] == 0x14u, "crsf_stats header");
    CHECK(got[3] == (uint8_t)(-(int)(dl_pkt[2] & 127u)), "crsf_stats rssi1");
    CHECK(got[4] == (uint8_t)(-(int)(dl_pkt[3] & 127u)), "crsf_stats rssi2");
    CHECK(got[5] == (uint8_t)(dl_pkt[4] & 127u), "crsf_stats lq");
    CHECK(got[6] == (uint8_t)((int8_t)dl_pkt[5] / 4), "crsf_stats snr");
    CHECK(got[7] == (uint8_t)(dl_pkt[2] >> 7), "crsf_stats ant");
    CHECK(got[8] == REF_RATE_LORA_2G4_250HZ, "crsf_stats rf_mode");
    CHECK(got[9] == 0u && got[10] == 0u && got[11] == 0u && got[12] == 0u,
          "crsf_stats zeroed unavailable power/downlink");
    CHECK(got[13] == ref_crc8(got + 2, 11), "crsf_stats crc8");
}

/* Independent RX unpack verification matching OTA.cpp UnpackChannelDataHybridWide */
static void ref_verify_rc_unpack(const uint8_t pkt[8], uint8_t nonce,
                                 const rc_t *rc, bool ack) {
    CHECK((pkt[0] & 3u) == 0u, "expected RC packet type 0");
    /* Unpack 4x10-bit sticks from bytes 1..5 */
    uint32_t bits = 0u;
    unsigned nbits = 0u;
    unsigned pos = 1u;
    for (unsigned ch = 0; ch < 4u; ++ch) {
        while (nbits < 10u) {
            bits |= (uint32_t)pkt[pos++] << nbits;
            nbits += 8u;
        }
        uint16_t raw10 = (uint16_t)(bits & 1023u);
        bits >>= 10;
        nbits -= 10u;
        uint16_t want10 = ref_crsf_to_uint10(rc->ch[ch]);
        CHECK(raw10 == want10, "stick ch%u raw10=%u want=%u", ch + 1u, raw10, want10);
    }
    bool got_arm = ((pkt[6] >> 7) & 1u) != 0u;
    bool got_ack = ((pkt[6] >> 6) & 1u) != 0u;
    uint8_t got_sw = (uint8_t)(pkt[6] & 0x3fu);
    CHECK(got_arm == (rc->ch[4] > 992u), "arm mismatch");
    CHECK(got_ack == ack, "ack mismatch");
    uint8_t sw_idx = ref_hybrid_wide_switch_idx(nonce);
    uint8_t want_sw = (sw_idx < 7u) ? ref_crsf_to_n64(rc->ch[5u + sw_idx]) : 0u;
    CHECK(got_sw == want_sw, "wide sw[%u] got=%u want=%u", sw_idx, got_sw, want_sw);
}

/* ---------------- Schedule Runner & Rollover Counters ---------------- */

typedef struct {
    uint64_t slots;
    uint64_t uplinks;
    uint64_t syncs;
    uint64_t rc_pkts;
    uint64_t tlm_reserved;
    uint64_t dl_valid_ok;
    uint64_t crsf_stats_ok;
    uint64_t nonce_wraps;
    uint64_t fhss_wraps;
    uint64_t supercycle_wraps;
    uint64_t us32_wraps;
    uint64_t cyc32_wraps;
} run_stats_t;

static void run_schedule(const uint8_t uid[4], bool telemetry, uint32_t total_slots,
                         bool full_unpack_check, run_stats_t *st) {
    link_t l;
    link_init(&l, uid, 4u);
    CHECK(!l.telemetry && !l.ack && !l.early_sync && !l.band_sync,
          "link_init must default to normal Wide schedule with flags cleared");
    l.telemetry = telemetry;

    ref_tx_t ref;
    ref_tx_init(&ref, uid, telemetry);
    CHECK(memcmp(l.hop, ref.fhss_seq, HOPS) == 0, "hop table mismatch");

    uint32_t last_aux[7];
    for (unsigned i = 0; i < 7u; ++i) last_aux[i] = 0u;

    uint32_t clock_us = 0u;
    uint32_t clock_cyc = 0u;
    uint8_t prev_nonce = 0u;
    uint8_t prev_fhss = 0u;

    /* Snapshot first supercycle RC inputs to test exact periodicity on supercycle 2
     * during fleet runs (when full_unpack_check is enabled). */
    rc_t rc;
    uint8_t got[8];
    uint8_t dl_payload[6];
    uint8_t dl_pkt[8];

    char us[9], ghex[17], whex[17];

    for (uint32_t slot = 1u; slot <= total_slots; ++slot) {
        /* 32-bit microsecond & 240 MHz cycle wrap tracking */
        uint32_t next_us = clock_us + SLOT_US;
        if (next_us < clock_us) {
            st->us32_wraps++;
        }
        CHECK((uint32_t)(next_us - clock_us) == SLOT_US,
              "32-bit microsecond modular step failed at slot %" PRIu32, slot);
        clock_us = next_us;

        uint32_t next_cyc = clock_cyc + REF_SLOT_CYCLES;
        if (next_cyc < clock_cyc) {
            st->cyc32_wraps++;
        }
        CHECK((int32_t)(next_cyc - clock_cyc) == (int32_t)REF_SLOT_CYCLES,
              "32-bit 240 MHz cycle modular step failed at slot %" PRIu32, slot);
        clock_cyc = next_cyc;

        /* Deterministic RC input + ack toggle */
        if (full_unpack_check || (slot & 15u) == 1u || slot <= 4000u ||
            (slot >= 1073736u && slot <= 1073748u)) {
            next_rc(&rc);
        } else {
            /* Fast deterministic channel variation on bulk endurance slots */
            uint32_t r = rnd32();
            rc.ch[slot & 15u] = (uint16_t)(r & 2047u);
            rc.ch[(slot + 4u) & 15u] = (uint16_t)((r >> 11) & 2047u);
        }
        l.ack = telemetry && ((rnd32() & 1u) != 0u);

        ref_slot_t rs;
        ref_tx_step(&ref, &rc, l.ack, &rs);

        uint8_t got_ch = channel(&l, slot);
        if (got_ch != rs.hop_ch || rs.nonce != (uint8_t)slot ||
            rs.fhss_ptr != (uint8_t)((slot / REF_HOP_INTERVAL) % HOPS)) {
            fmt_uid(uid, us);
            CHECK(false,
                  "uid %s slot %" PRIu32 " tlm=%d: ch got=%u want=%u, nonce=%u, ptr=%u",
                  us, slot, telemetry, got_ch, rs.hop_ch, rs.nonce, rs.fhss_ptr);
        }

        /* Rollover transition accounting & exact boundary assertions */
        if (slot > 1u) {
            bool nonce_wrap = (prev_nonce == 255u && rs.nonce == 0u);
            bool fhss_wrap = (prev_fhss == (HOPS - 1u) && rs.fhss_ptr == 0u);
            if (nonce_wrap) {
                CHECK((slot % 256u) == 0u, "unexpected nonce wrap at slot %" PRIu32, slot);
                st->nonce_wraps++;
            }
            if (fhss_wrap) {
                CHECK((slot % REF_FHSS_CYCLE_SLOTS) == 0u,
                      "unexpected FHSS wrap at slot %" PRIu32, slot);
                CHECK(got_ch == REF_SYNC_CH,
                      "FHSS wrap must land on sync ch %u at slot %" PRIu32, REF_SYNC_CH, slot);
                st->fhss_wraps++;
            }
            if (nonce_wrap && fhss_wrap) {
                CHECK((slot % REF_SUPERCYCLE_SLOTS) == 0u,
                      "unexpected supercycle wrap at slot %" PRIu32, slot);
                st->supercycle_wraps++;
            }
        }
        prev_nonce = rs.nonce;
        prev_fhss = rs.fhss_ptr;

        /* Telemetry reservation invariant */
        bool want_tlm = telemetry && ((slot % REF_TLM_DENOM) == 0u);
        CHECK(rs.is_tlm_slot == want_tlm,
              "telemetry reservation mismatch at slot %" PRIu32 ": ref=%d want=%d",
              slot, rs.is_tlm_slot, want_tlm);

        st->slots++;
        if (rs.is_tlm_slot) {
            st->tlm_reserved++;
            /* Sync packets must never collide with telemetry slots. */
            CHECK((slot % 320u) != 1u, "sync collided with telemetry at slot %" PRIu32, slot);

            /* Validate an independently generated downlink packet at this slot's nonce. */
            uint8_t dl_type = (uint8_t)((slot / REF_TLM_DENOM) & 1u);
            uint32_t r0 = rnd32(), r1 = rnd32();
            dl_payload[0] = (uint8_t)(r0);
            dl_payload[1] = (uint8_t)(r0 >> 8);
            dl_payload[2] = (uint8_t)(r0 >> 16);
            dl_payload[3] = (uint8_t)(r0 >> 24);
            dl_payload[4] = (uint8_t)(r1);
            dl_payload[5] = (uint8_t)(r1 >> 8);
            ref_build_downlink(uid, rs.nonce, dl_type, dl_payload, dl_pkt);
            CHECK(valid_downlink(&l, rs.nonce, dl_pkt),
                  "valid_downlink rejected valid dl at slot %" PRIu32 " nonce %u",
                  slot, rs.nonce);
            st->dl_valid_ok++;
            if (dl_type == 0u && (full_unpack_check || (slot % 4096u) == 0u)) {
                ref_check_crsf_stats(dl_pkt);
                st->crsf_stats_ok++;
            }
            continue;
        }

        /* Normal uplink slot: compare all 8 bytes against independent reference. */
        packet(&l, slot, &rc, got);
        if (memcmp(got, rs.pkt, 8) != 0) {
            fmt_uid(uid, us);
            fmt_pkt(got, ghex);
            fmt_pkt(rs.pkt, whex);
            CHECK(false,
                  "uid %s slot %" PRIu32 " tlm=%d ack=%d: link.c %s != ref %s",
                  us, slot, telemetry, l.ack, ghex, whex);
        }

        st->uplinks++;
        bool is_sync = ((got[0] & 3u) == 2u);
        CHECK(is_sync == rs.is_sync && is_sync == ((slot % 320u) == 1u),
              "sync placement mismatch at slot %" PRIu32, slot);

        if (is_sync) {
            st->syncs++;
            CHECK(got_ch == REF_SYNC_CH, "sync packet not on sync channel at slot %" PRIu32, slot);
            CHECK(got[1] == rs.fhss_ptr && got[2] == rs.nonce &&
                  got[3] == REF_RATE_LORA_2G4_250HZ &&
                  got[4] == (telemetry ? 8u : 0u) &&
                  got[5] == uid[2] && got[6] == uid[3],
                  "sync fields mismatch at slot %" PRIu32, slot);
        } else {
            st->rc_pkts++;
            if (full_unpack_check) {
                ref_verify_rc_unpack(got, rs.nonce, &rc, l.ack);
            }
            uint8_t sw = ref_hybrid_wide_switch_idx(rs.nonce);
            if (sw < 7u) {
                CHECK(slot - last_aux[sw] <= 16u,
                      "wide aux[%u] starved at slot %" PRIu32 " (gap %" PRIu32 ")",
                      sw, slot, slot - last_aux[sw]);
                last_aux[sw] = slot;
            }
        }
    }

    for (unsigned i = 0; i < 7u; ++i) {
        CHECK(total_slots - last_aux[i] <= 16u,
              "wide aux[%u] trailing gap %" PRIu32 " > 16", i, total_slots - last_aux[i]);
    }
}

/* ---------------- Phase 1: Synthetic UID Fleet (>=256, both parities) ---------------- */

static void build_fleet_uids(uint8_t uids[FLEET_TOTAL_UIDS][4]) {
    /* 16 boundary UID tails: 8 even parity, 8 odd parity */
    static const uint8_t edges[FLEET_EDGE_UIDS][4] = {
        {0x12, 0x34, 0x56, 0x78}, {0x12, 0x34, 0x56, 0x79},
        {0x00, 0x00, 0x00, 0x01}, {0x00, 0x00, 0x00, 0x02},
        {0x00, 0x00, 0x00, 0x03}, {0x00, 0x00, 0x00, 0x04},
        {0x00, 0x00, 0x01, 0x00}, {0x00, 0x01, 0x00, 0x01},
        {0x7f, 0xff, 0xff, 0xfe}, {0x7f, 0xff, 0xff, 0xff},
        {0x80, 0x00, 0x00, 0x00}, {0x80, 0x00, 0x00, 0x01},
        {0xff, 0xff, 0xff, 0xfe}, {0xff, 0xff, 0xff, 0xff},
        {0xff, 0x00, 0xff, 0x00}, {0x00, 0xff, 0x00, 0xff}
    };
    memcpy(uids, edges, sizeof(edges));

    /* 256 synthetic UID tails exhausting every uid[3] byte 0x00..0xff
     * (128 even parity, 128 odd parity) with deterministic non-zero prefixes,
     * guaranteed distinct from all 16 boundary UID tails. */
    for (unsigned b = 0; b < FLEET_EXHAUSTIVE_UIDS; ++b) {
        uint8_t *u = uids[FLEET_EDGE_UIDS + b];
        for (;;) {
            uint32_t r = rnd32();
            u[0] = (uint8_t)(r >> 16);
            u[1] = (uint8_t)(r >> 8);
            u[2] = (uint8_t)(r);
            u[3] = (uint8_t)b;
            if ((u[0] | u[1] | u[2] | u[3]) == 0u) continue;
            bool dup = false;
            for (unsigned prev = 0; prev < FLEET_EDGE_UIDS + b; ++prev) {
                if (memcmp(u, uids[prev], 4) == 0) {
                    dup = true;
                    break;
                }
            }
            if (!dup) break;
        }
    }
}

static void phase_fleet(run_stats_t *st) {
    uint8_t uids[FLEET_TOTAL_UIDS][4];
    build_fleet_uids(uids);

    unsigned even_cnt = 0u, odd_cnt = 0u;
    bool seen_tail_byte[256];
    memset(seen_tail_byte, 0, sizeof(seen_tail_byte));

    for (unsigned u = 0; u < FLEET_TOTAL_UIDS; ++u) {
        if ((uids[u][3] & 1u) == 0u) even_cnt++;
        else odd_cnt++;
        seen_tail_byte[uids[u][3]] = true;

        link_t l;
        link_init(&l, uids[u], 4u);
        uint8_t ref_hop[HOPS];
        ref_fhss_build(uids[u], ref_hop);
        check_fhss_invariants(l.hop, uids[u]);
        CHECK(memcmp(l.hop, ref_hop, HOPS) == 0, "fleet uid %u hop mismatch", u);

        /* Both telemetry modes across 2 supercycles (7,680 slots = 30.72 s each). */
        run_schedule(uids[u], false, FLEET_SLOTS_PER_MODE, true, st);
        run_schedule(uids[u], true, FLEET_SLOTS_PER_MODE, true, st);

        /* Supercycle periodicity check: slot vs slot + 3840 with identical inputs. */
        l.telemetry = true;
        l.ack = true;
        rc_t fixed_rc;
        next_rc(&fixed_rc);
        uint8_t a[8], b[8];
        for (uint32_t s = 1u; s <= 32u; ++s) {
            uint32_t probe = s * 119u; /* hits sync, RC, and wrap phases */
            packet(&l, probe, &fixed_rc, a);
            packet(&l, probe + REF_SUPERCYCLE_SLOTS, &fixed_rc, b);
            CHECK(channel(&l, probe) == channel(&l, probe + REF_SUPERCYCLE_SLOTS),
                  "supercycle hop periodicity failed");
            CHECK(memcmp(a, b, 8) == 0, "supercycle packet periodicity failed");
        }
    }

    CHECK(even_cnt == 136u && odd_cnt == 136u,
          "expected 136 even and 136 odd UID tails, got %u/%u", even_cnt, odd_cnt);
    for (unsigned i = 0; i < 256u; ++i) {
        CHECK(seen_tail_byte[i], "missing uid[3]=0x%02x in fleet", i);
    }

    printf("Phase 1 (fleet): %u synthetic UID tails (%u even, %u odd, all 256 uid[3] values), "
           "%" PRIu64 " slots (%.3f h), %" PRIu64 " uplinks (%" PRIu64 " sync, %" PRIu64 " RC), "
           "%" PRIu64 " TLM slots, %" PRIu64 " FHSS wraps, %" PRIu64 " nonce wraps: 100%% match\n",
           (unsigned)FLEET_TOTAL_UIDS, even_cnt, odd_cnt,
           st->slots, (double)st->slots * (double)SLOT_US / 3.6e9,
           st->uplinks, st->syncs, st->rc_pkts,
           st->tlm_reserved, st->fhss_wraps, st->nonce_wraps);
}

/* ---------------- Phase 2: Continuous >=24-Hour Endurance ---------------- */

static void phase_endurance(run_stats_t *st) {
    static const struct {
        uint8_t uid[4];
        bool telemetry;
        const char *label;
    } runs[] = {
        {{0x12, 0x34, 0x56, 0x79}, true,  "odd-parity  12345679 TLM=1:16"},
        {{0x12, 0x34, 0x56, 0x78}, true,  "even-parity 12345678 TLM=1:16"},
        {{0x12, 0x34, 0x56, 0x79}, false, "odd-parity  12345679 TLM=OFF "},
        {{0x12, 0x34, 0x56, 0x78}, false, "even-parity 12345678 TLM=OFF "},
    };

    for (unsigned i = 0; i < sizeof(runs) / sizeof(runs[0]); ++i) {
        run_stats_t one;
        memset(&one, 0, sizeof(one));
        run_schedule(runs[i].uid, runs[i].telemetry, ENDURANCE_SLOTS, false, &one);

        /* Exact analytical counts for 5,626 supercycles = 21,603,840 slots */
        uint64_t want_tlm = runs[i].telemetry ? (ENDURANCE_SLOTS / REF_TLM_DENOM) : 0u;
        uint64_t want_sync = ENDURANCE_SLOTS / 320u;
        uint64_t want_rc = ENDURANCE_SLOTS - want_tlm - want_sync;
        CHECK(one.slots == ENDURANCE_SLOTS, "slot count");
        CHECK(one.tlm_reserved == want_tlm, "tlm count");
        CHECK(one.syncs == want_sync, "sync count");
        CHECK(one.rc_pkts == want_rc, "rc count");
        CHECK(one.fhss_wraps == ENDURANCE_SLOTS / REF_FHSS_CYCLE_SLOTS, "fhss wrap count");
        CHECK(one.nonce_wraps == ENDURANCE_SLOTS / 256u, "nonce wrap count");
        CHECK(one.supercycle_wraps == ENDURANCE_SLOTS / REF_SUPERCYCLE_SLOTS, "supercycle count");
        CHECK(one.us32_wraps == ((uint64_t)ENDURANCE_SLOTS * SLOT_US) / 4294967296ULL,
              "32-bit microsecond wrap count");

        printf("Phase 2 (24h+ %s): %" PRIu64 " slots (%.4f h), %" PRIu64 " uplinks "
               "(%" PRIu64 " sync, %" PRIu64 " RC), %" PRIu64 " TLM, "
               "%" PRIu64 " FHSS wraps, %" PRIu64 " nonce wraps, %" PRIu64 " supercycles, "
               "%" PRIu64 " us32 wraps, %" PRIu64 " cyc32 wraps: 100%% match\n",
               runs[i].label, one.slots, (double)one.slots * (double)SLOT_US / 3.6e9,
               one.uplinks, one.syncs, one.rc_pkts, one.tlm_reserved,
               one.fhss_wraps, one.nonce_wraps, one.supercycle_wraps,
               one.us32_wraps, one.cyc32_wraps);

        st->slots += one.slots;
        st->uplinks += one.uplinks;
        st->syncs += one.syncs;
        st->rc_pkts += one.rc_pkts;
        st->tlm_reserved += one.tlm_reserved;
        st->dl_valid_ok += one.dl_valid_ok;
        st->crsf_stats_ok += one.crsf_stats_ok;
        st->nonce_wraps += one.nonce_wraps;
        st->fhss_wraps += one.fhss_wraps;
        st->supercycle_wraps += one.supercycle_wraps;
        st->us32_wraps += one.us32_wraps;
        st->cyc32_wraps += one.cyc32_wraps;
    }
}

/* ---------------- Phase 3: Explicit Rollover & Boundary Transitions ---------------- */

static void phase_boundaries(void) {
    static const uint8_t pair[2][4] = {
        {0x12, 0x34, 0x56, 0x78}, /* even parity */
        {0x12, 0x34, 0x56, 0x79}  /* odd parity */
    };
    unsigned boundary_slots = 0u;

    for (unsigned p = 0; p < 2u; ++p) {
        link_t l;
        link_init(&l, pair[p], 4u);
        l.telemetry = true;
        rc_t rc;
        next_rc(&rc);

        /* 1. First nonce wrap (255 -> 256 -> 257), first FHSS wrap beyond 960
         *    (959 -> 960 -> 961), first supercycle wrap (3839 -> 3840 -> 3841),
         *    first 32-bit microsecond wrap (1,073,740 .. 1,073,744), and high
         *    uint32_t window up to UINT32_MAX (0xffffff00 .. 0xffffffff). */
        static const struct {
            uint32_t start;
            uint32_t count;
        } windows[] = {
            {254u, 6u},
            {958u, 8u},
            {3838u, 6u},
            {1073740u, 6u},          /* 1,073,741*4000=4,294,964,000; 1,073,742*4000=4,294,968,000 */
            {0xffffff00u, 256u}      /* ends at UINT32_MAX (4,294,967,295) */
        };

        for (unsigned w = 0; w < sizeof(windows) / sizeof(windows[0]); ++w) {
            ref_tx_t ref;
            ref_tx_init(&ref, pair[p], true);
            ref_tx_seek_before(&ref, windows[w].start);

            for (uint32_t i = 0; i < windows[w].count; ++i) {
                uint32_t slot = windows[w].start + i;
                l.ack = ((i & 1u) != 0u);
                next_rc(&rc);
                ref_slot_t rs;
                ref_tx_step(&ref, &rc, l.ack, &rs);

                CHECK(channel(&l, slot) == rs.hop_ch, "boundary hop slot %" PRIu32, slot);
                CHECK(rs.nonce == (uint8_t)slot, "boundary nonce slot %" PRIu32, slot);
                CHECK(rs.fhss_ptr == (uint8_t)((slot / 4u) % HOPS),
                      "boundary fhss_ptr slot %" PRIu32, slot);
                CHECK(rs.is_tlm_slot == ((slot % 16u) == 0u),
                      "boundary tlm slot %" PRIu32, slot);

                if (slot == 256u) {
                    CHECK(rs.nonce == 0u && rs.fhss_ptr == 64u && rs.is_tlm_slot,
                          "slot 256 nonce-wrap invariants");
                }
                if (slot == 960u) {
                    CHECK(rs.fhss_ptr == 0u && rs.hop_ch == REF_SYNC_CH &&
                          rs.nonce == 192u && rs.is_tlm_slot,
                          "slot 960 rollover invariants");
                }
                if (slot == 961u) {
                    CHECK(rs.fhss_ptr == 0u && rs.hop_ch == REF_SYNC_CH &&
                          rs.nonce == 193u && rs.is_sync,
                          "slot 961 post-wrap sync invariants");
                }
                if (slot == 3840u) {
                    CHECK(rs.fhss_ptr == 0u && rs.nonce == 0u && rs.is_tlm_slot,
                          "slot 3840 simultaneous rollover invariants");
                }
                if (slot == 1073742u) {
                    uint32_t prev_us = (uint32_t)((uint64_t)(slot - 1u) * SLOT_US);
                    uint32_t cur_us = (uint32_t)((uint64_t)slot * SLOT_US);
                    CHECK(prev_us == 4294964000u && cur_us == 704u,
                          "expected 32-bit us wrap at slot 1073742");
                    CHECK((uint32_t)(cur_us - prev_us) == SLOT_US,
                          "modular 32-bit us delta at slot 1073742");
                }
                if (slot == 0xffffffffu) {
                    CHECK(rs.nonce == 255u && rs.fhss_ptr == 63u && !rs.is_tlm_slot,
                          "slot UINT32_MAX invariants");
                }
                if (!rs.is_tlm_slot) {
                    uint8_t got[8];
                    packet(&l, slot, &rc, got);
                    CHECK(memcmp(got, rs.pkt, 8) == 0,
                          "boundary packet mismatch at slot %" PRIu32, slot);
                    if (!rs.is_sync) {
                        ref_verify_rc_unpack(got, rs.nonce, &rc, l.ack);
                    }
                }
                boundary_slots++;
            }
        }

        /* Explicit check of the uint32_t slot wrap boundary (0xffffffff -> 0,
         * ~198.84 days at 250 Hz): because 2^32 % 960 = 256 != 0, wrapping the
         * 32-bit slot counter jumps hop index from 63 to 0 instead of 64. */
        uint32_t idx_max = 0xffffffffu / 4u % HOPS;
        uint32_t idx_zero = 0u / 4u % HOPS;
        CHECK(idx_max == 63u && idx_zero == 0u,
              "expected uint32_t slot wrap jump 63->0, got %" PRIu32 "->%" PRIu32,
              idx_max, idx_zero);
        CHECK(channel(&l, 0xffffffffu) == l.hop[63] && channel(&l, 0u) == l.hop[0],
              "uint32_t slot wrap channel check");
    }

    printf("Phase 3 (boundaries): %u targeted transition slots verified "
           "(nonce 255->0, FHSS 959->960->961, supercycle 3839->3840, "
           "us32 wrap 1073741->1073742, high-slot 0xffffff00..0xffffffff; "
           "uint32 slot wrap jump 63->0 at 198.84d confirmed)\n",
           boundary_slots);
}

/* ---------------- Phase 4: Negative Cases ---------------- */

static void phase_negative_cases(void) {
    const uint8_t base_uid[4] = {0x12, 0x34, 0x56, 0x79};
    link_t base;
    link_init(&base, base_uid, 4u);
    base.telemetry = true;

    rc_t rc;
    next_rc(&rc);
    unsigned neg_checks = 0u;

    /* 1. Wrong UID parity (LSB flip) and wrong UID bytes */
    for (unsigned byte_idx = 0; byte_idx < 4u; ++byte_idx) {
        uint8_t other_uid[4];
        memcpy(other_uid, base_uid, 4);
        other_uid[byte_idx] ^= 0x01u;
        link_t other;
        link_init(&other, other_uid, 4u);
        other.telemetry = true;

        /* Hop sequence must diverge for any UID tail byte change. */
        CHECK(memcmp(base.hop, other.hop, HOPS) != 0,
              "UID byte %u flip did not change hop table", byte_idx);
        neg_checks++;

        /* Flipping uid[2] or uid[3] (including parity bit) changes CRC init
         * and sync UID bytes, so packets must be rejected by the other link. */
        if (byte_idx >= 2u) {
            uint8_t sync_pkt[8], rc_pkt[8], dl_pkt[8];
            const uint8_t payload[6] = {1, 70, 72, 99, 12, 0x5a};
            packet(&other, 1u, &rc, sync_pkt);
            packet(&other, 2u, &rc, rc_pkt);
            ref_build_downlink(other_uid, 16u, 0u, payload, dl_pkt);

            CHECK(!ref_validate_ota4_crc(base_uid, 1u, sync_pkt),
                  "foreign sync CRC accepted after UID byte %u flip", byte_idx);
            CHECK(!ref_validate_ota4_crc(base_uid, 2u, rc_pkt),
                  "foreign RC CRC accepted after UID byte %u flip", byte_idx);
            CHECK(!valid_downlink(&base, 16u, dl_pkt),
                  "foreign downlink accepted after UID byte %u flip", byte_idx);
            neg_checks += 3u;
        }
    }

    /* 2. Stale / off-by-one / wrapped-wrong nonces (all 255 wrong deltas) */
    static const uint32_t probe_slots[] = {16u, 256u, 960u, 3840u, 1073744u};
    for (unsigned s = 0; s < sizeof(probe_slots) / sizeof(probe_slots[0]); ++s) {
        uint8_t nonce = (uint8_t)probe_slots[s];
        uint8_t dl_pkt[8], rc_pkt[8];
        const uint8_t payload[6] = {2, 65, 68, 100, 16, 0xa5};
        ref_build_downlink(base_uid, nonce, 0u, payload, dl_pkt);
        CHECK(valid_downlink(&base, nonce, dl_pkt), "baseline valid downlink");
        packet(&base, probe_slots[s] + 2u, &rc, rc_pkt); /* guaranteed RC slot */
        uint8_t rc_nonce = (uint8_t)(probe_slots[s] + 2u);
        CHECK(ref_validate_ota4_crc(base_uid, rc_nonce, rc_pkt), "baseline valid RC");

        for (unsigned delta = 1u; delta < 256u; ++delta) {
            CHECK(!valid_downlink(&base, (uint8_t)(nonce + delta), dl_pkt),
                  "downlink accepted wrong nonce delta=%u", delta);
            CHECK(!ref_validate_ota4_crc(base_uid, (uint8_t)(rc_nonce + delta), rc_pkt),
                  "RC packet accepted wrong nonce delta=%u", delta);
            neg_checks += 2u;
        }
    }

    /* Sync packet CRC intentionally ignores nonce, but embedded nonce byte
     * d[2] and hop index d[1] still detect wrong-slot replay. */
    {
        uint8_t sync_a[8], sync_b[8];
        packet(&base, 1u, &rc, sync_a);
        packet(&base, 961u, &rc, sync_b);
        CHECK(ref_validate_ota4_crc(base_uid, 99u, sync_a),
              "sync CRC must not depend on nonce");
        CHECK(sync_a[1] == 0u && sync_b[1] == 0u && sync_a[2] == 1u && sync_b[2] == 193u,
              "sync embedded nonce must distinguish slot 1 vs slot 961");
        CHECK(memcmp(sync_a, sync_b, 8) != 0, "slot 1 and 961 syncs must differ");
        neg_checks += 2u;
    }

    /* 3. Single-bit corruption across all 64 bits + forbidden downlink types + v3 */
    for (uint8_t type = 0u; type < 4u; ++type) {
        uint8_t dl[8];
        const uint8_t payload[6] = {3, 80, 82, 95, 20, 0x33};
        ref_build_downlink(base_uid, 0x00u, type, payload, dl);
        bool expect_valid = (type < 2u);
        CHECK(valid_downlink(&base, 0x00u, dl) == expect_valid,
              "downlink type %u acceptance mismatch", type);
        neg_checks++;
        if (expect_valid) {
            for (unsigned bit = 0; bit < 64u; ++bit) {
                uint8_t bad[8];
                memcpy(bad, dl, 8);
                bad[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
                CHECK(!valid_downlink(&base, 0x00u, bad),
                      "type %u single-bit flip at bit %u accepted", type, bit);
                neg_checks++;
            }
            link_t v3;
            link_init(&v3, base_uid, 3u);
            CHECK(!valid_downlink(&v3, 0x00u, dl), "v3 link accepted v4 downlink");
            neg_checks++;
        }
    }

    /* Single-bit corruption across all 64 bits of uplink SYNC and RC packets */
    {
        uint8_t ul_sync[8], ul_rc[8];
        packet(&base, 1u, &rc, ul_sync);
        packet(&base, 2u, &rc, ul_rc);
        CHECK(ref_validate_ota4_crc(base_uid, 1u, ul_sync), "baseline uplink sync CRC");
        CHECK(ref_validate_ota4_crc(base_uid, 2u, ul_rc), "baseline uplink RC CRC");
        for (unsigned bit = 0; bit < 64u; ++bit) {
            uint8_t bad_s[8], bad_r[8];
            memcpy(bad_s, ul_sync, 8);
            memcpy(bad_r, ul_rc, 8);
            bad_s[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
            bad_r[bit / 8u] ^= (uint8_t)(1u << (bit % 8u));
            CHECK(!ref_validate_ota4_crc(base_uid, 1u, bad_s),
                  "uplink sync bit %u flip accepted", bit);
            CHECK(!ref_validate_ota4_crc(base_uid, 2u, bad_r),
                  "uplink RC bit %u flip accepted", bit);
            neg_checks += 2u;
        }
    }

    /* 4. Schedule & comparator fault injection (prove faults are caught) */
    {
        /* Off-by-1 hop index after wrap at slot 960 */
        ref_tx_t ref;
        ref_tx_init(&ref, base_uid, true);
        ref_tx_seek_before(&ref, 960u);
        ref.fhss_ptr = (uint8_t)((ref.fhss_ptr + 1u) % HOPS); /* injected drift */
        ref_slot_t rs;
        ref_tx_step(&ref, &rc, false, &rs);
        CHECK(channel(&base, 960u) != rs.hop_ch, "hop drift fault not detected");

        /* Off-by-1 nonce at wrap 255 -> 256 */
        ref_tx_init(&ref, base_uid, false);
        ref_tx_seek_before(&ref, 256u);
        ref.ota_nonce = (uint8_t)(ref.ota_nonce + 1u); /* injected nonce drift */
        ref_tx_step(&ref, &rc, false, &rs);
        uint8_t got[8];
        packet(&base, 256u, &rc, got);
        CHECK(memcmp(got, rs.pkt, 8) != 0, "nonce drift fault not detected");

        /* Spurious extra sync leak (early_sync/band_sync vs normal schedule) */
        link_t leaked = base;
        leaked.early_sync = true;
        uint8_t normal_pkt[8], leaked_pkt[8];
        packet(&base, 5u, &rc, normal_pkt);
        packet(&leaked, 5u, &rc, leaked_pkt);
        CHECK((normal_pkt[0] & 3u) == 0u && (leaked_pkt[0] & 3u) == 2u &&
              memcmp(normal_pkt, leaked_pkt, 8) != 0,
              "extra sync leak not detected");

        /* Arming threshold (992 vs 993) and ack bit mutation */
        rc_t rc_low = rc, rc_high = rc;
        rc_low.ch[4] = 992u;
        rc_high.ch[4] = 993u;
        uint8_t p_low[8], p_high[8], p_ack[8];
        base.ack = false;
        packet(&base, 2u, &rc_low, p_low);
        packet(&base, 2u, &rc_high, p_high);
        base.ack = true;
        packet(&base, 2u, &rc_low, p_ack);
        CHECK(((p_low[6] >> 7) & 1u) == 0u && ((p_high[6] >> 7) & 1u) == 1u &&
              memcmp(p_low, p_high, 8) != 0, "arm threshold fault not detected");
        CHECK(((p_low[6] >> 6) & 1u) == 0u && ((p_ack[6] >> 6) & 1u) == 1u &&
              memcmp(p_low, p_ack, 8) != 0, "ack bit fault not detected");
        base.ack = false;

        /* Dropped telemetry reservation fault (TLM=1:16 vs TLM=OFF at slot 960) */
        ref_tx_t ref_tlm, ref_notlm;
        ref_tx_init(&ref_tlm, base_uid, true);
        ref_tx_init(&ref_notlm, base_uid, false);
        ref_tx_seek_before(&ref_tlm, 960u);
        ref_tx_seek_before(&ref_notlm, 960u);
        ref_slot_t rs_tlm, rs_notlm;
        ref_tx_step(&ref_tlm, &rc, false, &rs_tlm);
        ref_tx_step(&ref_notlm, &rc, false, &rs_notlm);
        CHECK(rs_tlm.is_tlm_slot && !rs_notlm.is_tlm_slot,
              "telemetry reservation drop at slot 960 not detected");

        /* Naive non-modular 32-bit microsecond comparison fails at slot 1,073,742 */
        uint32_t us_before = (uint32_t)(1073741ULL * SLOT_US);
        uint32_t us_after = (uint32_t)(1073742ULL * SLOT_US);
        CHECK(us_after < us_before, "expected naive 32-bit us comparison to wrap");
        CHECK((uint32_t)(us_after - us_before) == SLOT_US, "modular delta must hold");
        neg_checks += 7u;
    }

    /* 5. CRSF parser (crsf_push) negative & resync cases */
    {
        for (unsigned extra = 0u; extra <= 1u; ++extra) {
            unsigned len = RC_LEN + extra;
            uint8_t frame[RC_MAX];
            memset(frame, 0, sizeof(frame));
            frame[0] = extra ? 0xc8u : 0xeeu;
            frame[1] = (uint8_t)(len - 2u);
            frame[2] = 0x16u;
            for (unsigned i = 3u; i < len - 1u; ++i) {
                frame[i] = (uint8_t)(rnd32() & 0xffu);
            }
            frame[len - 1u] = ref_crc8(frame + 2, len - 3u);

            /* Baseline accepts */
            parser_t p;
            memset(&p, 0, sizeof(p));
            rc_t out;
            bool ok = false;
            for (unsigned i = 0; i < len; ++i) {
                ok = crsf_push(&p, frame[i], &out);
                CHECK(ok == (i == len - 1u), "valid CRSF frame len=%u failed at byte %u", len, i);
            }

            /* Flipping any bit in bytes 1..len-1 (or invalid addr) must reject */
            for (unsigned byte_i = 0; byte_i < len; ++byte_i) {
                uint8_t bad[RC_MAX];
                memcpy(bad, frame, len);
                bad[byte_i] ^= (byte_i == 0u) ? 0x01u : 0x80u;
                memset(&p, 0, sizeof(p));
                for (unsigned i = 0; i < len; ++i) {
                    CHECK(!crsf_push(&p, bad[i], &out),
                          "corrupted CRSF frame len=%u byte=%u accepted", len, byte_i);
                }
                neg_checks++;
            }

            /* Truncated prefix containing valid header must still resync to next frame */
            memset(&p, 0, sizeof(p));
            for (unsigned i = 0; i < 7u; ++i) {
                CHECK(!crsf_push(&p, frame[i], &out), "truncated prefix accepted");
            }
            for (unsigned i = 0; i < len; ++i) {
                CHECK(crsf_push(&p, frame[i], &out) == (i == len - 1u),
                      "resync after truncation failed");
            }
            neg_checks++;
        }
    }

    /* 6. Boundary values (no invented restrictions): all-zero low bytes uid[2..3]
     *    with non-zero high bytes, and out-of-range CRSF channels 0..2047 clamp. */
    {
        const uint8_t low_zero[4] = {0x01, 0x00, 0x00, 0x00};
        link_t lz;
        link_init(&lz, low_zero, 4u);
        uint8_t ref_hop[HOPS];
        ref_fhss_build(low_zero, ref_hop);
        check_fhss_invariants(lz.hop, low_zero);
        CHECK(memcmp(lz.hop, ref_hop, HOPS) == 0, "low-zero UID hop mismatch");

        rc_t extremes;
        for (unsigned i = 0; i < CHANNELS; ++i) extremes.ch[i] = (i & 1u) ? 2047u : 0u;
        uint8_t p_ext[8];
        packet(&lz, 2u, &extremes, p_ext);
        ref_verify_rc_unpack(p_ext, 2u, &extremes, false);
        neg_checks += 2u;
    }

    printf("Phase 4 (negative): %u fault/rejection checks passed "
           "(UID parity/bytes, 255x5 stale/wrapped nonces, 4x64 bit flips, "
           "disallowed types/v3, drift/tlm/leak faults, CRSF corruption/resync)\n",
           neg_checks);
}

int main(void) {
    ref_init_tables();

    run_stats_t fleet, endurance;
    memset(&fleet, 0, sizeof(fleet));
    memset(&endurance, 0, sizeof(endurance));

    phase_fleet(&fleet);
    phase_endurance(&endurance);
    phase_boundaries();
    phase_negative_cases();

    uint64_t total_slots = fleet.slots + endurance.slots;
    uint64_t total_uplinks = fleet.uplinks + endurance.uplinks;
    uint64_t total_tlm = fleet.tlm_reserved + endurance.tlm_reserved;
    printf("PASS long_uid: %" PRIu64 " total scheduled slots (%.3f h equivalent at 250 Hz), "
           "%" PRIu64 " uplink packets 100%% byte-exact, %" PRIu64 " TLM slots verified, "
           "%u synthetic UID tails (both parities)\n",
           total_slots, (double)total_slots * (double)SLOT_US / 3.6e9,
           total_uplinks, total_tlm, (unsigned)FLEET_TOTAL_UIDS);
    return 0;
}
