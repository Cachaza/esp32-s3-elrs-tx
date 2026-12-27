// SPDX-License-Identifier: GPL-3.0-or-later
// Stands in for lib/OPTIONS/options.h, whose firmware layout needs Arduino's
// String and flash streams. These are the only members the tested code reads.
#pragma once
#include <stdint.h>
typedef struct {
    uint8_t domain;    // 0 is ISM2G4 on SX128x builds
    bool is_airport;
    bool lock_on_first_connection;
} firmware_options_t;
extern firmware_options_t firmwareOptions;
extern const char version[];
extern const char device_name[];
