/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "t5s3_epd_scan.h"

#include <string.h>

#include <pbl/kernel/section.h>

#define MAX_GROUPS (sizeof(((struct t5s3_epd_frame *)0)->lo) / sizeof(uint16_t))

// Eight pixels as two panel bytes, the first byte in the high half and each byte's first pixel
// in its high bits: 11 where a bit is set. Gate rows run against the framebuffer's rows unless
// flipped, so the first framebuffer row is the last panel pixel.
static uint16_t s_lut_rev[256];
static uint16_t s_lut_fwd[256];

void t5s3_epd_luts_init(void) {
  for (uint32_t b = 0U; b < 256U; b++) {
    uint16_t rev = 0U;
    uint16_t fwd = 0U;

    for (uint32_t t = 0U; t < 8U; t++) {
      if ((b >> t) & 1U) {
        rev |= (uint16_t)(3U << (14U - 2U * (7U - t)));
        fwd |= (uint16_t)(3U << (14U - 2U * t));
      }
    }
    s_lut_rev[b] = rev;
    s_lut_fwd[b] = fwd;
  }
}

static uint32_t prv_erase_passes(const struct t5s3_epd_frame *f) {
  return (uint32_t)f->drive + 2U * f->prime;
}

uint32_t t5s3_epd_discover(struct t5s3_epd_frame *f, uint16_t y0, uint16_t y1) {
  const uint32_t groups = f->width / 8U;

  f->to_black = false;
  f->to_white = false;
  if (groups > MAX_GROUPS || y1 >= f->height || y0 > y1) {
    return 0U;
  }
  if (f->reinforce) {
    for (uint32_t k = 0U; k < groups; k++) {
      f->lo[k] = (uint16_t)(y0 / 8U);
      f->hi[k] = (uint16_t)(y1 / 8U);
    }
    f->to_black = true;
    f->to_white = true;
    return prv_erase_passes(f);
  }
  for (uint32_t k = 0U; k < groups; k++) {
    f->lo[k] = UINT16_MAX;
    f->hi[k] = 0U;
  }

  for (uint32_t y = y0; y <= y1; y++) {
    const uint8_t *g = &f->glass[y * f->glass_pitch];
    const uint8_t *n = &f->fb[y * f->fb_pitch];
    const uint8_t inv = f->invert ? 0xffU : 0U;

    for (uint32_t k = 0U; k < groups; k++) {
      const uint8_t nk = (uint8_t)(n[k] ^ inv);
      if (g[k] == nk) {
        continue;
      }
      if (g[k] & ~nk) {
        f->to_black = true;
      }
      if (~g[k] & nk) {
        f->to_white = true;
      }
      if (f->lo[k] == UINT16_MAX) {
        f->lo[k] = (uint16_t)(y / 8U);
      }
      f->hi[k] = (uint16_t)(y / 8U);
    }
  }

  uint32_t passes = f->to_black ? f->drive : 0U;
  if (f->to_white && prv_erase_passes(f) > passes) {
    passes = prv_erase_passes(f);
  }
  return passes;
}

void t5s3_epd_codes(const struct t5s3_epd_frame *f, uint32_t pass, struct t5s3_epd_codes *codes) {
  uint32_t black = pass < f->drive ? T5S3_EPD_DARKEN : T5S3_EPD_FLOAT;
  uint32_t white = T5S3_EPD_FLOAT;

  // An erase: darken first, then whiten for as long again as the darkens and the drive
  if (pass < f->prime) {
    white = T5S3_EPD_DARKEN;
  } else if (pass < prv_erase_passes(f)) {
    white = T5S3_EPD_WHITEN;
  }
  codes->black = (uint16_t)(black * 0x5555U);
  codes->white = (uint16_t)(white * 0x5555U);
}

// Runs for every group of every pass, with the row before it on the wire: from RAM
PBL_SECTION_RAM bool t5s3_epd_build_group(const struct t5s3_epd_frame *f,
                                          const struct t5s3_epd_codes *codes, uint32_t group,
                                          uint8_t *rows, uint32_t row_bytes) {
  const uint32_t groups = f->width / 8U;
  const uint32_t k = f->flip ? groups - 1U - group : group;
  const uint32_t y_off = (f->scan_width - f->height) / 2U;
  const uint16_t *lut = f->flip ? s_lut_fwd : s_lut_rev;

  memset(rows, 0, 8U * row_bytes);
  if (f->lo[k] > f->hi[k]) {
    return false;
  }

  for (uint32_t m = f->lo[k]; m <= f->hi[k]; m++) {
    const uint8_t *g = &f->glass[8U * m * f->glass_pitch + k];
    const uint8_t *n = &f->fb[8U * m * f->fb_pitch + k];
    uint64_t tb = 0U;
    uint64_t tw = 0U;

    for (uint32_t t = 0U; t < 8U; t++) {
      // Reinforcing, each pixel is driven as if it came from the opposite of what it shows
      const uint8_t new = f->reinforce ? g[t * f->glass_pitch]
                                       : (uint8_t)(n[t * f->fb_pitch] ^ (f->invert ? 0xffU : 0U));
      const uint8_t old = f->reinforce ? (uint8_t)~new : g[t * f->glass_pitch];

      tb |= (uint64_t)(uint8_t)(old & ~new) << (8U * t);
      tw |= (uint64_t)(uint8_t)(~old & new) << (8U * t);
    }
    if ((tb | tw) == 0U) {
      continue;
    }
    tb = t5s3_epd_transpose8(tb);
    tw = t5s3_epd_transpose8(tw);

    const uint32_t base =
        f->flip ? (y_off + 8U * m) / 4U : (f->scan_width - y_off - 8U * m - 8U) / 4U;
    for (uint32_t i = 0U; i < 8U; i++) {
      const uint32_t bit = f->flip ? 7U - i : i;
      const uint8_t b = (uint8_t)(tb >> (8U * bit));
      const uint8_t w = (uint8_t)(tw >> (8U * bit));

      if ((b | w) == 0U) {
        continue;
      }
      const uint16_t v = (uint16_t)((lut[b] & codes->black) | (lut[w] & codes->white));
      rows[i * row_bytes + base] = (uint8_t)(v >> 8);
      rows[i * row_bytes + base + 1U] = (uint8_t)v;
    }
  }
  return true;
}

void t5s3_epd_commit(const struct t5s3_epd_frame *f, uint16_t y0, uint16_t y1) {
  for (uint32_t y = y0; y <= y1 && y < f->height; y++) {
    for (uint32_t k = 0U; k < f->width / 8U; k++) {
      f->glass[y * f->glass_pitch + k] =
          (uint8_t)(f->fb[y * f->fb_pitch + k] ^ (f->invert ? 0xffU : 0U));
    }
  }
}
