// SPDX-License-Identifier: GPL-3.0-only
// Test only.
#pragma once
#include <stdint.h>
typedef struct { int dummy; } pbs_ps4_firmware;
const pbs_ps4_firmware *pbs_ps4_firmware_find(uint32_t);
