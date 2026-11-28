/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <pbl/input/input.h>

#include <clar.h>
#include <dt-bindings/input/input.h>
#include <kernel/events.h>
#include <kernel/input_buttons.h>
#include <kernel/text_entry.h>

static bool s_editing;
static unsigned int s_key_count;
static unsigned int s_button_count;
static uint16_t s_last_key;
static bool s_down;

bool text_entry_handle_key(uint16_t code, bool pressed) {
  if (s_editing) {
    s_key_count++;
    s_last_key = code;
    s_down = pressed;
  }
  return s_editing;
}

bool pbl_in_isr(void) {
  return false;
}

void event_put_isr(PebbleEvent *event) {
  cl_fail("test keys should be delivered in thread context");
}

void event_put(PebbleEvent *event) {
  s_button_count++;
}

void test_keyboard_buttons__initialize(void) {
  s_editing = false;
  s_button_count = 0;
  s_key_count = 0;
  input_buttons_enable();
}

void test_keyboard_buttons__release_stays_with_navigation_when_editor_opens(void) {
  pbl_input_report_key(KEY_ENTER, true, true);
  cl_assert_equal_i(1 << BUTTON_ID_SELECT, input_buttons_get_state());
  s_editing = true;
  pbl_input_report_key(KEY_ENTER, false, true);
  cl_assert_equal_i(0, input_buttons_get_state());
  cl_assert_equal_i(0, s_key_count);
  cl_assert_equal_i(2, s_button_count);
}

void test_keyboard_buttons__editor_close_does_not_create_button_release(void) {
  s_editing = true;
  pbl_input_report_key(KEY_U, true, true);
  cl_assert_equal_i(KEY_U, s_last_key);
  cl_assert(s_down);
  s_editing = false;
  pbl_input_report_key(KEY_U, false, true);
  cl_assert_equal_i(0, s_button_count);
}

void test_keyboard_buttons__modifier_pairs_and_true_buttons_stay_separate(void) {
  s_editing = true;
  pbl_input_report_key(KEY_LEFTSHIFT, true, true);
  pbl_input_report_key(KEY_LEFTSHIFT, false, true);
  pbl_input_report_key(PBL_INPUT_KEY_BACK, true, true);
  pbl_input_report_key(PBL_INPUT_KEY_BACK, false, true);
  cl_assert_equal_i(KEY_LEFTSHIFT, s_last_key);
  cl_assert(!s_down);
  cl_assert_equal_i(2, s_key_count);
  cl_assert_equal_i(2, s_button_count);
}

void test_keyboard_buttons__simultaneous_alias_and_button_hold_until_both_released(void) {
  pbl_input_report_key(KEY_BACKSPACE, true, true);
  pbl_input_report_key(PBL_INPUT_KEY_BACK, true, true);
  pbl_input_report_key(KEY_BACKSPACE, false, true);
  cl_assert_equal_i(1 << BUTTON_ID_BACK, input_buttons_get_state());
  pbl_input_report_key(PBL_INPUT_KEY_BACK, false, true);
  cl_assert_equal_i(0, input_buttons_get_state());
  cl_assert_equal_i(2, s_button_count);
}
