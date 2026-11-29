/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "geometry.h"
#include "t5s3_epd_scan.h"

#include <stdlib.h>
#include <string.h>

#include <clar.h>

// The T5S3: 480x800 centred on the 540x960 panel, mounted a quarter turn
#define W         480U
#define H         800U
#define PW        540U
#define PH        960U
#define ROW_BYTES (PH / 4U + 4U)
#define FB_PITCH  64U

static uint8_t s_glass[W / 8U * H];
static uint8_t s_fb[FB_PITCH * H];
static uint8_t s_rows[8U * ROW_BYTES];

static uint32_t prv_code(const uint8_t *row, uint32_t cx) {
  return (row[cx / 4U] >> (6U - 2U * (cx % 4U))) & 3U;
}

static uint32_t prv_bit(const uint8_t *buf, uint32_t pitch, uint32_t x, uint32_t y) {
  return (buf[y * pitch + x / 8U] >> (x % 8U)) & 1U;
}

static void prv_frame(struct t5s3_epd_frame *f, bool flip) {
  *f = (struct t5s3_epd_frame){
    .glass = s_glass,
    .glass_pitch = W / 8U,
    .fb = s_fb,
    .fb_pitch = FB_PITCH,
    .width = W,
    .height = H,
    .scan_width = PH,
    .flip = flip,
    .drive = 9U,
    .prime = 3U,
  };
}

// A random glass, and a new frame differing from it in some columns of some rows
static void prv_fill(unsigned seed) {
  srand(seed);
  for (uint32_t i = 0U; i < sizeof(s_glass); i++) {
    s_glass[i] = (uint8_t)rand();
  }
  memset(s_fb, 0, sizeof(s_fb));
  for (uint32_t y = 0U; y < H; y++) {
    for (uint32_t k = 0U; k < W / 8U; k++) {
      const uint8_t g = s_glass[y * (W / 8U) + k];
      s_fb[y * FB_PITCH + k] = (y > 100U && y < 600U && k % 7U < 3U) ? (uint8_t)rand() : g;
    }
  }
}

// Every panel pixel of every pass against the display geometry's own mapping
static void prv_check(bool flip) {
  struct t5s3_epd_frame f;
  const struct display_geometry g = {
    .width = W,
    .height = H,
    .panel_width = PW,
    .panel_height = PH,
    .scale = 1U,
    .quarter = true,
  };

  prv_fill(flip ? 2U : 1U);
  prv_frame(&f, flip);
  t5s3_epd_luts_init();
  const uint32_t passes = t5s3_epd_discover(&f, 0U, H - 1U);
  cl_assert_equal_i(passes, 15);

  for (uint32_t pass = 0U; pass < passes; pass++) {
    const uint32_t black = pass < 9U ? T5S3_EPD_DARKEN : T5S3_EPD_FLOAT;
    const uint32_t white = pass < 3U ? T5S3_EPD_DARKEN : T5S3_EPD_WHITEN;
    struct t5s3_epd_codes codes;

    t5s3_epd_codes(&f, pass, &codes);
    for (uint32_t group = 0U; group < W / 8U; group++) {
      t5s3_epd_build_group(&f, &codes, group, s_rows, ROW_BYTES);
      for (uint32_t i = 0U; i < 8U; i++) {
        const uint32_t cy = (PW - W) / 2U + 8U * group + i;
        const int32_t x = display_geometry_across(&g, flip, cy);
        const uint8_t *row = &s_rows[i * ROW_BYTES];

        cl_assert(x >= 0);
        for (uint32_t cx = 0U; cx < PH; cx++) {
          const int32_t y = display_geometry_along(&g, flip, cx);
          uint32_t want = T5S3_EPD_FLOAT;

          if (y >= 0) {
            const uint32_t old = prv_bit(s_glass, W / 8U, (uint32_t)x, (uint32_t)y);
            const uint32_t new = prv_bit(s_fb, FB_PITCH, (uint32_t)x, (uint32_t)y);
            if (old && !new) {
              want = black;
            } else if (!old && new) {
              want = white;
            }
          }
          cl_assert_equal_i(prv_code(row, cx), want);
        }
        for (uint32_t b = PH / 4U; b < ROW_BYTES; b++) {
          cl_assert_equal_i(row[b], 0);
        }
      }
    }
  }

  t5s3_epd_commit(&f, 0U, H - 1U);
  cl_assert_equal_i(t5s3_epd_discover(&f, 0U, H - 1U), 0);
}

void test_t5s3_epd_scan__transpose(void) {
  srand(3U);
  for (uint32_t n = 0U; n < 1000U; n++) {
    const uint64_t x = ((uint64_t)rand() << 40) ^ ((uint64_t)rand() << 20) ^ (uint64_t)rand();
    const uint64_t t = t5s3_epd_transpose8(x);

    for (uint32_t r = 0U; r < 8U; r++) {
      for (uint32_t c = 0U; c < 8U; c++) {
        cl_assert_equal_i((x >> (8U * r + c)) & 1U, (t >> (8U * c + r)) & 1U);
      }
    }
  }
}

void test_t5s3_epd_scan__mapping(void) {
  prv_check(false);
}

void test_t5s3_epd_scan__mapping_flipped(void) {
  prv_check(true);
}

void test_t5s3_epd_scan__passes(void) {
  struct t5s3_epd_frame f;

  // Only darkens: the drive alone
  memset(s_glass, 0xff, sizeof(s_glass));
  memset(s_fb, 0xff, sizeof(s_fb));
  s_fb[10U * FB_PITCH + 3U] = 0x0fU;
  prv_frame(&f, false);
  cl_assert_equal_i(t5s3_epd_discover(&f, 0U, H - 1U), 9);
  cl_assert(f.to_black && !f.to_white);

  // Only rows outside the update range change: nothing to do
  cl_assert_equal_i(t5s3_epd_discover(&f, 11U, H - 1U), 0);

  // An erase: primed and balanced
  memset(s_glass, 0x00, sizeof(s_glass));
  memset(s_fb, 0x00, sizeof(s_fb));
  s_fb[10U * FB_PITCH + 3U] = 0x01U;
  cl_assert_equal_i(t5s3_epd_discover(&f, 0U, H - 1U), 15);
  cl_assert(!f.to_black && f.to_white);
}

// Reinforcing drives every pixel of the rows toward what the glass shows, with no prime
void test_t5s3_epd_scan__reinforce(void) {
  struct t5s3_epd_frame f;
  const struct display_geometry g = {
    .width = W,
    .height = H,
    .panel_width = PW,
    .panel_height = PH,
    .scale = 1U,
    .quarter = true,
  };

  prv_fill(4U);
  prv_frame(&f, false);
  f.drive = 6U;
  f.prime = 0U;
  f.reinforce = true;
  t5s3_epd_luts_init();
  cl_assert_equal_i(t5s3_epd_discover(&f, 64U, 127U), 6);

  struct t5s3_epd_codes codes;
  t5s3_epd_codes(&f, 0U, &codes);
  for (uint32_t group = 0U; group < W / 8U; group++) {
    t5s3_epd_build_group(&f, &codes, group, s_rows, ROW_BYTES);
    for (uint32_t i = 0U; i < 8U; i++) {
      const uint32_t cy = (PW - W) / 2U + 8U * group + i;
      const int32_t x = display_geometry_across(&g, false, cy);
      const uint8_t *row = &s_rows[i * ROW_BYTES];

      for (uint32_t cx = 0U; cx < PH; cx++) {
        const int32_t y = display_geometry_along(&g, false, cx);
        uint32_t want = T5S3_EPD_FLOAT;

        if (y >= 64 && y <= 127) {
          want = prv_bit(s_glass, W / 8U, (uint32_t)x, (uint32_t)y) ? T5S3_EPD_WHITEN
                                                                    : T5S3_EPD_DARKEN;
        }
        cl_assert_equal_i(prv_code(row, cx), want);
      }
    }
  }
}

// An inverted frame drives as the opposite of fb would, and commits it
void test_t5s3_epd_scan__invert(void) {
  static uint8_t s_inv[sizeof(s_fb)];
  static uint8_t s_rows2[8U * ROW_BYTES];
  struct t5s3_epd_frame f;
  struct t5s3_epd_frame g;

  prv_fill(5U);
  for (uint32_t i = 0U; i < sizeof(s_fb); i++) {
    s_inv[i] = (uint8_t)~s_fb[i];
  }
  t5s3_epd_luts_init();
  prv_frame(&f, false);
  f.invert = true;
  prv_frame(&g, false);
  g.fb = s_inv;
  cl_assert_equal_i(t5s3_epd_discover(&f, 0U, H - 1U), t5s3_epd_discover(&g, 0U, H - 1U));
  for (uint32_t pass = 0U; pass < 15U; pass++) {
    struct t5s3_epd_codes codes;
    t5s3_epd_codes(&f, pass, &codes);
    for (uint32_t group = 0U; group < W / 8U; group++) {
      t5s3_epd_build_group(&f, &codes, group, s_rows, ROW_BYTES);
      t5s3_epd_build_group(&g, &codes, group, s_rows2, ROW_BYTES);
      cl_assert_equal_m(s_rows, s_rows2, sizeof(s_rows2));
    }
  }
  t5s3_epd_commit(&f, 0U, H - 1U);
  for (uint32_t y = 0U; y < H; y++) {
    cl_assert_equal_m(&s_glass[y * (W / 8U)], &s_inv[y * FB_PITCH], W / 8U);
  }
}
