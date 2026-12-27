// SPDX-License-Identifier: GPL-3.0-or-later
// ExpressLRS v3.6.4 / v4 OTA4 Wide, 250 Hz, no model match.
#include "link.h"
#include <string.h>

static uint8_t crc8(const uint8_t *b, unsigned n) {
    uint8_t crc = 0;
    while (n--) {
        crc ^= *b++;
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc << 1) ^ ((crc & 128) ? 0xd5 : 0);
    }
    return crc;
}

bool crsf_push(parser_t *p, uint8_t byte, rc_t *out) {
    // Sliding prefix check recovers even if a truncated frame contains the next address.
    uint8_t *b = p->bytes;
    b[p->used++] = byte;
    while (p->used) {
        if ((b[0] == 0xee || b[0] == 0xc8) && (p->used < 2 || b[1] == RC_LEN-2 || b[1] == RC_MAX-2)
            && (p->used < 3 || b[2] == 0x16)) {
            if (p->used < 2 || p->used < b[1]+2) return false;
            // Accept the optional CRSF status byte in the CRC. Only unpack the
            // 16 channels. The bench never uses commanded arming (see run).
            if (crc8(b + 2, b[1]-1) == b[b[1]+1]) {
                uint32_t bits = 0;
                unsigned n = 0, pos = 3;
                for (int i = 0; i < CHANNELS; ++i) {
                    while (n < 11) { bits |= (uint32_t)b[pos++] << n; n += 8; }
                    out->ch[i] = bits & 2047;
                    bits >>= 11;
                    n -= 11;
                }
                p->used = 0;
                return true;
            }
        }
        --p->used;
        memmove(b, b + 1, p->used);
    }
    return false;
}

void link_init(link_t *l, const uint8_t uid[4], unsigned version) {
    l->version = version;
    l->band_sync = l->early_sync = l->telemetry = l->ack = false;
    unsigned sync = version == 4 ? 40 : 41;
    memcpy(l->uid, uid, 4);
    uint32_t seed = ((uint32_t)uid[0] << 24 | uid[1] << 16 | uid[2] << 8 | uid[3]) ^ version;
    for (unsigned base = 0; base < HOPS; base += 80) {
        uint8_t *block = l->hop + base;
        for (unsigned i = 0; i < 80; ++i) block[i] = i;
        block[0] = sync;
        block[sync] = 0;
        for (unsigned i = 1; i < 80; ++i) {
            seed = (214013u * seed + 2531011u) & 0x7fffffffu;
            unsigned j = 1 + (seed >> 16) % 79;
            uint8_t temp = block[j];
            block[j] = block[i];
            block[i] = temp;
        }
    }
}

uint8_t channel(const link_t *l, uint32_t slot) { return l->hop[slot / 4 % HOPS]; }

static unsigned stick(unsigned v) {
    return v <= 172 ? 0 : v >= 1811 ? 1023 : ((v - 172) * 1023 + 819) / 1639;
}
static unsigned aux(unsigned v) {
    return v <= 191 ? 0 : v >= 1792 ? 127 : (v - 191) * 128 / 1602;
}

static unsigned checksum(const link_t *l, uint8_t nonce, const uint8_t d[8]) {
    unsigned crc = ((l->uid[2] << 8) | l->uid[3]);
    crc ^= l->version == 4 ? (4 << 8) ^ (d[0] == 2 ? 0 : nonce) : 3;
    for (unsigned i = 0; i < 7; ++i) {
        crc ^= d[i] << 6;
        for (int k = 0; k < 8; ++k)
            crc = ((crc << 1) ^ ((crc & 0x2000) ? 0x2e57 : 0)) & 0x3fff;
    }
    return crc;
}

bool valid_downlink(const link_t *l, uint8_t nonce, const uint8_t data[8]) {
    uint8_t d[8];
    memcpy(d,data,8);
    d[0] &= 3;
    unsigned expected = ((unsigned)(data[0] >> 2) << 8) | data[7];
    return l->version == 4 && d[0] < 2 && checksum(l,nonce,d) == expected;
}

void packet(const link_t *l, uint32_t slot, const rc_t *rc, uint8_t d[8]) {
    const uint8_t nonce = slot, index = slot / 4 % HOPS;
    // Optional S3 fixture experiment. One extra sync every two telemetry
    // periods during the first 80 hops. Offset 5 is slot 1 of a hop,
    // away from the reply at offset 0 and the normal sync at slot 1.
    bool extra = l->early_sync && l->version == 4 && l->telemetry &&
                 slot < 80 * 4 && slot % 32 == 5;
    // The pinned S3 searches 2440 MHz +/- 7.45 MHz. Allow at least
    // one earlier uplink on the hop for delimiter detection. Keep slot
    // 14 as RC: this RX plans the next reply before it processes slot 15.
    if (l->band_sync && l->version == 4 && l->telemetry && slot < 4*HOPS && slot%4 == 2 && slot%16 != 14) {
        unsigned ch = l->hop[index];
        extra = ch >= 33 && ch <= 47 && ch != 40;
    }
    if (extra || (index % 80 == 0 && slot % 4 == 1)) {
        d[0] = 2;
        d[1] = index;
        d[2] = nonce;
        if (l->version == 4) {
            d[3] = 27; // RATE_LORA_2G4_250HZ
            d[4] = l->telemetry ? 4 << 1 : 0;  // Wide, TLM 1:16 or off
            memcpy(d + 5, l->uid + 2, 2);
        } else {
            d[3] = 6 << 4;  // SX128x rate index 6, TLM off, Wide
            memcpy(d + 4, l->uid + 1, 3);
        }
    } else {
        d[0] = l->version == 4 ? 0 : (1 + slot % 4) << 2;
        uint64_t bits = 0;
        for (unsigned i = 0; i < 4; ++i) bits |= (uint64_t)stick(rc->ch[i]) << (10 * i);
        for (unsigned i = 0; i < 5; ++i) d[1 + i] = bits >> (8 * i);
        unsigned n = (nonce + ((nonce >> 3) & 1)) & 7;
        d[6] = ((rc->ch[4] > 992) << 7) | (n == 7 ? 0 : aux(rc->ch[5 + n]) >> (l->version == 4));
        if (l->version == 4 && l->ack) d[6] |= 64;
    }
    unsigned crc = checksum(l,nonce,d);
    d[0] = (d[0] & 3) | ((crc >> 8) << 2);
    d[7] = crc;
}

// CRSF link statistics. A zero TX power and zero downlink fields mean
// unavailable here. Never infer calibrated power from the S3 gain index.
void crsf_stats(const uint8_t packet[8], uint8_t msg[14]) {
    uint8_t out[14] = {0xc8,12,0x14,-(packet[2]&127),-(packet[3]&127),packet[4]&127,
                       (uint8_t)((int8_t)packet[5]/4),packet[2]>>7,27,0,0,0,0,0};
    out[13] = crc8(out+2,11);
    memcpy(msg,out,14);
}
