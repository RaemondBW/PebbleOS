/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

// ED047TC1 e-paper on the LilyGO T5S3 4.7" PRO, scanned by the SoC.
//
// Each pass clocks every gate row out once: LCD_CAM sends the row's source data, two bits a
// pixel (01 darken, 10 whiten, 00 float), by GDMA, and GPIOs latch it and step the gate. The
// pass period is constant, so a row's dose is the same however long its data took to build.
// Panel timing and the power sequence follow EPD_Painter (Apache-2.0), on this board.

#include "t5s3_epd_scan.h"

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/display/t5s3_epd.h>
#include <pbl/drivers/gpio/esp32c3.h>
#include <pbl/input/input.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>
#include <pbl/util/misc.h>

#include <devicetree/regs.h>
#include <hardware/esp32c3_gpio.h>
#include <hardware/esp32s3_system.h>

PBL_LOG_MODULE_DECLARE(driver_display, CONFIG_DRIVER_DISPLAY_LOG_LEVEL);

// LCD_CAM, its i8080 transmitter only
#define LCD_CAM_BASE       0x60041000U
#define LCD_CLOCK          0x00U
#define LCD_RGB_YUV        0x10U
#define LCD_USER           0x14U
#define LCD_MISC           0x18U
#define LCD_CTRL           0x1cU
#define LCD_DATA_DOUT_MODE 0x38U

#define LCD_CLOCK_CLKCNT_N   PBL_GENMASK(5, 0)
#define LCD_CLOCK_CLKM_DIV_N PBL_GENMASK(16, 9)
#define LCD_CLOCK_CLK_SEL    PBL_GENMASK(30, 29)
#define LCD_CLOCK_CLK_EN     PBL_BIT(31)
#define LCD_RGB_YUV_BYPASS   PBL_BIT(31)
#define LCD_USER_CYCLELEN    PBL_GENMASK(12, 0)
#define LCD_USER_UPDATE      PBL_BIT(20)
#define LCD_USER_DOUT        PBL_BIT(24)
#define LCD_USER_START       PBL_BIT(27)
#define LCD_USER_RESET       PBL_BIT(28)
#define LCD_MISC_NEXT_FRAME  PBL_BIT(25)
#define LCD_MISC_AFIFO_RESET PBL_BIT(27)

// GDMA, one transmit channel for LCD_CAM
#define GDMA_BASE        0x6003f000U
#define GDMA_OUT(ch)     (GDMA_BASE + 0x60U + 0xc0U * (ch))
#define GDMA_OUT_CONF0   0x00U
#define GDMA_OUT_CONF1   0x04U
#define GDMA_OUT_INT_CLR 0x14U
#define GDMA_OUT_LINK    0x20U
#define GDMA_OUT_PERI    0x48U
#define GDMA_MISC_CONF   (GDMA_BASE + 0x3c8U)

#define GDMA_CONF0_RST         PBL_BIT(0)
#define GDMA_CONF0_DSCR_BURST  PBL_BIT(4)
#define GDMA_CONF0_DATA_BURST  PBL_BIT(5)
#define GDMA_CONF1_CHECK_OWNER PBL_BIT(12)
#define GDMA_LINK_ADDR         PBL_GENMASK(19, 0)
#define GDMA_LINK_START        PBL_BIT(21)
#define GDMA_PERI_LCD_CAM      5U
#define GDMA_MISC_CLK_EN       PBL_BIT(4)

#define SYSTEM_PERIP_DMA     PBL_BIT(6)
#define SYSTEM_PERIP_LCD_CAM PBL_BIT(8)

#define DESC_SIZE    PBL_GENMASK(11, 0)
#define DESC_LENGTH  PBL_GENMASK(23, 12)
#define DESC_SUC_EOF PBL_BIT(30)
#define DESC_OWNER   PBL_BIT(31)

// PCA9555 registers, and the PMIC lines on its port 1
#define PCA_OUTPUT1  0x03U
#define PCA_CONFIG1  0x07U
#define PCA_INPUT1   0x01U
#define PCA_OE       PBL_BIT(0)
#define PCA_MODE     PBL_BIT(1)
#define PCA_PWRUP    PBL_BIT(3)
#define PCA_VCOM     PBL_BIT(4)
#define PCA_WAKEUP   PBL_BIT(5)
#define PCA_PWR_GOOD PBL_BIT(6)
#define PCA_OUTPUTS  (PCA_OE | PCA_MODE | PCA_PWRUP | PCA_VCOM | PCA_WAKEUP)

// TPS65185 registers
#define TPS_ENABLE 0x01U
#define TPS_UPSEQ0 0x09U
#define TPS_UPSEQ1 0x0aU
#define TPS_PG     0x0fU
#define TPS_PG_ALL 0xfaU

// Trailing floats that carry a row to the far end of the source driver chain before its latch
#define ROW_PAD   4U
#define ROW_BYTES (T5S3_EPD_SCAN_WIDTH / 4U + ROW_PAD)

struct dma_desc {
  uint32_t dw0;
  const uint8_t *buf;
  const struct dma_desc *next;
};

// What the glass shows, in framebuffer pixels, 1 for white
static uint8_t s_glass[T5S3_EPD_GLASS_BYTES];
static struct t5s3_epd_frame s_frame;
// The blocks fast updates changed since the last clean, as the frame's lo and hi, and whether the
// next clean is of the whole panel
static uint16_t s_dirty_lo[T5S3_EPD_MAX_GROUPS];
static uint16_t s_dirty_hi[T5S3_EPD_MAX_GROUPS];
static bool s_clean_all;

static void prv_dirty_reset(void) {
  for (uint32_t k = 0U; k < T5S3_EPD_MAX_GROUPS; k++) {
    s_dirty_lo[k] = UINT16_MAX;
    s_dirty_hi[k] = 0U;
  }
  s_clean_all = false;
}

// Two sets of eight rows: one is built while the last row of the other is on the wire
static uint8_t s_rows[2][8][ROW_BYTES] PBL_ALIGNED(4);
static uint8_t s_zero_row[ROW_BYTES] PBL_ALIGNED(4);
static uint8_t s_fill_row[ROW_BYTES] PBL_ALIGNED(4);
static struct dma_desc s_desc[2][8];
static struct dma_desc s_zero_desc;
static struct dma_desc s_fill_desc;

PBL_THREAD_STACK_DEFINE(s_stack, 2048);

static const struct pbl_display_t5s3_epd *prv_epd(const struct pbl_display *disp) {
  return PBL_CONTAINER_OF(disp, const struct pbl_display_t5s3_epd, disp);
}

static uint32_t prv_scan_rows(const struct pbl_display_t5s3_epd *epd) {
  return epd->panel_width;
}

// Microseconds from a cycle count kept in 64 bits, so a pass that spans the 32-bit cycle
// counter's wrap is timed right. Only the panel's thread calls it.
static uint32_t prv_now_us(void) {
  static uint32_t s_last;
  static uint64_t s_cycles;
  const uint32_t now = pbl_cycle_get_32();

  s_cycles += now - s_last;
  s_last = now;
  return (uint32_t)(s_cycles / (pbl_cycles_per_sec() / 1000000U));
}

// The row timing lines are on GPIO32 and above: set and cleared by register, as each of the
// panel's rows toggles them
static uintptr_t s_gpio_base;
static uint32_t s_sph;
static uint32_t s_le;
static uint32_t s_spv;
static uint32_t s_ckv;

static inline void prv_hi(uint32_t mask) {
  pbl_writel(mask, s_gpio_base + ESP32C3_GPIO_OUT1_W1TS_OFFSET);
}

static inline void prv_lo(uint32_t mask) {
  pbl_writel(mask, s_gpio_base + ESP32C3_GPIO_OUT1_W1TC_OFFSET);
}

static int prv_fast_pins_init(const struct pbl_display_t5s3_epd *epd) {
  const struct pbl_gpio *pins[] = {&epd->sph, &epd->le, &epd->spv, &epd->ckv};
  uint32_t *masks[] = {&s_sph, &s_le, &s_spv, &s_ckv};

  for (uint32_t i = 0U; i < PBL_ARRAY_SIZE(pins); i++) {
    if (pins[i]->port != epd->le.port || pins[i]->pin < 32U) {
      return -EINVAL;
    }
    *masks[i] = PBL_BIT(pins[i]->pin - 32U);
  }
  s_gpio_base = PBL_CONTAINER_OF(epd->le.port, const struct pbl_gpio_esp32c3, port)->base;
  return 0;
}

static void prv_desc_init(struct dma_desc *d, const uint8_t *buf) {
  d->dw0 = PBL_FIELD_PREP(DESC_SIZE, ROW_BYTES) | PBL_FIELD_PREP(DESC_LENGTH, ROW_BYTES) |
           DESC_SUC_EOF | DESC_OWNER;
  d->buf = buf;
  d->next = nullptr;
}

static inline void prv_lcd_wait(void) {
  while (pbl_readl(LCD_CAM_BASE + LCD_USER) & LCD_USER_START) {
  }
}

static void prv_lcd_init(void) {
  const uintptr_t clk = PBL_DT_REG_SYSTEM + ESP32S3_SYSTEM_PERIP_CLK_EN1_OFFSET;
  const uintptr_t rst = PBL_DT_REG_SYSTEM + ESP32S3_SYSTEM_PERIP_RST_EN1_OFFSET;
  const uintptr_t dma = GDMA_OUT(CONFIG_DISPLAY_T5S3_EPD_DMA_CHANNEL);

  pbl_modifyl(0U, SYSTEM_PERIP_DMA | SYSTEM_PERIP_LCD_CAM, clk);
  pbl_modifyl(0U, SYSTEM_PERIP_LCD_CAM, rst);
  pbl_modifyl(SYSTEM_PERIP_LCD_CAM, 0U, rst);
  pbl_modifyl(SYSTEM_PERIP_DMA, 0U, rst);
  pbl_modifyl(0U, GDMA_MISC_CLK_EN, GDMA_MISC_CONF);

  pbl_modifyl(0U, LCD_USER_RESET, LCD_CAM_BASE + LCD_USER);
  pbl_modifyl(LCD_USER_RESET, 0U, LCD_CAM_BASE + LCD_USER);
  pbl_busy_wait_us(100U);

  // As EPD_Painter: PLL source, divider 1 and a pixel clock of half that
  pbl_writel(LCD_CLOCK_CLK_EN | PBL_FIELD_PREP(LCD_CLOCK_CLK_SEL, 2U) |
                 PBL_FIELD_PREP(LCD_CLOCK_CLKM_DIV_N, 1U) | PBL_FIELD_PREP(LCD_CLOCK_CLKCNT_N, 1U),
             LCD_CAM_BASE + LCD_CLOCK);
  pbl_writel(0U, LCD_CAM_BASE + LCD_CTRL);
  pbl_modifyl(LCD_RGB_YUV_BYPASS, 0U, LCD_CAM_BASE + LCD_RGB_YUV);
  pbl_modifyl(LCD_MISC_NEXT_FRAME, 0U, LCD_CAM_BASE + LCD_MISC);
  pbl_writel(0U, LCD_CAM_BASE + LCD_DATA_DOUT_MODE);
  pbl_writel(LCD_USER_DOUT | PBL_FIELD_PREP(LCD_USER_CYCLELEN, ROW_BYTES - 1U) | LCD_USER_UPDATE,
             LCD_CAM_BASE + LCD_USER);

  // Descriptors stop after their row; owner is not checked, so they are never rewritten
  pbl_writel(GDMA_CONF0_DSCR_BURST | GDMA_CONF0_DATA_BURST, dma + GDMA_OUT_CONF0);
  pbl_modifyl(GDMA_CONF1_CHECK_OWNER, 0U, dma + GDMA_OUT_CONF1);
  pbl_writel(GDMA_PERI_LCD_CAM, dma + GDMA_OUT_PERI);
  pbl_writel(UINT32_MAX, dma + GDMA_OUT_INT_CLR);

  for (uint32_t set = 0U; set < 2U; set++) {
    for (uint32_t i = 0U; i < 8U; i++) {
      prv_desc_init(&s_desc[set][i], s_rows[set][i]);
    }
  }
  prv_desc_init(&s_zero_desc, s_zero_row);
  prv_desc_init(&s_fill_desc, s_fill_row);
}

// Send one row: start its DMA, latch the previous row and step the gate, then clock it out
static inline void prv_row(const struct pbl_display_t5s3_epd *epd, const struct dma_desc *d,
                           bool first) {
  const uintptr_t dma = GDMA_OUT(CONFIG_DISPLAY_T5S3_EPD_DMA_CHANNEL);

  prv_lcd_wait();
  pbl_modifyl(0U, LCD_MISC_AFIFO_RESET, LCD_CAM_BASE + LCD_MISC);
  pbl_modifyl(0U, GDMA_CONF0_RST, dma + GDMA_OUT_CONF0);
  pbl_modifyl(GDMA_CONF0_RST, 0U, dma + GDMA_OUT_CONF0);
  pbl_writel(PBL_FIELD_PREP(GDMA_LINK_ADDR, (uint32_t)(uintptr_t)d) | GDMA_LINK_START,
             dma + GDMA_OUT_LINK);

  if (first) {
    prv_lo(s_spv | s_ckv);
    pbl_busy_wait_us(1U);
    prv_hi(s_ckv);
    prv_hi(s_spv);
  } else {
    prv_hi(s_le);
    prv_lo(s_le);
    prv_lo(s_ckv);
    pbl_busy_wait_us(1U);
    prv_hi(s_ckv);
  }

  pbl_modifyl(0U, LCD_USER_UPDATE | LCD_USER_START, LCD_CAM_BASE + LCD_USER);
}

// Step the gate past a row with nothing to drive, briefly, the source drivers holding the floats
// of the row before: a still pixel sits through as little of the scan as it can
static inline void prv_skip(const struct pbl_display_t5s3_epd *epd) {
  prv_lcd_wait();
  prv_hi(s_le);
  prv_lo(s_le);
  prv_lo(s_ckv);
  pbl_busy_wait_us(1U);
  prv_hi(s_ckv);
}

// A row of floats: sent, if the source drivers hold anything else, else skipped
static inline void prv_float_row(const struct pbl_display_t5s3_epd *epd, uint32_t row,
                                 bool *floats) {
  if (row == 0U || !*floats) {
    prv_row(epd, &s_zero_desc, row == 0U);
    *floats = true;
  } else {
    prv_skip(epd);
  }
}

// Latch the last row of a pass
static void prv_latch(const struct pbl_display_t5s3_epd *epd) {
  prv_lcd_wait();
  prv_lo(s_ckv);
  prv_hi(s_le);
  prv_lo(s_le);
  prv_hi(s_ckv);
}

// A pass of all floats, latched, so no row keeps its last drive
static void prv_neutral(const struct pbl_display_t5s3_epd *epd) {
  bool floats = false;

  for (uint32_t row = 0U; row < prv_scan_rows(epd); row++) {
    prv_float_row(epd, row, &floats);
  }
  prv_latch(epd);
}

static void prv_wait_until(uint32_t start_us, uint32_t period_us) {
  for (;;) {
    const uint32_t elapsed = prv_now_us() - start_us;
    if (elapsed >= period_us) {
      return;
    }
    if (period_us - elapsed > 2000U) {
      pbl_sleep_us(period_us - elapsed - 1500U);
    }
  }
}

static int prv_pca_write(const struct pbl_display_t5s3_epd *epd, uint8_t out) {
  epd->state->expander_out = out;
  return pbl_i2c_reg_write_byte(&epd->expander, PCA_OUTPUT1, out);
}

static int prv_power_on(const struct pbl_display_t5s3_epd *epd) {
  struct pbl_display_t5s3_epd_state *s = epd->state;
  int ret;

  if (s->powered) {
    return 0;
  }
  (void)pbl_gpio_set_raw(&epd->le, false);
  (void)pbl_gpio_set_raw(&epd->spv, false);
  (void)pbl_gpio_set_raw(&epd->sph, false);

  ret = prv_pca_write(epd, s->expander_out | PCA_OUTPUTS);
  if (ret != 0) {
    return ret;
  }
  pbl_sleep_ms(3U);

  uint8_t in = 0U;
  for (uint32_t ms = 0U; ms < 400U; ms++) {
    ret = pbl_i2c_reg_read_byte(&epd->expander, PCA_INPUT1, &in);
    if (ret != 0 || (in & PCA_PWR_GOOD) != 0U) {
      break;
    }
    pbl_sleep_ms(1U);
  }
  if (ret == 0 && (in & PCA_PWR_GOOD) == 0U) {
    ret = -ETIMEDOUT;
  }
  if (ret == 0) {
    ret = pbl_i2c_reg_write_byte(&epd->pmic, TPS_UPSEQ0, 0xe1U);
  }
  if (ret == 0) {
    ret = pbl_i2c_reg_write_byte(&epd->pmic, TPS_UPSEQ1, 0xaaU);
  }
  if (ret == 0) {
    ret = pbl_i2c_reg_write_byte(&epd->pmic, TPS_ENABLE, 0x3fU);
  }
  uint8_t pg = 0U;
  for (uint32_t ms = 0U; ret == 0 && ms < 400U; ms++) {
    ret = pbl_i2c_reg_read_byte(&epd->pmic, TPS_PG, &pg);
    if ((pg & TPS_PG_ALL) == TPS_PG_ALL) {
      break;
    }
    pbl_sleep_ms(1U);
  }
  if (ret == 0 && (pg & TPS_PG_ALL) != TPS_PG_ALL) {
    ret = -ETIMEDOUT;
  }
  if (ret != 0) {
    PBL_LOG_ERR("panel power: %d (PCA 0x%02x, TPS PG 0x%02x)", ret, in, pg);
    (void)pbl_i2c_reg_write_byte(&epd->pmic, TPS_ENABLE, 0U);
    (void)prv_pca_write(epd, s->expander_out & ~PCA_OUTPUTS);
    return ret;
  }

  // Settle, then sweep the source chain: no start token for a row of floats, then two rows
  // with it, so the first row of a frame lands aligned
  pbl_sleep_ms(5U);
  (void)pbl_gpio_set_raw(&epd->sph, true);
  prv_row(epd, &s_zero_desc, false);
  (void)pbl_gpio_set_raw(&epd->sph, false);
  prv_row(epd, &s_zero_desc, false);
  prv_row(epd, &s_zero_desc, false);
  prv_lcd_wait();

  s->powered = true;
  return 0;
}

// A write to the PMIC or expander that does not land leaves the drive rails up, which slowly
// darkens the panel's whites: retry each, and say so if one never lands
static int prv_write_retry(const struct pbl_i2c_dev *dev, uint8_t reg, uint8_t val) {
  int ret = 0;

  for (uint32_t i = 0U; i < 5U; i++) {
    ret = pbl_i2c_reg_write_byte(dev, reg, val);
    if (ret == 0) {
      break;
    }
    pbl_sleep_ms(1U);
  }
  return ret;
}

static void prv_power_off(const struct pbl_display_t5s3_epd *epd) {
  struct pbl_display_t5s3_epd_state *s = epd->state;

  if (!s->powered) {
    return;
  }
  // Rails off first, and give them a moment to fall before the enables; sleep discharges them
  int ret = prv_write_retry(&epd->pmic, TPS_ENABLE, 0U);
  if (ret != 0) {
    PBL_LOG_WRN("panel power off: PMIC %d", ret);
  }
  pbl_sleep_ms(2U);

  s->expander_out &= (uint8_t)~(PCA_OE | PCA_MODE | PCA_PWRUP | PCA_VCOM);
  ret = prv_write_retry(&epd->expander, PCA_OUTPUT1, s->expander_out);
  pbl_sleep_ms(1U);
  s->expander_out &= (uint8_t)~PCA_WAKEUP;
  if (ret == 0) {
    ret = prv_write_retry(&epd->expander, PCA_OUTPUT1, s->expander_out);
  }
  if (ret != 0) {
    PBL_LOG_WRN("panel power off: expander %d", ret);
  }

  // Nothing drives the unpowered panel's gate and source drivers
  prv_lo(s_ckv | s_spv | s_le | s_sph);
  s->powered = false;
}

// The whole panel through black to white, borders included, as EPD_Painter's hard clear
static void prv_clear_panel(const struct pbl_display_t5s3_epd *epd) {
  static const struct {
    uint8_t pattern;
    uint8_t passes;
  } phases[] = {{0x55U, 6U}, {0xaaU, 2U}, {0x55U, 4U}, {0xaaU, 8U}};

  for (uint32_t p = 0U; p < PBL_ARRAY_SIZE(phases); p++) {
    memset(s_fill_row, phases[p].pattern, ROW_BYTES - ROW_PAD);
    for (uint32_t pass = 0U; pass < phases[p].passes; pass++) {
      const uint32_t start = prv_now_us();
      for (uint32_t row = 0U; row < prv_scan_rows(epd); row++) {
        prv_row(epd, &s_fill_desc, row == 0U);
      }
      prv_wait_until(start, epd->pass_us);
    }
  }
  prv_neutral(epd);
  memset(s_glass, 0xffU, sizeof(s_glass));
}

// Returns false if a new frame stopped an abortable drive before its last pass
PBL_SECTION_RAM static bool prv_drive(const struct pbl_display_t5s3_epd *epd,
                                      const struct t5s3_epd_frame *f, uint32_t passes,
                                      bool abortable) {
  const uint32_t rows = prv_scan_rows(epd);
  const uint32_t first = (epd->panel_width - f->width) / 2U;
  bool done = true;

  for (uint32_t pass = 0U; pass < passes; pass++) {
    if (abortable && epd->state->pending) {
      done = false;
      break;
    }
    const uint32_t start = prv_now_us();
    struct t5s3_epd_codes codes;
    uint32_t set = 0U;

    // Whether the source drivers hold floats: rows that drive nothing are then skipped
    bool floats = false;

    t5s3_epd_codes(f, pass, &codes);
    for (uint32_t row = 0U; row < first; row++) {
      prv_float_row(epd, row, &floats);
    }
    for (uint32_t group = 0U; group < f->width / 8U; group++) {
      const uint32_t row0 = first + group * 8U;
      if (!t5s3_epd_build_group(f, &codes, group, &s_rows[set][0][0], ROW_BYTES)) {
        for (uint32_t i = 0U; i < 8U; i++) {
          prv_float_row(epd, row0 + i, &floats);
        }
        continue;
      }
      for (uint32_t i = 0U; i < 8U; i++) {
        prv_row(epd, &s_desc[set][i], row0 + i == 0U);
      }
      floats = false;
      set ^= 1U;
    }
    for (uint32_t row = first + f->width; row < rows; row++) {
      prv_float_row(epd, row, &floats);
    }
    prv_wait_until(start, epd->pass_us);
  }
  prv_neutral(epd);
  return done;
}

// Time since the last frame, and since the last input
static uint32_t prv_since_frame(const struct pbl_display_t5s3_epd *epd) {
  return (uint32_t)pbl_uptime_ms() - epd->state->last_frame_ms;
}

static uint32_t prv_since_input(const struct pbl_display_t5s3_epd *epd) {
  return (uint32_t)pbl_uptime_ms() - epd->state->last_input_ms;
}

// The UI is in use: shortly after input, or while frames follow each other as an animation's do
static bool prv_interacting(const struct pbl_display_t5s3_epd *epd) {
  return prv_since_input(epd) < epd->interact_ms || prv_since_frame(epd) < epd->settle_ms;
}

// How long neither input nor frames have come
static uint32_t prv_quiet(const struct pbl_display_t5s3_epd *epd) {
  return PBL_MIN(prv_since_input(epd), prv_since_frame(epd));
}

static void prv_frame(const struct pbl_display_t5s3_epd *epd) {
  struct pbl_display_t5s3_epd_state *s = epd->state;
  const struct pbl_display_buffer *buf = &s->buf;
  struct t5s3_epd_frame *f = &s_frame;
  // While the UI follows a finger or a key, a short drive with no darkening first: nothing
  // flashes. The rows it leaves are cleaned once input settles.
  const bool fast = !s->refresh && prv_interacting(epd);

  *f = (struct t5s3_epd_frame){
    .glass = s_glass,
    .glass_pitch = epd->disp.props.width / 8U,
    .fb = buf->data,
    .fb_pitch = buf->pitch,
    .width = epd->disp.props.width,
    .height = epd->disp.props.height,
    .scan_width = epd->panel_height,
    .flip = s->rotated,
    .drive = fast ? epd->fast_passes : epd->drive_passes,
    .prime = fast ? 0U : epd->erase_prime,
  };

  // A refresh takes every pixel through its opposite and back, with the usual drives both ways,
  // so it leaves no charge behind
  if (s->refresh) {
    s->refresh = false;
    s->dirty = false;
    prv_dirty_reset();
    s->y0 = 0U;
    s->y1 = (uint16_t)(f->height - 1U);
    f->invert = true;
    const uint32_t inverse = t5s3_epd_discover(f, s->y0, s->y1);
    if (inverse != 0U) {
      (void)prv_drive(epd, f, inverse, false);
      t5s3_epd_commit(f, s->y0, s->y1);
    }
    f->invert = false;
  }

  const uint32_t passes = t5s3_epd_discover(f, s->y0, s->y1);
  if (passes != 0U) {
    (void)prv_drive(epd, f, passes, false);
    t5s3_epd_commit(f, s->y0, s->y1);
    if (fast && epd->clean_passes != 0U) {
      for (uint32_t k = 0U; k < f->width / 8U; k++) {
        if (f->lo[k] <= f->hi[k]) {
          s_dirty_lo[k] = PBL_MIN(s_dirty_lo[k], f->lo[k]);
          s_dirty_hi[k] = PBL_MAX(s_dirty_hi[k], f->hi[k]);
        }
      }
      s->dirty = true;
    }
  }
}

// Once input settles, drive the blocks fast updates changed toward what they show, black darker
// and white whiter, with no flash; every idle-refresh-s, the whole panel, so whites that have sat
// do not drift grey. A new frame stops it; it runs again after that one.
static void prv_clean(const struct pbl_display_t5s3_epd *epd) {
  struct pbl_display_t5s3_epd_state *s = epd->state;
  struct t5s3_epd_frame *f = &s_frame;
  const uint16_t height = epd->disp.props.height;

  *f = (struct t5s3_epd_frame){
    .glass = s_glass,
    .glass_pitch = epd->disp.props.width / 8U,
    .fb = s_glass,
    .fb_pitch = epd->disp.props.width / 8U,
    .width = epd->disp.props.width,
    .height = height,
    .scan_width = epd->panel_height,
    .flip = s->rotated,
    .drive = epd->clean_passes,
    .prime = 0U,
    .reinforce = true,
  };
  const uint32_t passes = t5s3_epd_discover(f, 0U, height - 1U);
  if (!s_clean_all) {
    memcpy(f->lo, s_dirty_lo, sizeof(f->lo));
    memcpy(f->hi, s_dirty_hi, sizeof(f->hi));
  }

  if (prv_drive(epd, f, passes, true)) {
    s->dirty = false;
    if (s_clean_all) {
      s->last_clean_ms = (uint32_t)pbl_uptime_ms();
    }
    prv_dirty_reset();
  }
}

static void prv_thread(void *arg) {
  const struct pbl_display_t5s3_epd *epd = arg;
  struct pbl_display_t5s3_epd_state *s = epd->state;

  for (;;) {
    // Every idle-refresh-s, clean the panel at the next quiet moment, updates or not
    const uint32_t refresh_ms = epd->idle_refresh_s * 1000U;
    const uint32_t since_clean = (uint32_t)pbl_uptime_ms() - s->last_clean_ms;
    if (refresh_ms != 0U && since_clean >= refresh_ms) {
      s->dirty = true;
      s_clean_all = true;
    }

    pbl_timeout_t timeout = PBL_FOREVER;
    if (s->dirty) {
      const uint32_t idle = prv_quiet(epd);
      timeout = PBL_MSEC(idle < epd->settle_ms ? epd->settle_ms - idle : 0U);
    } else if (s->powered) {
      timeout = PBL_MSEC(epd->power_off_ms);
    } else if (refresh_ms != 0U) {
      timeout = PBL_MSEC(refresh_ms - since_clean);
    }
    const int ret = pbl_sem_take(&s->wake, timeout);
    if (ret == -EAGAIN || ret == -EBUSY) {
      if (!s->dirty && s->powered) {
        prv_power_off(epd);
        continue;
      }
      if (!s->dirty) {
        continue;
      }
      if (prv_quiet(epd) >= epd->settle_ms) {
        if (prv_power_on(epd) == 0) {
          prv_clean(epd);
        } else {
          // Not without power: until the next update, or the next refresh time
          s->dirty = false;
          s->last_clean_ms = (uint32_t)pbl_uptime_ms();
        }
      }
      continue;
    }
    if (ret != 0) {
      continue;
    }

    int status = prv_power_on(epd);
    if (status == 0 && s->clear) {
      prv_clear_panel(epd);
      s->clear = false;
    }
    if (s->pending) {
      // In use: just after input, or an animation's frames, the one before not long ago
      const bool busy = prv_interacting(epd);
      if (status == 0) {
        prv_frame(epd);
      }
      s->last_frame_ms = (uint32_t)pbl_uptime_ms();
      s->pending = false;
      // Off as soon as it is done, unless more is likely to follow
      if (!busy) {
        prv_power_off(epd);
      }
      pbl_display_complete(&epd->disp, status);
    }
  }
}

// A touch or a press is about to change the screen: bring the drive voltages up while the UI
// draws, rather than after, so the first update after an idle spell does not wait for them
static struct pbl_display_t5s3_epd_state *s_input_state;

static void prv_input_cb(const struct pbl_input_event *evt, void *user_data) {
  struct pbl_display_t5s3_epd_state *s = s_input_state;

  if (s == nullptr || !s->ready) {
    return;
  }
  // Every touch sample and press counts as interaction, for the fast drive
  s->last_input_ms = (uint32_t)pbl_uptime_ms();
  if (!s->powered && evt->type == PBL_INPUT_EV_KEY && evt->value) {
    pbl_sem_give(&s->wake);
  }
}
PBL_INPUT_CALLBACK_DEFINE(prv_input_cb, nullptr);

static int prv_init(const struct pbl_display *disp) {
  const struct pbl_display_t5s3_epd *epd = prv_epd(disp);
  struct pbl_display_t5s3_epd_state *s = epd->state;
  int ret;

  if (disp->props.width / 8U * disp->props.height > sizeof(s_glass) ||
      epd->panel_height > T5S3_EPD_SCAN_WIDTH) {
    return -EINVAL;
  }

  const struct pbl_pinctrl pins = PBL_PINCTRL(epd->bus, nullptr, 0);
  ret = pbl_pinctrl_select_state(&pins, PBL_PINCTRL_STATE_DEFAULT);
  if (ret != 0) {
    return ret;
  }
  const struct pbl_gpio *outs[] = {&epd->sph, &epd->le, &epd->spv, &epd->ckv};
  for (uint32_t i = 0U; i < PBL_ARRAY_SIZE(outs); i++) {
    ret = pbl_gpio_configure(outs[i], PBL_GPIO_OUTPUT_LOW);
    if (ret != 0) {
      return ret;
    }
  }
  (void)pbl_gpio_set_raw(&epd->ckv, true);
  (void)pbl_gpio_set_raw(&epd->spv, true);

  // PMIC lines are outputs, low; the rest of port 1 stays input
  s->expander_out = 0U;
  ret = prv_pca_write(epd, 0U);
  if (ret == 0) {
    ret = pbl_i2c_reg_write_byte(&epd->expander, PCA_CONFIG1, (uint8_t)~PCA_OUTPUTS);
  }
  if (ret != 0) {
    PBL_LOG_ERR("expander: %d", ret);
    return ret;
  }

  ret = prv_fast_pins_init(epd);
  if (ret != 0) {
    return ret;
  }
  prv_lcd_init();
  t5s3_epd_luts_init();

  s->rotated = false;
  s->clear = true;
  s->refresh = false;
  s->dirty = false;
  s->last_input_ms = 0U;
  s->last_frame_ms = 0U;
  s->last_clean_ms = (uint32_t)pbl_uptime_ms();
  prv_dirty_reset();
  s->powered = false;
  pbl_sem_init(&s->wake, 0U, 1U);
  const struct pbl_thread_attr attr = {
    .name = "EPD",
    .entry = prv_thread,
    .arg = (void *)epd,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = s_stack,
    .stack_size = sizeof(s_stack),
  };
  ret = pbl_thread_create(&s->thread, &attr);
  if (ret != 0) {
    return ret;
  }
  // The panel shows whatever was last on it: start from white
  pbl_sem_give(&s->wake);
  s->ready = true;
  s_input_state = s;

  return 0;
}

static int prv_enable(const struct pbl_display *disp) {
  return 0;
}

static int prv_disable(const struct pbl_display *disp) {
  return 0;
}

static int prv_set_rotated(const struct pbl_display *disp, bool rotated) {
  struct pbl_display_t5s3_epd_state *s = prv_epd(disp)->state;

  // The record of the glass is in framebuffer pixels, so turning it needs a clean panel
  if (s->rotated != rotated) {
    s->rotated = rotated;
    s->clear = true;
  }

  return 0;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  struct pbl_display_t5s3_epd_state *s = prv_epd(disp)->state;

  if (!s->ready) {
    return -ENODEV;
  }
  // A grey pass adds detail this panel does not show: black and white is the whole image
  if (buf->detail != nullptr && buf->detail->grey) {
    pbl_display_complete(disp, 0);
    return 0;
  }

  s->y0 = y0;
  s->y1 = y1;
  s->buf = *buf;
  s->pending = true;
  pbl_sem_give(&s->wake);

  return 0;
}

static int prv_clear(const struct pbl_display *disp) {
  struct pbl_display_t5s3_epd_state *s = prv_epd(disp)->state;

  s->clear = true;
  pbl_sem_give(&s->wake);

  return 0;
}

static int prv_refresh(const struct pbl_display *disp) {
  prv_epd(disp)->state->refresh = true;

  return 0;
}

const struct pbl_display_ops pbl_display_t5s3_epd_ops = {
  .init = prv_init,
  .enable = prv_enable,
  .disable = prv_disable,
  .set_rotated = prv_set_rotated,
  .update = prv_update,
  .clear = prv_clear,
  .refresh = prv_refresh,
};

#include PBL_DT_INSTANCES(lilygo_t5s3_epd)
