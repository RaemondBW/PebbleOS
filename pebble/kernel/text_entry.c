/* SPDX-License-Identifier: Apache-2.0 */

#include "text_entry.h"

#include <stdatomic.h>

#include <pbl/kernel/irq.h>

#include <dt-bindings/input/input.h>
#include <kernel/events.h>

static atomic_uint s_session;
static atomic_uint s_generation;

uint32_t text_entry_begin(void) {
  uint32_t session;
  do {
    session = atomic_fetch_add(&s_generation, 1) + 1;
  } while (session == 0);
  atomic_store(&s_session, session);
  return session;
}

void text_entry_end(uint32_t session) {
  atomic_compare_exchange_strong(&s_session, &session, 0);
}

void text_entry_reset(void) {
  atomic_store(&s_session, 0);
}

bool text_entry_handle_key(uint16_t code, bool pressed) {
  const uint32_t session = atomic_load(&s_session);
  if (session == 0) {
    return false;
  }
  if (!pressed && code != KEY_LEFTSHIFT && code != KEY_RIGHTSHIFT && code != KEY_LEFTALT &&
      code != KEY_LEFTMETA) {
    return true;
  }
  PebbleEvent event = {
    .type = PEBBLE_TEXT_ENTRY_KEY_EVENT,
    .text_entry_key = {.session = session, .code = code, .pressed = pressed},
  };
  if (pbl_in_isr()) {
    event_put_isr(&event);
  } else {
    event_put(&event);
  }
  return true;
}

#if defined(CONFIG_BOARD_T_DECK_PRO) && defined(CONFIG_SHELL)
#include <errno.h>

#include <pbl/input/input.h>
#include <pbl/shell/shell.h>

static int prv_keyboard_key(const struct pbl_shell *shell, size_t argc, char **argv) {
  unsigned long code, pressed;
  if (pbl_shell_strtoul(argv[1], &code) != 0 || code > UINT16_MAX ||
      pbl_shell_strtoul(argv[2], &pressed) != 0 || pressed > 1) {
    return -EINVAL;
  }
  pbl_input_report_key((uint16_t)code, pressed != 0, true);
  return 0;
}

PBL_SHELL_SUBCMD_SET_CREATE(sub_keyboard);
PBL_SHELL_CMD_REGISTER(keyboard, sub_keyboard, "Keyboard input", nullptr);
PBL_SHELL_SUBCMD_ADD(sub_keyboard, key, nullptr, "Send a Linux key <code> <pressed>",
                     prv_keyboard_key, 3, 0);
#endif
