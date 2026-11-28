/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "input_buttons.h"

#include <pbl/input/input.h>
#include <pbl/kernel/irq.h>

#include <kernel/events.h>

#ifdef CONFIG_BOARD_T_DECK_PRO
#include "text_entry.h"

#include <dt-bindings/input/input.h>
#endif

static const uint16_t s_codes[NUM_BUTTONS] = {
  [BUTTON_ID_BACK] = PBL_INPUT_KEY_BACK,
  [BUTTON_ID_UP] = PBL_INPUT_KEY_UP,
  [BUTTON_ID_SELECT] = PBL_INPUT_KEY_SELECT,
  [BUTTON_ID_DOWN] = PBL_INPUT_KEY_DOWN,
};

static bool s_enabled;
static bool s_rotated;
// Indexed by the key's position in s_codes, whatever the rotation.
static uint8_t s_pressed;

#ifdef CONFIG_BOARD_T_DECK_PRO
// Track keyboard aliases separately from the physical and injected Pebble buttons.
static uint8_t s_keyboard_pressed;

static bool prv_keyboard_button(uint16_t code, ButtonId *button) {
  switch (code) {
    case KEY_U:
      *button = BUTTON_ID_UP;
      return true;
    case KEY_D:
      *button = BUTTON_ID_DOWN;
      return true;
    case KEY_BACKSPACE:
      *button = BUTTON_ID_BACK;
      return true;
    case KEY_ENTER:
      *button = BUTTON_ID_SELECT;
      return true;
    default:
      return false;
  }
}

static bool prv_keyboard_key(uint16_t code) {
  return (code >= KEY_Q && code <= KEY_P) || (code >= KEY_A && code <= KEY_L) ||
         (code >= KEY_Z && code <= KEY_M) || code == KEY_BACKSPACE || code == KEY_ENTER ||
         code == KEY_SPACE || code == KEY_LEFTSHIFT || code == KEY_RIGHTSHIFT ||
         code == KEY_LEFTALT || code == KEY_LEFTMETA || code == KEY_MICMUTE || code == KEY_DOLLAR;
}
#endif

static ButtonId prv_rotate(ButtonId id) {
  if (s_rotated && id == BUTTON_ID_UP) {
    return BUTTON_ID_DOWN;
  }
  if (s_rotated && id == BUTTON_ID_DOWN) {
    return BUTTON_ID_UP;
  }
  return id;
}

uint16_t input_buttons_code(ButtonId id) {
  return s_codes[prv_rotate(id)];
}

void input_buttons_enable(void) {
  s_enabled = true;
}

void input_buttons_set_rotated(bool rotated) {
  s_rotated = rotated;
}

uint8_t input_buttons_get_state(void) {
  uint8_t state = 0;
  uint8_t pressed = s_pressed;
#ifdef CONFIG_BOARD_T_DECK_PRO
  pressed |= s_keyboard_pressed;
#endif

  for (ButtonId id = 0; id < NUM_BUTTONS; id++) {
    if (pressed & (1U << id)) {
      state |= 1U << prv_rotate(id);
    }
  }

  return state;
}

static void prv_input_cb(const struct pbl_input_event *evt, void *user_data) {
  if (evt->type != PBL_INPUT_EV_KEY) {
    return;
  }

  uint16_t code = evt->code;
  uint8_t *source = &s_pressed;
#ifdef CONFIG_BOARD_T_DECK_PRO
  if (prv_keyboard_key(code)) {
    ButtonId alias;
    const bool has_alias = prv_keyboard_button(code, &alias);
    const bool held_for_navigation = has_alias && (s_keyboard_pressed & (1U << alias));
    // Whether the editor opens or closes on key-down, finish the pair at the original target.
    if (!held_for_navigation && text_entry_handle_key(code, evt->value != 0)) {
      return;
    }
    if (!has_alias || (!evt->value && !held_for_navigation)) {
      return;
    }
    source = &s_keyboard_pressed;
    code = s_codes[alias];
  }
#endif
  if (code == PBL_INPUT_KEY_HOME) {
#ifdef CONFIG_BOARD_XTEINK_X4_PRO
    code = PBL_INPUT_KEY_SELECT;
#else
    code = PBL_INPUT_KEY_BACK;
#endif
  }
  for (ButtonId key = 0; key < NUM_BUTTONS; key++) {
    if (s_codes[key] != code) {
      continue;
    }

#ifdef CONFIG_BOARD_T_DECK_PRO
    uint8_t before = (s_pressed | s_keyboard_pressed) & (1U << key);
#endif
    if (evt->value) {
      *source |= 1U << key;
    } else {
      *source &= ~(1U << key);
    }

#ifdef CONFIG_BOARD_T_DECK_PRO
    if (before == ((s_pressed | s_keyboard_pressed) & (1U << key))) {
      return;
    }
#endif
    if (!s_enabled) {
      return;
    }

    PebbleEvent e = {
      .type = evt->value ? PEBBLE_BUTTON_DOWN_EVENT : PEBBLE_BUTTON_UP_EVENT,
      .button.button_id = prv_rotate(key),
    };

    if (pbl_in_isr()) {
      event_put_isr(&e);
    } else {
      event_put(&e);
    }
    return;
  }
}

PBL_INPUT_CALLBACK_DEFINE(prv_input_cb, nullptr);
