/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdint.h>

// Where the PSRAM is mapped on the data bus: after the flash, at most 8 MiB of it
#define ESP32S3_PSRAM_BASE   (0x3c000000U + CONFIG_FLASH_SIZE)
#define ESP32S3_PSRAM_WINDOW 0x800000U

struct esp32s3_psram_info {
  // How far the bring-up got: 5 when it is mapped
  int stage;
  // Bytes mapped, 0 for none
  uint32_t size;
  // The word read back after writing 0x5a6b7c8d
  uint32_t check;
  // Mode registers 0 to 9 as read
  uint8_t mr[10];
  // MR0-1 read before anything was written, then two words written to two addresses, read back
  uint32_t probe[3];
  // IO_MUX of GPIO26 to GPIO37 before the bring-up
  uint32_t iomux[12];
};

extern struct esp32s3_psram_info esp32s3_psram;

// Brings the PSRAM up and maps it at ESP32S3_PSRAM_BASE. Returns 0, or -1 with
// esp32s3_psram.stage telling how far it got.
int esp32s3_psram_init(void);
