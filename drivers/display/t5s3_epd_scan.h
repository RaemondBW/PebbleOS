/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

// Which panel pixel gets which drive on each pass, for t5s3_epd.c. Hardware-free, so the host
// tests run it.
//
// The panel is mounted a quarter turn: a gate row is one framebuffer column and runs along the
// framebuffer's rows. Eight gate rows are one byte column of the 1-bit framebuffer, so a group
// is built from 8x8 bit blocks, transposed.

#include <stdbool.h>
#include <stdint.h>

// Longest gate row, in pixels
#define T5S3_EPD_SCAN_WIDTH 960U
// Largest framebuffer, at one bit a pixel
// The largest framebuffer: the panel's 960 rows of 540 pixels, in whole bytes
#define T5S3_EPD_MAX_GROUPS  68U
#define T5S3_EPD_GLASS_BYTES (536U * 960U / 8U)

// Drive codes, two bits a panel pixel
#define T5S3_EPD_FLOAT  0U
#define T5S3_EPD_DARKEN 1U
#define T5S3_EPD_WHITEN 2U

struct t5s3_epd_frame {
  // What the glass shows, 1 bit a pixel, 1 for white, glass_pitch bytes a row
  uint8_t *glass;
  uint32_t glass_pitch;
  // The new frame, in the same format
  const uint8_t *fb;
  uint32_t fb_pitch;
  // Framebuffer size
  uint16_t width;
  uint16_t height;
  // Gate row length, the panel height as mounted
  uint16_t scan_width;
  // Turned 180 degrees from the mounting rotation
  bool flip;
  // Darkens from white to black, and the darkens priming an erase
  uint8_t drive;
  uint8_t prime;
  // Drive every pixel of the rows toward what the glass shows, black darker and white whiter,
  // rather than the changes from the glass to the new frame: fb is not read
  bool reinforce;
  // The new frame is the opposite of fb
  bool invert;
  // Filled by t5s3_epd_discover(): the rows of each byte column that change, in blocks of 8
  uint16_t lo[T5S3_EPD_MAX_GROUPS];
  uint16_t hi[T5S3_EPD_MAX_GROUPS];
  bool to_black;
  bool to_white;
};

// One pass's codes, spread across two bits of every pixel
struct t5s3_epd_codes {
  uint16_t black;
  uint16_t white;
};

void t5s3_epd_luts_init(void);

// Find what changes between rows y0 and y1, inclusive. Returns the passes it takes, 0 for none.
uint32_t t5s3_epd_discover(struct t5s3_epd_frame *f, uint16_t y0, uint16_t y1);

void t5s3_epd_codes(const struct t5s3_epd_frame *f, uint32_t pass, struct t5s3_epd_codes *codes);

// Build the eight gate rows of byte column group (in scan order), row_bytes apart from rows.
// Returns false if they drive nothing: all floats.
bool t5s3_epd_build_group(const struct t5s3_epd_frame *f, const struct t5s3_epd_codes *codes,
                          uint32_t group, uint8_t *rows, uint32_t row_bytes);

// Record rows y0 to y1 of the frame as shown.
void t5s3_epd_commit(const struct t5s3_epd_frame *f, uint16_t y0, uint16_t y1);

// Transpose an 8x8 bit block: bit c of byte r becomes bit r of byte c.
static inline uint64_t t5s3_epd_transpose8(uint64_t x) {
  uint64_t t;

  t = (x ^ (x >> 7)) & 0x00aa00aa00aa00aaULL;
  x = x ^ t ^ (t << 7);
  t = (x ^ (x >> 14)) & 0x0000cccc0000ccccULL;
  x = x ^ t ^ (t << 14);
  t = (x ^ (x >> 28)) & 0x00000000f0f0f0f0ULL;
  x = x ^ t ^ (t << 28);

  return x;
}
