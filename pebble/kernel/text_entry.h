/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

// A session belongs to the currently visible trusted OS editor.
uint32_t text_entry_begin(void);
void text_entry_end(uint32_t session);
void text_entry_reset(void);

// Returns true when the editor has claimed the event.
bool text_entry_handle_key(uint16_t code, bool pressed);
