// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdint.h>
#include <stdbool.h>

enum { CHANNELS = 16, HOPS = 240, SLOT_US = 4000, RC_LEN = 26, RC_MAX = RC_LEN+1 };
typedef struct { uint8_t bytes[RC_MAX], used; } parser_t;
typedef struct { uint16_t ch[CHANNELS]; } rc_t;
typedef struct { uint8_t uid[4], hop[HOPS], version; bool telemetry, ack, early_sync, band_sync; } link_t;
bool crsf_push(parser_t *p, uint8_t byte, rc_t *out);
void link_init(link_t *l, const uint8_t uid[4], unsigned version);
uint8_t channel(const link_t *l, uint32_t slot);
void packet(const link_t *l, uint32_t slot, const rc_t *rc, uint8_t data[8]);
bool valid_downlink(const link_t *l, uint8_t nonce, const uint8_t data[8]);
void crsf_stats(const uint8_t packet[8], uint8_t msg[14]);
