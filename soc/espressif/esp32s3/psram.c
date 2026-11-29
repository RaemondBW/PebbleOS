/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

// Octal PSRAM of the ESP32-S3R8, at the flash's MSPI clock (40 MHz, DTR), mapped on the data bus
// after the flash.
//
// The sequence follows ESP-IDF's esp_psram_impl_octal.c (Apache-2.0), without its timing
// tuning, which a 40 MHz DTR PSRAM does not need: the device's mode registers are set over SPI1
// with the ROM's OPI command routine, then SPI0 is given the PSRAM's read and write phases, and
// MMU entries after the flash's point at the PSRAM's pages.

#include "psram.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pbl/kernel/extram.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/section.h>
#include <pbl/util/bits.h>
#include <pbl/util/size.h>

#include <hardware/esp32c3_gpio.h>

#define SPI1_BASE 0x60002000U
#define SPI0_BASE 0x60003000U

#define SPI_CTRL        0x08U
#define SPI_CTRL1       0x0cU
#define SPI_CTRL2       0x10U
#define SPI_CLOCK       0x14U
#define SPI_USER        0x18U
#define SPI_USER1       0x1cU
#define SPI_USER2       0x20U
#define SPI_MISC        0x34U
#define SPI_CACHE_FCTRL 0x3cU
#define SPI_CACHE_SCTRL 0x40U
#define SPI_SRAM_CMD    0x44U
#define SPI_SRAM_DRD    0x48U
#define SPI_SRAM_DWR    0x4cU
#define SPI_SRAM_CLK    0x50U
#define SPI_SMEM_AC     0xdcU
#define SPI_FMEM_DDR    0xe0U
#define SPI_SMEM_DDR    0xe4U
#define SPI_DATE        0x3fcU

// CACHE_SCTRL
#define SCTRL_SCMD_4BYTE  PBL_BIT(0)
#define SCTRL_WR_DUMMY    PBL_BIT(3)
#define SCTRL_RD_DUMMY    PBL_BIT(4)
#define SCTRL_USR_RCMD    PBL_BIT(5)
#define SCTRL_RDUMMY_LEN  PBL_GENMASK(11, 6)
#define SCTRL_ADDR_BITLEN PBL_GENMASK(19, 14)
#define SCTRL_USR_WCMD    PBL_BIT(20)
#define SCTRL_SRAM_OCT    PBL_BIT(21)
#define SCTRL_WDUMMY_LEN  PBL_GENMASK(27, 22)
// SRAM_CMD
#define SRAM_CMD_OCT_ALL (PBL_BIT(18) | PBL_BIT(19) | PBL_BIT(20) | PBL_BIT(21) | PBL_BIT(22))
// SRAM_DRD/DWR_CMD
#define SRAM_CMD_VALUE  PBL_GENMASK(15, 0)
#define SRAM_CMD_BITLEN PBL_GENMASK(31, 28)
// SMEM_AC
#define SMEM_CS_SETUP      PBL_BIT(0)
#define SMEM_CS_HOLD       PBL_BIT(1)
#define SMEM_CS_SETUP_TIME PBL_GENMASK(6, 2)
#define SMEM_CS_HOLD_TIME  PBL_GENMASK(11, 7)
#define SMEM_CS_HOLD_DELAY PBL_GENMASK(30, 25)
// FMEM_DDR, SMEM_DDR
#define DDR_EN        PBL_BIT(0)
#define DDR_VAR_DUMMY PBL_BIT(1)
#define DDR_RDAT_SWP  PBL_BIT(2)
#define DDR_WDAT_SWP  PBL_BIT(3)
// DATE
#define DATE_SMEM_SPICLK_DRV PBL_GENMASK(1, 0)
#define DATE_FMEM_SPICLK_DRV PBL_GENMASK(3, 2)
#define DATE_PAD_DRV_CTL_EN  PBL_BIT(4)

// ECC of the PSRAM, off
#define SYSCON_SRAM_ACE0_ATTR 0x60026058U
#define SYSCON_ECC_EN         PBL_BIT(8)

#define IO_MUX_BASE    0x60009000U
#define PSRAM_CS1_GPIO 26U

// OPI PSRAM commands and phases
#define OPI_SYNC_READ    0x0000U
#define OPI_SYNC_WRITE   0x8080U
#define OPI_REG_READ     0x4040U
#define OPI_REG_WRITE    0xc0c0U
#define OPI_CMD_BITS     16
#define OPI_ADDR_BITS    32
#define OPI_RD_DUMMY     (2 * (10 - 1))
#define OPI_RD_REG_DUMMY (2 * (5 - 1))
#define OPI_WR_DUMMY     (2 * (5 - 1))
#define ROM_OPI_DTR_MODE 7
#define CS1_MASK         PBL_BIT(1)

// MMU: the table both caches share, 64 KiB pages
#define MMU_TABLE          0x600c5000U
#define MMU_ACCESS_SPIRAM  PBL_BIT(15)
#define MMU_PAGE           0x10000U
#define EXTMEM_CACHE_STATE 0x600c4130U
#define DCACHE_STATE_MASK  0x00fff000U
#define DCACHE_STATE_IDLE  0x00001000U

// ROM routines (esp32s3.rom.ld)
typedef void (*rom_opi_exec_t)(int spi, int mode, uint32_t cmd, int cmd_bits, uint32_t addr,
                               int addr_bits, int dummy_bits, uint8_t *mosi, int mosi_bits,
                               uint8_t *miso, int miso_bits, uint32_t cs_mask, bool write_erase);
#define ROM_OPI_PIN_CONFIG    ((void (*)(void))0x40000894U)
#define ROM_OPI_EXEC          ((rom_opi_exec_t)0x400008b8U)
#define ROM_SET_DTR_SWAP      ((void (*)(int spi, bool wr, bool rd))0x4000093cU)
#define ROM_SUSPEND_DCACHE    ((uint32_t (*)(void))0x400018b4U)
#define ROM_RESUME_DCACHE     ((void (*)(uint32_t autoload))0x400018c0U)
#define ROM_INVALIDATE_DCACHE ((int (*)(void))0x400016e0U)

struct esp32s3_psram_info esp32s3_psram;

// Each step of the bring-up, also in an RTC register that survives a reset, to tell where a
// bring-up that never returned stopped
#define RTC_CNTL_STORE3 0x6000805cU

PBL_SECTION_RAM static void prv_stage(int stage) {
  esp32s3_psram.stage = stage;
  pbl_writel(0x5053ff00U | (uint32_t)stage, RTC_CNTL_STORE3);
}

// SPI1 registers the ROM's flash routines rely on, which the OPI commands change
static const uint32_t s_spi1_saved_regs[] = {SPI_CTRL,        SPI_CTRL1,   SPI_CTRL2, SPI_CLOCK,
                                             SPI_USER,        SPI_USER1,   SPI_USER2, SPI_MISC,
                                             SPI_CACHE_FCTRL, SPI_FMEM_DDR};

static inline __attribute__((always_inline)) void prv_field(uintptr_t reg, uint32_t mask,
                                                            uint32_t value) {
  pbl_modifyl(mask, PBL_FIELD_PREP(mask, value), reg);
}

PBL_SECTION_RAM static void prv_reg_read(uint32_t addr, uint8_t *out, int bits) {
  ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_REG_READ, OPI_CMD_BITS, addr, OPI_ADDR_BITS,
               OPI_RD_REG_DUMMY, nullptr, 0, out, bits, CS1_MASK, false);
}

PBL_SECTION_RAM static void prv_reg_write(uint32_t addr, uint8_t *in) {
  ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_REG_WRITE, OPI_CMD_BITS, addr, OPI_ADDR_BITS, 0, in, 16,
               nullptr, 0, CS1_MASK, false);
}

// The device: fixed read latency of 10 cycles, full drive, 1 KiB bursts; then a word written
// and read back over SPI1, and the mode registers that tell its size
PBL_SECTION_RAM static int prv_device_init(void) {
  uint8_t mr[2] = {0U, 0U};

  pbl_modifyl(0U, DDR_VAR_DUMMY, SPI1_BASE + SPI_FMEM_DDR);
  ROM_SET_DTR_SWAP(1, false, false);

  prv_stage(20);
  prv_reg_read(0x0U, mr, 16);
  esp32s3_psram.probe[0] = mr[0] | ((uint32_t)mr[1] << 8);
  prv_stage(21);
  mr[0] = (uint8_t)((mr[0] & ~0x3fU) | (1U << 5) | (2U << 2) | 0U); // LT fixed, RL 2, DS full
  prv_reg_write(0x0U, mr);

  uint32_t ref = 0x5a6b7c8dU;
  uint32_t got = 0U;
  ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_SYNC_WRITE, OPI_CMD_BITS, 0U, OPI_ADDR_BITS, OPI_WR_DUMMY,
               (uint8_t *)&ref, 32, nullptr, 0, CS1_MASK, false);
  ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_SYNC_READ, OPI_CMD_BITS, 0U, OPI_ADDR_BITS, OPI_RD_DUMMY,
               nullptr, 0, (uint8_t *)&got, 32, CS1_MASK, false);
  prv_stage(22);
  esp32s3_psram.check = got;
  if (got != ref) {
    return -1;
  }

  // Two words at two addresses, read back the other way round: a read that only returns the
  // controller's buffer gives the last word for both
  uint32_t words[2] = {0x11223344U, 0x55667788U};
  for (uint32_t i = 0U; i < 2U; i++) {
    ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_SYNC_WRITE, OPI_CMD_BITS, 0x400U * i, OPI_ADDR_BITS,
                 OPI_WR_DUMMY, (uint8_t *)&words[i], 32, nullptr, 0, CS1_MASK, false);
  }
  for (uint32_t i = 0U; i < 2U; i++) {
    ROM_OPI_EXEC(1, ROM_OPI_DTR_MODE, OPI_SYNC_READ, OPI_CMD_BITS, 0x400U * i, OPI_ADDR_BITS,
                 OPI_RD_DUMMY, nullptr, 0, (uint8_t *)&esp32s3_psram.probe[1U + i], 32, CS1_MASK,
                 false);
  }
  prv_stage(23);
  if (esp32s3_psram.probe[1] != words[0] || esp32s3_psram.probe[2] != words[1]) {
    return -1;
  }

  prv_reg_read(0x0U, &esp32s3_psram.mr[0], 16);
  prv_reg_read(0x2U, &esp32s3_psram.mr[2], 16);
  prv_reg_read(0x4U, &esp32s3_psram.mr[4], 8);
  prv_reg_read(0x8U, &esp32s3_psram.mr[8], 8);
  return 0;
}

// SPI0, which the cache reads and writes the PSRAM through: the OPI DTR phases
PBL_SECTION_RAM static void prv_spi0_phases(void) {
  const uintptr_t s = SPI0_BASE;

  pbl_modifyl(0U, SCTRL_USR_WCMD, s + SPI_CACHE_SCTRL);
  prv_field(s + SPI_SRAM_DWR, SRAM_CMD_BITLEN, OPI_CMD_BITS - 1);
  prv_field(s + SPI_SRAM_DWR, SRAM_CMD_VALUE, OPI_SYNC_WRITE);
  pbl_modifyl(0U, SCTRL_USR_RCMD, s + SPI_CACHE_SCTRL);
  prv_field(s + SPI_SRAM_DRD, SRAM_CMD_BITLEN, OPI_CMD_BITS - 1);
  prv_field(s + SPI_SRAM_DRD, SRAM_CMD_VALUE, OPI_SYNC_READ);

  prv_field(s + SPI_CACHE_SCTRL, SCTRL_ADDR_BITLEN, OPI_ADDR_BITS - 1);
  pbl_modifyl(0U, SCTRL_SCMD_4BYTE, s + SPI_CACHE_SCTRL);

  pbl_modifyl(0U, SCTRL_RD_DUMMY | SCTRL_WR_DUMMY, s + SPI_CACHE_SCTRL);
  prv_field(s + SPI_CACHE_SCTRL, SCTRL_RDUMMY_LEN, OPI_RD_DUMMY - 1);
  pbl_modifyl(0U, DDR_VAR_DUMMY, s + SPI_SMEM_DDR);
  prv_field(s + SPI_CACHE_SCTRL, SCTRL_WDUMMY_LEN, OPI_WR_DUMMY - 1);

  pbl_modifyl(DDR_WDAT_SWP | DDR_RDAT_SWP, DDR_EN, s + SPI_SMEM_DDR);
  pbl_modifyl(0U, SRAM_CMD_OCT_ALL, s + SPI_SRAM_CMD);
  pbl_modifyl(0U, SCTRL_SRAM_OCT, s + SPI_CACHE_SCTRL);
}

PBL_SECTION_RAM int esp32s3_psram_init(void) {
  uint32_t spi1[PBL_ARRAY_SIZE(s_spi1_saved_regs)];

  for (uint32_t i = 0U; i < 12U; i++) {
    esp32s3_psram.iomux[i] = pbl_readl(IO_MUX_BASE + ESP32C3_IO_MUX_GPIO_OFFSET(26U + i));
  }

  // The octal pads (D4 to D7 and DQS on GPIO33 to GPIO37) on the memory bus, as ESP-IDF's
  // esp_mspi_pin_init() does, every memory pin and both clocks at full drive, and CS1 on its pin
  prv_stage(1);
  ROM_OPI_PIN_CONFIG();
  pbl_modifyl(0U, DATE_PAD_DRV_CTL_EN, SPI0_BASE + SPI_DATE);
  prv_field(SPI0_BASE + SPI_DATE, DATE_SMEM_SPICLK_DRV, 3U);
  prv_field(SPI0_BASE + SPI_DATE, DATE_FMEM_SPICLK_DRV, 3U);
  static const uint8_t drive_pins[] = {27U, 28U, 31U, 32U, 33U, 34U, 35U, 36U, 37U};
  for (size_t i = 0U; i < PBL_ARRAY_SIZE(drive_pins); i++) {
    pbl_modifyl(IO_MUX_FUN_DRV_MASK, PBL_FIELD_PREP(IO_MUX_FUN_DRV_MASK, 3U),
                IO_MUX_BASE + ESP32C3_IO_MUX_GPIO_OFFSET(drive_pins[i]));
  }
  pbl_modifyl(IO_MUX_MCU_SEL_MASK | IO_MUX_FUN_DRV_MASK,
              PBL_FIELD_PREP(IO_MUX_MCU_SEL_MASK, 0U) | PBL_FIELD_PREP(IO_MUX_FUN_DRV_MASK, 3U),
              IO_MUX_BASE + ESP32C3_IO_MUX_GPIO_OFFSET(PSRAM_CS1_GPIO));

  // CS timing (SPI0 and SPI1 share it), no ECC, and the PSRAM clocked as the flash is
  pbl_modifyl(0U, SMEM_CS_HOLD | SMEM_CS_SETUP, SPI0_BASE + SPI_SMEM_AC);
  prv_field(SPI0_BASE + SPI_SMEM_AC, SMEM_CS_HOLD_TIME, 3U);
  prv_field(SPI0_BASE + SPI_SMEM_AC, SMEM_CS_SETUP_TIME, 3U);
  prv_field(SPI0_BASE + SPI_SMEM_AC, SMEM_CS_HOLD_DELAY, 2U);
  pbl_modifyl(SYSCON_ECC_EN, 0U, SYSCON_SRAM_ACE0_ATTR);
  pbl_writel(pbl_readl(SPI0_BASE + SPI_CLOCK), SPI0_BASE + SPI_SRAM_CLK);

  prv_stage(2);
  for (size_t i = 0U; i < PBL_ARRAY_SIZE(spi1); i++) {
    spi1[i] = pbl_readl(SPI1_BASE + s_spi1_saved_regs[i]);
  }
  const int ret = prv_device_init();
  for (size_t i = 0U; i < PBL_ARRAY_SIZE(spi1); i++) {
    pbl_writel(spi1[i], SPI1_BASE + s_spi1_saved_regs[i]);
  }
  if (ret != 0) {
    return -1;
  }

  // Density in MR2: 1 for 4 MiB, 3 for 8 MiB, 5 for 16 MiB, 7 for 32 MiB
  prv_stage(3);
  switch (esp32s3_psram.mr[2] & 0x7U) {
    case 1U:
      esp32s3_psram.size = 4U << 20;
      break;
    case 3U:
      esp32s3_psram.size = 8U << 20;
      break;
    case 5U:
      esp32s3_psram.size = 16U << 20;
      break;
    case 7U:
      esp32s3_psram.size = 32U << 20;
      break;
    default:
      return -1;
  }
  if (esp32s3_psram.size > ESP32S3_PSRAM_WINDOW) {
    esp32s3_psram.size = ESP32S3_PSRAM_WINDOW;
  }

  // The cache's way to it, then its pages on the data bus after the flash's
  prv_stage(4);
  const uint32_t dcache = ROM_SUSPEND_DCACHE();
  for (uint32_t i = 0U; i < 1000000U; i++) {
    if ((pbl_readl(EXTMEM_CACHE_STATE) & DCACHE_STATE_MASK) == DCACHE_STATE_IDLE) {
      break;
    }
  }
  prv_spi0_phases();
  const uint32_t first = (ESP32S3_PSRAM_BASE - 0x3c000000U) / MMU_PAGE;
  for (uint32_t i = 0U; i < esp32s3_psram.size / MMU_PAGE; i++) {
    pbl_writel(MMU_ACCESS_SPIRAM | i, MMU_TABLE + 4U * (first + i));
  }
  (void)ROM_INVALIDATE_DCACHE();
  ROM_RESUME_DCACHE(dcache);

  prv_stage(5);
  return 0;
}

void *pbl_extram_get(size_t *size) {
  *size = esp32s3_psram.size;
  return esp32s3_psram.size != 0U ? (void *)ESP32S3_PSRAM_BASE : nullptr;
}
