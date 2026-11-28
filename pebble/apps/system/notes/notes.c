/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_BOARD_T_DECK_PRO

#include <stdio.h>
#include <string.h>

#include <pbl/i18n/i18n.h>
#include <pbl/settings/settings.h>
#include <pbl/util/misc.h>

#include <applib/app.h>
#include <applib/app_malloc.h>
#include <applib/ui/text_entry/text_entry_view.h>
#include <kernel/text_entry.h>
#include <process_management/pebble_process_md.h>
#include <resource/resource_ids.auto.h>

enum {
  NOTE_COUNT = 6,
  NOTE_CAPACITY = 1024,
  PREVIEW_CAPACITY = 42
};
static const char s_notes_file[] = "/notes";

typedef struct {
  Window window;
  MenuLayer menu;
  TextEntryView editor;
  struct pbl_settings_file storage;
  bool storage_ready;
  unsigned index;
  char title[16];
  char text[NOTE_CAPACITY];
  char preview[NOTE_COUNT][PREVIEW_CAPACITY];
} NotesApp;

static void prv_read(NotesApp *app, unsigned index, char *text, size_t capacity) {
  const uint8_t key = index;
  text[0] = '\0';
  if (!app->storage_ready) {
    return;
  }
  size_t count = pbl_settings_get_len(&app->storage, &key, sizeof(key));
  count = PBL_MIN(count, capacity - 1);
  if (count && pbl_settings_get(&app->storage, &key, sizeof(key), text, count) == 0) {
    text[count] = '\0';
  }
}

static void prv_preview(NotesApp *app, unsigned index) {
  char *preview = app->preview[index];
  prv_read(app, index, preview, PREVIEW_CAPACITY);
  preview[strcspn(preview, "\n")] = '\0';
}

static bool prv_save(const char *text, size_t length, void *context) {
  NotesApp *app = context;
  const uint8_t key = app->index;
  if (!app->storage_ready ||
      pbl_settings_set(&app->storage, &key, sizeof(key), text, length) != 0) {
    return false;
  }
  prv_preview(app, app->index);
  menu_layer_reload_data(&app->menu);
  return true;
}

static uint16_t prv_rows(MenuLayer *menu, uint16_t section, void *context) {
  return NOTE_COUNT;
}

static int16_t prv_height(MenuLayer *menu, MenuIndex *index, void *context) {
  return 44;
}

static void prv_draw(GContext *ctx, const Layer *cell, MenuIndex *index, void *context) {
  NotesApp *app = context;
  char label[16];
  snprintf(label, sizeof(label), "Note %u", index->row + 1);
  const char *preview = app->preview[index->row];
  menu_cell_basic_draw(ctx, cell, label, preview[0] ? preview : "Empty", NULL);
}

static void prv_open(MenuLayer *menu, MenuIndex *index, void *context) {
  NotesApp *app = context;
  app->index = index->row;
  snprintf(app->title, sizeof(app->title), "Note %u", app->index + 1);
  prv_read(app, app->index, app->text, sizeof(app->text));
  text_entry_view_push(&app->editor, app->title, app->text, sizeof(app->text), prv_save, app);
}

static void prv_main(void) {
  NotesApp *app = app_zalloc_check(sizeof(*app));
  app->storage_ready = pbl_settings_open_growable(&app->storage, s_notes_file, 8192, 1024) == 0;
  window_init(&app->window, WINDOW_NAME("Notes"));
  Layer *root = window_get_root_layer(&app->window);
  GRect bounds;
  layer_get_bounds(root, &bounds);
  menu_layer_init(&app->menu, &bounds);
  for (unsigned i = 0; i < NOTE_COUNT; i++) {
    prv_preview(app, i);
  }
  menu_layer_set_callbacks_by_value(&app->menu, app,
                                    (MenuLayerCallbacks){
                                      .get_num_rows = prv_rows,
                                      .get_cell_height = prv_height,
                                      .draw_row = prv_draw,
                                      .select_click = prv_open,
                                    });
  menu_layer_set_click_config_onto_window(&app->menu, &app->window);
  layer_add_child(root, menu_layer_get_layer(&app->menu));
  app_window_stack_push(&app->window, false);
  app_event_loop();
  text_entry_end(app->editor.session);
  if (app->storage_ready) {
    pbl_settings_close(&app->storage);
  }
  app_free(app);
}

const PebbleProcessMd *notes_app_get_info(void) {
  static const PebbleProcessMdSystem s_info = {
    .common =
        {
          .main_func = prv_main,
          .uuid =
              {0x6f, 0xa5, 0xb0, 0x8a, 0xe5, 0xf6, 0x48, 0x75, 0x87, 0xfd, 0xbd, 0x9a, 0x20, 0x34,
               0x98, 0xe2},
        },
    .name = pbl_i18n_noop("Notes"),
    .icon_resource_id = RESOURCE_ID_GENERIC_EMAIL_TINY,
  };
  return (const PebbleProcessMd *)&s_info;
}
#endif
