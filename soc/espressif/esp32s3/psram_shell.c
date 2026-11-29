/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "psram.h"

#include <errno.h>
#include <stdint.h>

#include <pbl/kernel/time.h>
#include <pbl/shell/shell.h>

static int prv_cmd_info(const struct pbl_shell *sh, size_t argc, char **argv) {
  const struct esp32s3_psram_info *p = &esp32s3_psram;

  pbl_shell_print(sh, "stage %d, %u KiB at 0x%08x, check 0x%08x", p->stage,
                  (unsigned)(p->size / 1024U), (unsigned)ESP32S3_PSRAM_BASE, (unsigned)p->check);
  pbl_shell_print(sh, "MR0 %02x MR1 %02x MR2 %02x MR3 %02x MR4 %02x MR8 %02x", p->mr[0], p->mr[1],
                  p->mr[2], p->mr[3], p->mr[4], p->mr[8]);
  pbl_shell_print(sh, "MR0-1 first 0x%04x, probe 0x%08x 0x%08x", (unsigned)p->probe[0],
                  (unsigned)p->probe[1], (unsigned)p->probe[2]);
  for (unsigned i = 0U; i < 12U; i++) {
    pbl_shell_print(sh, "IO_MUX GPIO%u 0x%08x now 0x%08x", 26U + i, (unsigned)p->iomux[i],
                    (unsigned)*(volatile uint32_t *)(0x60009004U + 4U * (26U + i)));
  }
  return 0;
}

// Every word written with its own address, then read back
static int prv_cmd_test(const struct pbl_shell *sh, size_t argc, char **argv) {
  const uint32_t size = esp32s3_psram.size;
  volatile uint32_t *mem = (volatile uint32_t *)ESP32S3_PSRAM_BASE;
  uint32_t bad = 0U;

  if (size == 0U) {
    pbl_shell_error(sh, "no PSRAM");
    return -ENODEV;
  }
  const uint32_t t0 = pbl_cycle_get_32();
  for (uint32_t i = 0U; i < size / 4U; i++) {
    mem[i] = (i * 2654435761U) ^ 0xa5a5a5a5U;
  }
  const uint32_t t1 = pbl_cycle_get_32();
  for (uint32_t i = 0U; i < size / 4U; i++) {
    if (mem[i] != ((i * 2654435761U) ^ 0xa5a5a5a5U)) {
      if (bad < 4U) {
        pbl_shell_print(sh, "bad at 0x%08x: 0x%08x", (unsigned)(uintptr_t)&mem[i],
                        (unsigned)mem[i]);
      }
      bad++;
    }
  }
  const uint32_t t2 = pbl_cycle_get_32();
  const uint32_t per_us = pbl_cycles_per_sec() / 1000000U;
  pbl_shell_print(sh, "%u KiB: %u bad words, write %u ms, read %u ms", (unsigned)(size / 1024U),
                  (unsigned)bad, (unsigned)((t1 - t0) / per_us / 1000U),
                  (unsigned)((t2 - t1) / per_us / 1000U));
  return bad == 0U ? 0 : -EIO;
}

PBL_SHELL_SUBCMD_SET_CREATE(sub_psram);
PBL_SHELL_CMD_REGISTER(psram, sub_psram, "PSRAM", prv_cmd_info);
PBL_SHELL_SUBCMD_ADD(sub_psram, info, nullptr, "Show the bring-up", prv_cmd_info, 0, 0);
PBL_SHELL_SUBCMD_ADD(sub_psram, test, nullptr, "Write and check all of it", prv_cmd_test, 0, 0);
