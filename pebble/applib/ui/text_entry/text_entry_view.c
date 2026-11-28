/* SPDX-License-Identifier: Apache-2.0 */

#include "text_entry_view.h"

#include "completion.h"

#include <stdlib.h>
#include <string.h>

#include <pbl/util/misc.h>

#include <applib/fonts/fonts.h>
#include <applib/graphics/gcontext.h>
#include <applib/touch_service.h>
#include <dt-bindings/input/input.h>
#include <kernel/text_entry.h>

enum {
  SHIFT_LEFT = 1,
  SHIFT_RIGHT = 2,
  ALT = 4,
  SYM = 8,
  SHIFT = SHIFT_LEFT | SHIFT_RIGHT
};

struct key_character {
  uint16_t key;
  char letter;
  char symbol;
};

static const struct key_character s_layout[] = {
  {KEY_Q, 'q', '#'}, {KEY_W, 'w', '1'}, {KEY_E, 'e', '2'},  {KEY_R, 'r', '3'}, {KEY_T, 't', '('},
  {KEY_Y, 'y', ')'}, {KEY_U, 'u', '_'}, {KEY_I, 'i', '-'},  {KEY_O, 'o', '+'}, {KEY_P, 'p', '@'},
  {KEY_A, 'a', '*'}, {KEY_S, 's', '4'}, {KEY_D, 'd', '5'},  {KEY_F, 'f', '6'}, {KEY_G, 'g', '/'},
  {KEY_H, 'h', ':'}, {KEY_J, 'j', ';'}, {KEY_K, 'k', '\''}, {KEY_L, 'l', '"'}, {KEY_Z, 'z', '7'},
  {KEY_X, 'x', '8'}, {KEY_C, 'c', '9'}, {KEY_V, 'v', '?'},  {KEY_B, 'b', '!'}, {KEY_N, 'n', ','},
  {KEY_M, 'm', '.'},
};

static size_t prv_word_start(const TextEntryView *view) {
  size_t start = view->caret;
  while (start > 0 && view->text[start - 1] != ' ' && view->text[start - 1] != '\n') {
    start--;
  }
  return start;
}

static bool prv_word_end(const TextEntryView *view) {
  return view->caret == view->length || view->text[view->caret] == ' ' ||
         view->text[view->caret] == '\n';
}

static bool prv_replace(TextEntryView *view, size_t start, const char *value, size_t length) {
  size_t result_length = view->length - (view->caret - start) + length;
  if (result_length >= view->capacity) {
    view->status = "Note is full";
    return false;
  }
  memmove(view->text + start + length, view->text + view->caret, view->length - view->caret + 1);
  if (length != 0) {
    memcpy(view->text + start, value, length);
  }
  view->length = result_length;
  view->caret = start + length;
  view->keep_typed_word = false;
  return true;
}

static void prv_refresh(TextEntryView *view) {
  size_t begin = prv_word_start(view);
  memset(view->suggestions, 0, sizeof(view->suggestions));
  if (!view->keep_typed_word && prv_word_end(view)) {
    text_entry_complete(view->text + begin, view->caret - begin, view->suggestions);
    if (view->suggestions[0] == NULL) {
      view->suggestions[0] = text_entry_correct(view->text + begin, view->caret - begin);
    }
  }
  view->selected = 0;
  layer_mark_dirty(&view->canvas);
}

static void prv_refresh_timer(void *context) {
  TextEntryView *view = context;
  view->refresh_timer = NULL;
  prv_refresh(view);
}

static void prv_schedule_refresh(TextEntryView *view) {
  if (!view->refresh_timer) {
    // Batch typing bursts so drawing cannot starve the app's input queue.
    view->refresh_timer = app_timer_register(60, prv_refresh_timer, view);
    if (!view->refresh_timer) {
      prv_refresh(view);
    }
  }
}

static void prv_flush_refresh(TextEntryView *view) {
  if (view->refresh_timer) {
    app_timer_cancel(view->refresh_timer);
    prv_refresh_timer(view);
  }
}

static void prv_insert_space(TextEntryView *view, const char *chosen) {
  size_t begin = prv_word_start(view);
  size_t n = view->caret - begin;
  const char *candidate = chosen;
  char punctuation = '\0';
  if (candidate == NULL && !view->keep_typed_word && prv_word_end(view)) {
    size_t stem = n;
    if (stem > 0 && strchr(".,?!", view->text[view->caret - 1]) != NULL) {
      punctuation = view->text[view->caret - 1];
      stem--;
    }
    candidate = text_entry_correct(view->text + begin, stem);
  }
  if (candidate != NULL && n < sizeof(view->undo_word)) {
    char replacement[TEXT_ENTRY_WORD_MAX + 2];
    size_t len = strlen(candidate);
    memcpy(replacement, candidate, len);
    if (punctuation) {
      replacement[len++] = punctuation;
    }
    replacement[len] = ' ';
    memcpy(view->undo_word, view->text + begin, n);
    view->undo_word[n] = '\0';
    if (prv_replace(view, begin, replacement, len + 1)) {
      view->undo_caret = view->caret;
      view->undo_inserted = (uint8_t)(len + 1);
      view->status = "Backspace undoes correction";
      return;
    }
  }
  (void)prv_replace(view, view->caret, " ", 1);
}

static void prv_save(TextEntryView *view) {
  if (view->save(view->text, view->length, view->context)) {
    app_window_stack_pop(false);
  } else {
    view->status = "Could not save. Try again.";
    layer_mark_dirty(&view->canvas);
  }
}

static char prv_character(uint16_t code, uint8_t modifiers) {
  if (code == KEY_DOLLAR) {
    return '$';
  }
  if (code == KEY_MICMUTE && (modifiers & (ALT | SYM))) {
    return '0';
  }
  for (size_t i = 0; i < PBL_ARRAY_SIZE(s_layout); i++) {
    if (s_layout[i].key == code) {
      if (modifiers & (ALT | SYM)) {
        return s_layout[i].symbol;
      }
      return s_layout[i].letter - ((modifiers & SHIFT) ? 'a' - 'A' : 0);
    }
  }
  return '\0';
}

static uint8_t prv_modifier(uint16_t code) {
  switch (code) {
    case KEY_LEFTSHIFT:
      return SHIFT_LEFT;
    case KEY_RIGHTSHIFT:
      return SHIFT_RIGHT;
    case KEY_LEFTALT:
      return ALT;
    case KEY_LEFTMETA:
      return SYM;
    default:
      return 0;
  }
}

static void prv_next_suggestion(TextEntryView *view) {
  prv_flush_refresh(view);
  if (view->suggestions[0] != NULL) {
    view->selected = (view->selected + 1) % TEXT_ENTRY_CANDIDATES;
    if (!view->suggestions[view->selected]) {
      view->selected = 0;
    }
    layer_mark_dirty(&view->canvas);
  }
}

static void prv_key(PebbleEvent *event, void *context) {
  TextEntryView *view = context;
  if (event->text_entry_key.session != view->session) {
    return;
  }
  const uint16_t code = event->text_entry_key.code;
  const uint8_t modifier = prv_modifier(code);
  if (modifier) {
    if (event->text_entry_key.pressed) {
      view->modifiers |= modifier;
    } else {
      view->modifiers &= ~modifier;
    }
    layer_mark_dirty(&view->canvas);
    return;
  }
  if (!event->text_entry_key.pressed) {
    return;
  }
  const bool undo = code == KEY_BACKSPACE && view->undo_inserted && view->caret == view->undo_caret;
  view->status = NULL;
  if (undo) {
    (void)prv_replace(view, view->caret - view->undo_inserted, view->undo_word,
                      strlen(view->undo_word));
    view->undo_inserted = 0;
    view->keep_typed_word = true;
    view->status = "Space keeps what you typed";
    prv_schedule_refresh(view);
    return;
  }
  view->undo_inserted = 0;
  if (code == KEY_SPACE && (view->modifiers & ALT)) {
    prv_next_suggestion(view);
    return;
  }
  if (code == KEY_ENTER && (view->modifiers & SHIFT)) {
    prv_save(view);
    return;
  }
  if (code == KEY_ENTER && (view->modifiers & ALT)) {
    prv_flush_refresh(view);
    if (view->suggestions[view->selected]) {
      prv_insert_space(view, view->suggestions[view->selected]);
    }
  } else if (code == KEY_SPACE) {
    prv_insert_space(view, NULL);
  } else if (code == KEY_ENTER) {
    (void)prv_replace(view, view->caret, "\n", 1);
  } else if (code == KEY_BACKSPACE && view->caret > 0) {
    (void)prv_replace(view, view->caret - 1, NULL, 0);
  } else if (code == KEY_J && (view->modifiers & SYM)) {
    if (view->caret > 0) {
      view->caret--;
      view->keep_typed_word = false;
    }
  } else if (code == KEY_L && (view->modifiers & SYM)) {
    if (view->caret < view->length) {
      view->caret++;
      view->keep_typed_word = false;
    }
  } else {
    const char c = prv_character(code, view->modifiers);
    if (c == '\0') {
      return;
    }
    (void)prv_replace(view, view->caret, &c, 1);
  }
  prv_schedule_refresh(view);
}

static void prv_select(ClickRecognizerRef recognizer, void *context) {
  TextEntryView *view = context;
  prv_flush_refresh(view);
  if (view->suggestions[view->selected]) {
    prv_insert_space(view, view->suggestions[view->selected]);
    prv_refresh(view);
  } else {
    prv_save(view);
  }
}

static void prv_cycle(ClickRecognizerRef recognizer, void *context) {
  prv_next_suggestion(context);
}

static void prv_clicks(void *context) {
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select);
  window_single_click_subscribe(BUTTON_ID_UP, prv_cycle);
  window_single_click_subscribe(BUTTON_ID_DOWN, prv_cycle);
}

static void prv_draw_text(GContext *ctx, GFont font, const char *text, GRect box) {
  graphics_draw_text(ctx, text, font, box, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft,
                     NULL);
}

enum {
  EDITOR_TOP = 29,
  FOOTER_HEIGHT = 55,
  LINE_HEIGHT = 22,
  MARGIN = 7
};

static size_t prv_line_end(const TextEntryView *view, size_t start, unsigned limit,
                           const uint8_t advance[128]) {
  unsigned used = 0;
  size_t end = start, break_at = start;
  while (end < view->length && view->text[end] != '\n') {
    const unsigned char c = view->text[end];
    unsigned width = PBL_MAX(1, advance[c & 0x7f]);
    if (used + width > limit && end > start) {
      return break_at > start ? break_at : end;
    }
    used += width;
    end++;
    if (c == ' ') {
      break_at = end;
    }
  }
  return end;
}

static size_t prv_next_line(const TextEntryView *view, size_t end) {
  return end < view->length && view->text[end] == '\n' ? end + 1 : end;
}

static bool prv_line_has_caret(const TextEntryView *view, size_t start, size_t end) {
  return view->caret >= start &&
         (view->caret < end || (view->caret == end && prv_next_line(view, end) != end) ||
          (view->caret == end && end == view->length));
}

static void prv_draw_editor(TextEntryView *view, GContext *ctx, int width, int height, GFont font) {
  const unsigned limit = PBL_CLAMP(width - 2 * MARGIN - 1, 1, 240);
  const unsigned rows = PBL_MAX(1, (height - EDITOR_TOP - FOOTER_HEIGHT) / LINE_HEIGHT);
  uint8_t advance[128] = {0};
  for (unsigned c = ' '; c <= '~'; c++) {
    advance[c] = PBL_MAX(1, text_resources_get_glyph_horiz_advance(&ctx->font_cache, c, font));
  }
  size_t start = 0, visible = 0;
  unsigned line = 0;
  while (start < view->caret) {
    size_t end = prv_line_end(view, start, limit, advance);
    if (prv_line_has_caret(view, start, end)) {
      break;
    }
    start = prv_next_line(view, end);
    if (++line >= rows) {
      visible = prv_next_line(view, prv_line_end(view, visible, limit, advance));
    }
  }
  for (unsigned row = 0; row < rows; row++) {
    const int y = EDITOR_TOP + row * LINE_HEIGHT;
    const size_t end = prv_line_end(view, visible, limit, advance);
    char line_text[241];
    const size_t length = end - visible;
    memcpy(line_text, view->text + visible, length);
    line_text[length] = '\0';
    prv_draw_text(ctx, font, line_text, GRect(MARGIN, y, limit + 1, LINE_HEIGHT));
    if (prv_line_has_caret(view, visible, end)) {
      int x = MARGIN;
      for (size_t i = visible; i < view->caret; i++) {
        x += advance[(uint8_t)view->text[i] & 0x7f];
      }
      graphics_context_set_stroke_color(ctx, GColorBlack);
      graphics_draw_line(ctx, GPoint(x, y + 4), GPoint(x, y + LINE_HEIGHT - 2));
    }
    if (end == view->length) {
      break;
    }
    visible = prv_next_line(view, end);
  }
}

static void prv_draw(Layer *layer, GContext *ctx) {
  TextEntryView *view = PBL_CONTAINER_OF(layer, TextEntryView, canvas);
  GRect bounds;
  layer_get_bounds(layer, &bounds);
  const GSize size = bounds.size;
  GFont font = fonts_get_system_font(FONT_KEY_GOTHIC_18);
  GFont bold = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD);
  GFont small = fonts_get_system_font(FONT_KEY_GOTHIC_14);
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, &bounds);
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, &GRect(0, 0, size.w, 24));
  graphics_context_set_text_color(ctx, GColorWhite);
  prv_draw_text(ctx, bold, view->title, GRect(7, 1, size.w - 14, 22));
  graphics_context_set_text_color(ctx, GColorBlack);
  prv_draw_editor(view, ctx, size.w, size.h, font);

  const int top = size.h - FOOTER_HEIGHT;
  graphics_context_set_stroke_color(ctx, GColorBlack);
  graphics_draw_line(ctx, GPoint(0, top), GPoint(size.w - 1, top));
  for (unsigned i = 0; i < TEXT_ENTRY_CANDIDATES && view->suggestions[i]; i++) {
    const int width = size.w / TEXT_ENTRY_CANDIDATES;
    GRect cell = GRect(i * width, top + 1, width, 18);
    if (i == view->selected) {
      graphics_fill_rect(ctx, &cell);
      graphics_context_set_text_color(ctx, GColorWhite);
    } else {
      graphics_context_set_text_color(ctx, GColorBlack);
    }
    prv_draw_text(ctx, bold, view->suggestions[i],
                  GRect(cell.origin.x + 4, top + 1, width - 8, 18));
  }
  graphics_context_set_text_color(ctx, GColorBlack);
  const char *message = view->status;
  if (message == NULL) {
    message = view->modifiers & SHIFT ? "Shift  |  Enter saves"
              : view->modifiers & SYM ? "Symbols  |  J/L moves cursor"
              : view->modifiers & ALT ? "Symbols  |  Enter completes"
                                      : "Alt+Space next   Alt+Enter complete";
  }
  prv_draw_text(ctx, small, message, GRect(6, top + 22, size.w - 12, 16));
  prv_draw_text(ctx, small, "Back cancels   Shift+Enter saves",
                GRect(6, top + 38, size.w - 12, 16));
}

static void prv_appear(Window *window) {
  TextEntryView *view = window_get_user_data(window);
  view->modifiers = 0;
  view->key_events = (EventServiceInfo){
    .type = PEBBLE_TEXT_ENTRY_KEY_EVENT,
    .handler = prv_key,
    .context = view,
  };
  event_service_client_subscribe(&view->key_events);
  view->session = text_entry_begin();
}

static void prv_disappear(Window *window) {
  TextEntryView *view = window_get_user_data(window);
  if (view->refresh_timer) {
    app_timer_cancel(view->refresh_timer);
    view->refresh_timer = NULL;
  }
  text_entry_end(view->session);
  view->session = 0;
  event_service_client_unsubscribe(&view->key_events);
}

void text_entry_view_push(TextEntryView *view, const char *title, char *text, size_t capacity,
                          bool (*save)(const char *, size_t, void *), void *context) {
  *view = (TextEntryView){
    .title = title,
    .text = text,
    .capacity = capacity,
    .length = strlen(text),
    .caret = strlen(text),
    .save = save,
    .context = context,
  };
  window_init(&view->window, WINDOW_NAME("Text entry"));
  window_set_user_data(&view->window, view);
  window_set_window_handlers(&view->window, &(WindowHandlers){
                                              .appear = prv_appear,
                                              .disappear = prv_disappear,
                                            });
  window_set_touch_tap_requires_action_bar(&view->window, true);
  window_set_click_config_provider_with_context(&view->window, prv_clicks, view);
  GRect bounds;
  layer_get_bounds(window_get_root_layer(&view->window), &bounds);
  layer_init(&view->canvas, &bounds);
  layer_set_update_proc(&view->canvas, prv_draw);
  layer_add_child(window_get_root_layer(&view->window), &view->canvas);
  prv_refresh(view);
  app_window_stack_push(&view->window, false);
}
