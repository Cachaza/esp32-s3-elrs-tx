// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "link.h"
enum { TLM_DENOM = 16 };
void telemetry_init(void);
void telemetry_begin(const link_t *link);
int telemetry_capture(uint32_t slot, uint32_t target);
void telemetry_report(void);
void telemetry_check(void);
bool telemetry_ack(void);
