/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include <pbl/drivers/display.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/i2c.h>
#include <pbl/drivers/pinctrl.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>

/**
 * @defgroup drivers_display_t5s3_epd LilyGO T5S3 e-paper
 * @ingroup drivers_display
 * @brief @ref drivers_display driver for the ED047TC1 panel of the LilyGO T5S3 4.7" PRO.
 *
 * The panel has no controller: the SoC's LCD_CAM peripheral clocks each gate row's source
 * data out on an 8-bit bus by GDMA, and GPIOs drive the row timing. A TPS65185 PMIC makes the
 * drive voltages, with its enables and PWR_GOOD on a PCA9555 expander.
 *
 * The driver keeps what the glass shows, one bit a framebuffer pixel, and drives only pixels
 * that change, at a constant pass period so every row gets the same dose: white to black with
 * a run of darkens, black to white with the same run primed by darkens and matched by extra
 * whitens, which erases cleanly and keeps the charge balanced. Updates run on a thread of the
 * driver and complete from it; the panel is powered down once idle.
 * @{
 */

/** @cond INTERNAL_HIDDEN */
struct pbl_display_t5s3_epd_state {
  struct pbl_thread thread;
  struct pbl_sem wake;
  struct pbl_display_buffer buf;
  bool pending;
  uint16_t y0;
  uint16_t y1;
  bool rotated;
  bool clear;
  bool refresh;
  bool dirty;
  uint16_t dirty_y0;
  uint16_t dirty_y1;
  volatile uint32_t last_input_ms;
  uint32_t last_frame_ms;
  uint32_t last_clean_ms;
  bool powered;
  bool ready;
  uint8_t expander_out;
};
/** @endcond */

/** @brief LilyGO T5S3 e-paper display. */
struct pbl_display_t5s3_epd {
  /** Display. */
  struct pbl_display disp;
  /** Driver runtime state. */
  struct pbl_display_t5s3_epd_state *state;
  /** TPS65185 PMIC. */
  struct pbl_i2c_dev pmic;
  /** PCA9555 expander with the PMIC's enables. */
  struct pbl_i2c_dev expander;
  /** Data bus and its clock. */
  const struct pbl_pinctrl_state *bus;
  /** Source start pulse. */
  struct pbl_gpio sph;
  /** Source latch enable. */
  struct pbl_gpio le;
  /** Gate start pulse. */
  struct pbl_gpio spv;
  /** Gate clock. */
  struct pbl_gpio ckv;
  /** Panel width as mounted, in pixels. */
  uint16_t panel_width;
  /** Panel height as mounted, in pixels. */
  uint16_t panel_height;
  /** Panel pixels per framebuffer pixel, in each direction. */
  uint8_t scale;
  /** Panel mounted a quarter turn. */
  bool quarter;
  /** Darken passes from white to black. */
  uint8_t drive_passes;
  /** Darkens priming each erase from black to white. */
  uint8_t erase_prime;
  /** Pass period, in microseconds. */
  uint32_t pass_us;
  /** Idle time before the panel's drive voltages are turned off, in milliseconds. */
  uint32_t power_off_ms;
  /** Passes of an update while the UI is being used, with no darkening first. */
  uint8_t fast_passes;
  /** Passes cleaning the rows fast updates left, once input settles. */
  uint8_t clean_passes;
  /** How long after a touch or press an update counts as interactive, in milliseconds. */
  uint32_t interact_ms;
  /**
   * Quiet time after the last input and frame before the clean, and the most time between
   * frames that keeps an animation fast, in milliseconds.
   */
  uint32_t settle_ms;
  /** Time asleep after which the whole panel is freshened, in seconds; 0 for never. */
  uint32_t idle_refresh_s;
};

/** @cond INTERNAL_HIDDEN */
extern const struct pbl_display_ops pbl_display_t5s3_epd_ops;
/** @endcond */

/**
 * @brief Define a LilyGO T5S3 e-paper display.
 *
 * @param sym Symbol of the display.
 * @param _name Name.
 * @param _bus I2C bus of the PMIC and the expander.
 * @param _pmic_addr TPS65185 address.
 * @param _exp_addr PCA9555 address.
 * @param _pins Data bus pin state.
 * @param _sph Source start pulse GPIO.
 * @param _le Source latch enable GPIO.
 * @param _spv Gate start pulse GPIO.
 * @param _ckv Gate clock GPIO.
 * @param _width Framebuffer width, in pixels, before @ref PBL_DISPLAY_FRAMEBUFFER_SCALE.
 * @param _height Framebuffer height, in pixels, before @ref PBL_DISPLAY_FRAMEBUFFER_SCALE.
 * @param _panel_width Panel width as mounted, in pixels.
 * @param _panel_height Panel height as mounted, in pixels.
 * @param _scale Panel pixels per framebuffer pixel, before @ref PBL_DISPLAY_FRAMEBUFFER_SCALE.
 * @param _rotation Panel mounting rotation, counter-clockwise: 90 or 270 degrees.
 * @param _drive Darken passes from white to black.
 * @param _prime Darkens priming an erase.
 * @param _pass_us Pass period, in microseconds.
 * @param _off_ms Idle time before the panel is powered down, in milliseconds.
 * @param _fast Passes of an update while the UI is being used.
 * @param _clean Passes cleaning what fast updates left.
 * @param _interact_ms How long after input an update counts as interactive, in milliseconds.
 * @param _idle_refresh_s Time asleep after which the panel is freshened, in seconds.
 * @param _settle_ms Quiet time after input and frames before the clean, and the most time
 *                   between frames that keeps an animation fast, in milliseconds.
 */
#define PBL_DISPLAY_T5S3_EPD_DEFINE(sym, _name, _bus, _pmic_addr, _exp_addr, _pins, _sph, _le,     \
                                    _spv, _ckv, _width, _height, _panel_width, _panel_height,      \
                                    _scale, _rotation, _drive, _prime, _pass_us, _off_ms, _fast,   \
                                    _clean, _interact_ms, _settle_ms, _idle_refresh_s)             \
  static_assert((_scale) == PBL_DISPLAY_FRAMEBUFFER_SCALE,                                         \
                "framebuffer at the panel's resolution");                                          \
  static_assert((_rotation) == 90 || (_rotation) == 270, "panel mounted a quarter turn");          \
  static_assert((_width) * (_scale) <= (_panel_width) && (_height) * (_scale) <= (_panel_height),  \
                "framebuffer larger than the panel");                                              \
  static_assert((_width) * (_scale) % 8 == 0 && (_height) * (_scale) % 8 == 0 &&                   \
                    ((_panel_height) - (_height) * (_scale)) % 16 == 0,                            \
                "framebuffer bytes on whole groups of panel columns");                             \
  static_assert((_drive) >= 1 && (_drive) + 2 * (_prime) <= 32, "drive and erase passes");         \
  static_assert((_fast) >= 1 && (_fast) <= 32 && (_clean) >= 1 && (_clean) <= 32,                  \
                "fast and clean passes");                                                          \
  static struct pbl_display_t5s3_epd_state sym##_state;                                            \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                                   \
  PBL_DEVICE_INSTANCE(sym, struct pbl_display_t5s3_epd, struct pbl_display, disp) {                \
    .disp = PBL_DISPLAY_INIT(sym, _name, &(_bus)->dev, &pbl_display_t5s3_epd_ops,                  \
                             (_width) * PBL_DISPLAY_FRAMEBUFFER_SCALE,                             \
                             (_height) * PBL_DISPLAY_FRAMEBUFFER_SCALE, PBL_DISPLAY_FORMAT_MONO,   \
                             (_rotation) >= 180),                                                  \
    .state = &sym##_state, .pmic = PBL_I2C_DEV(_bus, _pmic_addr),                                  \
    .expander = PBL_I2C_DEV(_bus, _exp_addr), .bus = (_pins), .sph = _sph, .le = _le, .spv = _spv, \
    .ckv = _ckv, .panel_width = (_panel_width), .panel_height = (_panel_height), .scale = 1U,      \
    .quarter = true, .drive_passes = (_drive), .erase_prime = (_prime), .pass_us = (_pass_us),     \
    .power_off_ms = (_off_ms), .fast_passes = (_fast), .clean_passes = (_clean),                   \
    .interact_ms = (_interact_ms), .settle_ms = (_settle_ms), .idle_refresh_s = (_idle_refresh_s), \
  }

/** @} */
