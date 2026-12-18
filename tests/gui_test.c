#ifdef NDEBUG
#undef NDEBUG
#endif
#include "workspace.h"
#include "saved_query_store.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>

static double seconds(void) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  return time.tv_sec + time.tv_nsec / 1e9;
}

static void frame(Gui *gui) {
  workspace_refresh(gui);
  Rdraw_frame();
  usleep(1000);
}

static void await_count(Gui *gui, int expected) {
  double until = seconds() + 30;
  do {
    frame(gui);
    if (gui->shown == expected && !strstr(gui->last_label, "searching")) return;
  } while (seconds() < until);

  fprintf(stderr, "Expected %d rows, got %s\n", expected, gui->last_label);
  abort();
}

static void key(Gui *gui, RKey key, Ruint modifiers) {
  Rwindow_inject_key(gui->window, key, R_TRUE, modifiers);
  Rwindow_inject_key(gui->window, key, R_FALSE, modifiers);
}

static Rid open_inspector(Gui *gui) {
  key(gui, R_KEY_ENTER, 0);
  double until = seconds() + 3;
  for (;;) {
    Rid focus = Rwindow_get_focused_widget(gui->window);
    if (Rwidget_get_type(focus) == R_WIDGET_TEXT_EDITOR) return focus;
    frame(gui);
    assert(seconds() < until);
  }
}

static void submit(Gui *gui, const char *expression) {
  Rwidget_focus(gui->table);
  key(gui, R_KEY_SLASH, 0);
  Rwindow_inject_text(gui->window, "/");
  Rtext_input_select_all(gui->input);
  Rwindow_inject_text(gui->window, expression);
  key(gui, R_KEY_ENTER, 0);
}

static void append(const char *path, const char *line) {
  FILE *out = fopen(path, "a");
  assert(out);
  assert(fputs(line, out) >= 0);
  assert(fclose(out) == 0);
}

static void open_workspace(Gui *gui, Search *search) {
  GuiTab initial = { .levels = LOG_LEVELS_ALL, .scope = SEARCH_ALL_SOURCES };
  gui->view = viewport_create(search);
  assert(gui->view && workspace_build(gui, &initial));
}

static void close_workspace(Gui *gui, Search *search) {
  viewport_destroy(gui->view);
  inspector_destroy(gui->inspector);
  tabs_destroy(gui->tabs);
  explorer_snapshot_destroy(gui->sources);
  Rshutdown();
  explorer_destroy(gui->explorer);
  saved_queries_destroy(gui->saved);
  search_close(search);
}

static void click_at(Gui *gui, float x, float y) {
  Rwindow_inject_mouse_move(gui->window, x, y);
  Rwindow_inject_mouse_button(gui->window, R_MOUSE_LEFT, R_TRUE);
  Rwindow_inject_mouse_button(gui->window, R_MOUSE_LEFT, R_FALSE);
}

static void assert_tail_visible(Gui *gui, int last) {
  float x, y, height;
  Rwidget_get_rect(gui->table, &x, &y, nullptr, &height);
  click_at(gui, x + 20, y + height - 16);
  assert(Rtable_get_selected(gui->table) == last);
}

static void test_resize(Gui *gui, const char *path) {
  const int extra = 200;
  int total = gui->shown + extra;
  FILE *output = fopen(path, "a");
  assert(output);
  for (int i = 0; i < extra; i++) assert(fputs("INFO resize record\n", output) >= 0);
  assert(fclose(output) == 0);
  await_count(gui, total);

  const int sizes[][2] = { { 1900, 1016 }, { 1280, 820 }, { 720, 480 }, { 1280, 820 }, { 1900, 1016 } };
  key(gui, R_KEY_END, 0);
  for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); i++) {
    Rwindow_set_size(gui->window, sizes[i][0], sizes[i][1]);
    frame(gui);
    assert_tail_visible(gui, total - 1);
  }

  key(gui, R_KEY_HOME, 0);
  float x, y;
  Rwidget_get_rect(gui->table, &x, &y, nullptr, nullptr);
  Rwindow_inject_mouse_move(gui->window, x + 20, y + 100);
  Rwindow_inject_mouse_wheel(gui->window, 0, -5);
  frame(gui);
  assert(!strcmp(Rlabel_get_text(gui->follow), "Follow off"));
  int top = gui->first_painted;
  assert(top > 0 && top < total - 1);
  Rwindow_set_size(gui->window, 720, 480);
  frame(gui);
  assert(gui->first_painted == top);
  Rwindow_set_size(gui->window, 1900, 1016);
  frame(gui);
  assert(gui->first_painted == top);

  key(gui, R_KEY_F, 0);
  frame(gui);
  assert(!strcmp(Rlabel_get_text(gui->follow), "Following"));
  assert_tail_visible(gui, total - 1);
}

static void click(Gui *gui, Rid widget) {
  float x, y, width, height;
  Rwidget_get_rect(widget, &x, &y, &width, &height);
  click_at(gui, x + width / 2, y + height / 2);
}

static Rid find_control(Rid widget, const char *name) {
  if (!strcmp(Rwidget_get_accessible_name(widget), name)) return widget;
  for (int i = 0; i < Rwidget_get_child_count(widget); i++) {
    Rid match = find_control(Rwidget_get_child(widget, i), name);
    if (match != R_INVALID_ID) return match;
  }
  return R_INVALID_ID;
}

static Rid named(Gui *gui, const char *name) {
  Rid result = find_control(Rwindow_get_content(gui->window), name);
  assert(result != R_INVALID_ID);
  return result;
}

static void create_saved(Gui *gui, Rid button, const char *name, const char *expression) {
  click(gui, button);
  assert(Rwindow_has_dialog(gui->window));
  Rwindow_inject_text(gui->window, name);
  key(gui, R_KEY_TAB, 0);
  Rwindow_inject_text(gui->window, expression);
  key(gui, R_KEY_ENTER, 0);
  assert(!Rwindow_has_dialog(gui->window));
  assert(Rwindow_get_focused_widget(gui->window) == button);
  frame(gui);
}

static void test_saved_queries(Gui *gui) {
  const char *failure = "json | (http.status >= 500 AND http.status < 600) OR event == \"panic\"";
  const char *routine = "json | event == \"access\" AND http.status >= 200 AND http.status < 400";
  frame(gui);
  float x, y, width, upper, lower;
  Rwidget_get_rect(gui->sidebar, &x, &y, &width, nullptr);
  Rid sources = Rwidget_get_child(gui->sidebar, 0), library = Rwidget_get_child(gui->sidebar, 1);
  Rwidget_get_rect(sources, nullptr, nullptr, nullptr, &upper);
  Rwidget_get_rect(library, nullptr, nullptr, nullptr, &lower);
  assert(upper >= lower - 1 && upper <= lower + 1);
  Rwidget_focus(gui->sidebar);
  key(gui, R_KEY_DOWN, 0);
  frame(gui);
  float adjusted;
  Rwidget_get_rect(sources, nullptr, nullptr, nullptr, &adjusted);
  assert(adjusted > upper + 10);
  key(gui, R_KEY_UP, 0);

  Rwindow_inject_mouse_move(gui->window, x + width + 1, y + 100);
  Rwindow_inject_mouse_button(gui->window, R_MOUSE_LEFT, R_TRUE);
  Rwindow_inject_mouse_move(gui->window, x + 80, y + 100);
  Rwindow_inject_mouse_button(gui->window, R_MOUSE_LEFT, R_FALSE);
  Rwindow_set_size(gui->window, 720, 480);
  frame(gui);
  Rid new = named(gui, "New query"), reconnect = named(gui, "Reconnect");
  for (int i = 0; i < 2; i++) {
    float x, y, w, h, sidebar_x, sidebar_width;
    Rwidget_get_rect(i ? new : reconnect, &x, &y, &w, &h);
    Rwidget_get_rect(gui->sidebar, &sidebar_x, nullptr, &sidebar_width, nullptr);
    assert(x >= sidebar_x && x + w <= sidebar_x + sidebar_width && y + h <= 480 && w > 50 && h > 20);
  }
  click(gui, reconnect);
  await_count(gui, 4);
  click(gui, new);
  assert(Rwindow_has_dialog(gui->window));
  key(gui, R_KEY_ESCAPE, 0);
  assert(!Rwindow_has_dialog(gui->window) && Rwindow_get_focused_widget(gui->window) == new);
  create_saved(gui, new, "Failure", failure);
  create_saved(gui, new, "Routine access", routine);
  await_count(gui, 4);

  Rwidget_focus(gui->input);
  Rwindow_inject_text(gui->window, "checkout");
  click(gui, named(gui, "Failure"));
  await_count(gui, 2);
  click(gui, named(gui, "Actions for Routine access"));
  key(gui, R_KEY_DOWN, 0);
  key(gui, R_KEY_ENTER, 0);
  await_count(gui, 2);
  assert(!*tabs_active(gui->tabs)->query && !strcmp(Rtext_input_get_text(gui->input), "checkout"));

  tabs_new(gui->tabs);
  await_count(gui, 4);
  Rwindow_inject_text(gui->window, "catalog");
  click(gui, named(gui, "Failure"));
  await_count(gui, 2);
  assert(!*tabs_active(gui->tabs)->query && !strcmp(tabs_active(gui->tabs)->draft, "catalog"));
  tabs_cycle(gui->tabs, -1);
  await_count(gui, 2);
  assert(!strcmp(Rtext_input_get_text(gui->input), "checkout"));
  key(gui, R_KEY_ENTER, 0);
  await_count(gui, 1);

  assert(tabs_active(gui->tabs)->selection_count == 2);
  /* After a failed edit the old definition and results remain active. */
  click(gui, named(gui, "Actions for Failure"));
  key(gui, R_KEY_UP, 0);
  key(gui, R_KEY_ENTER, 0);
  frame(gui);
  assert(Rwindow_has_dialog(gui->window));
  key(gui, R_KEY_TAB, 0);
  Rid expression = Rwindow_get_focused_widget(gui->window);
  Rtext_input_set_text(expression, "json | status >");
  key(gui, R_KEY_ENTER, 0);
  assert(Rwindow_has_dialog(gui->window) && Rwindow_get_focused_widget(gui->window) == expression);
  await_count(gui, 1);
  Rtext_input_set_text(expression, "json | http.status == 200");
  key(gui, R_KEY_ENTER, 0);
  assert(!Rwindow_has_dialog(gui->window));
  await_count(gui, 0);

  click(gui, gui->sidebar_button);
  frame(gui);
  assert(!gui->sidebar_visible);
  click(gui, named(gui, "Clear + Include Failure"));
  await_count(gui, 1);
  click(gui, named(gui, "Clear − Exclude Routine access"));
  await_count(gui, 2);

  tabs_cycle(gui->tabs, 1);
  await_count(gui, 3);
  assert(!strcmp(Rtext_input_get_text(gui->input), "catalog"));
  key(gui, R_KEY_ENTER, 0);
  await_count(gui, 1);

  /* The second definition loaded from disk still excludes only normal access. */
  SavedQueryStore store = { 0 };
  saved_query_store_load(&store);
  assert(store.count == 2 && store.items[0].id != store.items[1].id);
  assert(!strcmp(store.items[0].expression, "json | http.status == 200"));
  assert(!strcmp(store.items[1].expression, routine));
  saved_query_store_destroy(&store);
}

static void test_saved_query_writers(void) {
  char config[] = "/tmp/gui-queries-writers-XXXXXX";
  assert(mkdtemp(config) && !setenv("XDG_CONFIG_HOME", config, 1));
  SavedQueryStore first = { 0 }, second = { 0 }, fresh = { 0 };
  char error[160];
  saved_query_store_load(&first);
  saved_query_store_load(&second);
  assert(saved_query_store_save(&first, 0, "Failure", "error", error, sizeof(error)) == SAVED_QUERY_SAVED);
  assert(saved_query_store_save(&second, 0, "Routine access", "access", error, sizeof(error)) == SAVED_QUERY_SAVED);
  saved_query_store_load(&fresh);
  if (fresh.count != 2) fprintf(stderr, "Both saves succeeded, but reload found %zu entries instead of 2\n", fresh.count);
  assert(fresh.count == 2);
  assert(!strcmp(fresh.items[0].name, "Failure") && !strcmp(fresh.items[1].name, "Routine access"));
  uint64_t failure_id = fresh.items[0].id, access_id = fresh.items[1].id;
  assert(failure_id != access_id);

  uint64_t revision = first.items[0].revision;
  assert(saved_query_store_save(&second, failure_id, "Failure", "timeout", error, sizeof(error)) == SAVED_QUERY_SAVED);
  assert(saved_query_store_save(&fresh, access_id, "Routine access", "request", error, sizeof(error)) == SAVED_QUERY_SAVED);
  assert(fresh.items[0].revision > revision && !strcmp(fresh.items[0].expression, "timeout"));
  assert(saved_query_store_save(&first, failure_id, "Failure", "stale", error, sizeof(error)) == SAVED_QUERY_CONFLICT);
  assert(strstr(error, "cancel and reopen Edit"));
  assert(first.count == 2 && first.items[0].revision > revision && !strcmp(first.items[0].expression, "timeout"));
  assert(!strcmp(first.items[1].expression, "request"));

  saved_query_store_destroy(&fresh);
  saved_query_store_load(&fresh);
  assert(fresh.count == 2 && fresh.items[0].id == failure_id && fresh.items[1].id == access_id);
  assert(!strcmp(fresh.items[0].expression, "timeout") && !strcmp(fresh.items[1].expression, "request"));
  assert(saved_query_store_save(&first, failure_id, "Failure", "reopened", error, sizeof(error)) == SAVED_QUERY_SAVED);
  assert(!strcmp(first.items[0].expression, "reopened") && !strcmp(first.items[1].expression, "request"));

  saved_query_store_destroy(&fresh);
  saved_query_store_destroy(&second);
  saved_query_store_destroy(&first);

  char stored[128], lock[128], directory[128];
  snprintf(stored, sizeof(stored), "%s/log-viewer/saved-queries", config);
  snprintf(lock, sizeof(lock), "%s/log-viewer/saved-queries.lock", config);
  snprintf(directory, sizeof(directory), "%s/log-viewer", config);
  assert(!unlink(stored) && !unlink(lock) && !rmdir(directory) && !rmdir(config));
  puts("Saved Query concurrent writer, stale edit, and recovery checks passed");
}

static void open_failure_editor(Gui *gui) {
  click(gui, named(gui, "Actions for Failure"));
  key(gui, R_KEY_UP, 0);
  key(gui, R_KEY_ENTER, 0);
  frame(gui);
  assert(Rwindow_has_dialog(gui->window));
  key(gui, R_KEY_TAB, 0);
}

static void test_saved_query_conflict(Gui *gui) {
  click(gui, gui->sidebar_button);
  frame(gui);
  open_failure_editor(gui);
  Rid expression = Rwindow_get_focused_widget(gui->window);
  Rtext_input_set_text(expression, "stale catalog");

  SavedQueryStore writer = { 0 };
  char error[160];
  saved_query_store_load(&writer);
  assert(writer.count == 2);
  assert(saved_query_store_save(&writer, writer.items[0].id, "Failure", "json | http.status == 502", error, sizeof(error)) == SAVED_QUERY_SAVED);
  saved_query_store_destroy(&writer);

  key(gui, R_KEY_ENTER, 0);
  assert(Rwindow_has_dialog(gui->window) && Rwindow_get_focused_widget(gui->window) == expression);
  assert(!strcmp(Rtext_input_get_text(expression), "stale catalog"));
  await_count(gui, 0);
  key(gui, R_KEY_ENTER, 0);
  assert(Rwindow_has_dialog(gui->window));
  key(gui, R_KEY_ESCAPE, 0);
  assert(!Rwindow_has_dialog(gui->window));
  open_failure_editor(gui);
  expression = Rwindow_get_focused_widget(gui->window);
  assert(!strcmp(Rtext_input_get_text(expression), "json | http.status == 502"));
  Rtext_input_set_text(expression, "json | http.status == 200");
  key(gui, R_KEY_ENTER, 0);
  assert(!Rwindow_has_dialog(gui->window));
  await_count(gui, 1);
}

static void run_saved_query_test(void) {
  char config[] = "/tmp/gui-queries-config-XXXXXX", path[] = "/tmp/gui-queries-log-XXXXXX";
  assert(mkdtemp(config) && !setenv("XDG_CONFIG_HOME", config, 1));
  assert(close(mkstemp(path)) == 0);
  append(
      path,
      "{\"level\":\"info\",\"message\":\"checkout normal\",\"event\":\"access\",\"http\":{\"status\":200}}\n"
      "{\"level\":\"error\",\"message\":\"checkout fallback\",\"event\":\"access\",\"http\":{\"status\":502}}\n"
      "{\"level\":\"error\",\"message\":\"payments panic\",\"event\":\"panic\",\"http\":{\"status\":200}}\n"
      "{\"level\":\"info\",\"message\":\"catalog warm\",\"event\":\"warmup\",\"http\":{\"status\":200}}\n"
  );

  Search *search;
  Gui gui = { 0 };
  log_style_apply();
  assert(search_open(&search, path, "", true) == SOURCE_OPENED);
  open_workspace(&gui, search);
  workspace_present_sources(&gui, 1, path);
  await_count(&gui, 4);
  test_saved_queries(&gui);
  test_saved_query_conflict(&gui);
  close_workspace(&gui, search);

  char stored[128], lock[128], directory[128];
  snprintf(stored, sizeof(stored), "%s/log-viewer/saved-queries", config);
  snprintf(directory, sizeof(directory), "%s/log-viewer", config);
  append(stored, "3 3 2\nBad~[\n4 4 7\nGoodcatalog\n");
  SavedQueryStore restored = { 0 };
  saved_query_store_load(&restored);
  assert(restored.count == 3 && restored.items[2].id == 4 && !strcmp(restored.items[2].expression, "catalog"));
  saved_query_store_destroy(&restored);
  snprintf(lock, sizeof(lock), "%s/log-viewer/saved-queries.lock", config);
  assert(!unlink(path) && !unlink(stored) && !unlink(lock) && !rmdir(directory) && !rmdir(config));
  puts("Saved Query modal, keyboard, per-tab draft, filter composition, and persistence checks passed");
}

static void test_tab_strip(Gui *gui) {
  key(gui, R_KEY_X, 0);
  Rwindow_set_size(gui->window, 720, 480);
  Rid top = Rwidget_get_parent(gui->gear);
  Rid row = Rwidget_get_child(Rwidget_get_child(top, 0), 0);
  Rid strip = Rwidget_get_child(row, 0);
  Rid add = Rwidget_get_child(row, 1);
  Rid view = Rwidget_get_child(strip, 0);
  float x, width;
  Rwidget_get_rect(add, &x, nullptr, &width, nullptr);
  assert(Rtab_view_get_tab_count(view) == 1 && x < 200);
  click(gui, add);
  assert(Rtab_view_get_tab_count(view) == 2);
  float second_x;
  Rwidget_get_rect(add, &second_x, nullptr, nullptr, nullptr);
  assert(second_x > x + 70 && second_x < 320);

  for (int i = 0; i < 12; i++) click(gui, add);
  float offset;
  Rscroll_box_get_offset(strip, &offset, nullptr);
  assert(offset > 0);
  float strip_x, strip_y;
  Rwidget_get_rect(strip, &strip_x, &strip_y, nullptr, nullptr);
  Rwindow_inject_mouse_move(gui->window, strip_x + 20, strip_y + 15);
  Rwindow_inject_mouse_wheel(gui->window, 0, 3);
  float scrolled;
  Rscroll_box_get_offset(strip, &scrolled, nullptr);
  assert(scrolled < offset);
  Rwidget_get_rect(add, &x, nullptr, &width, nullptr);
  assert(x + width <= 720);
  click(gui, add);
  assert(Rtab_view_get_tab_count(view) == 15);
}

static void test_interaction(void) {
  log_style_apply();
  char first[] = "/tmp/gui-log-a-XXXXXX", second[] = "/tmp/gui-log-b-XXXXXX";
  assert(close(mkstemp(first)) == 0 && close(mkstemp(second)) == 0);
  append(first, "{\"level\":\"error\",\"message\":\"needle \\u006Eeedle\"}\nINFO heartbeat\n");
  append(second, "[WARN] retry\nDEBUG heartbeat\n");

  const char *paths[] = { first, second };
  Search *search;
  assert(search_open_paths(&search, paths, 2, "", true) == SOURCE_OPENED);
  Gui gui = { 0 };
  open_workspace(&gui, search);
  assert(Rtable_get_column_count(gui.table) == 3 && gui.sidebar_visible);
  assert(Rwidget_get_visibility(gui.follow) == R_COLLAPSED);
  workspace_present_sources(&gui, 2, "2 sources");
  assert(Rwidget_get_visibility(gui.follow) == R_VISIBLE);
  assert(Rtable_get_column_count(gui.table) == 4);
  await_count(&gui, 4);

  Rwidget_focus(gui.gear);
  key(&gui, R_KEY_ENTER, 0);
  assert(gui.popup_count == 6);
  key(&gui, R_KEY_ESCAPE, 0);
  assert(!gui.popup_count && Rwindow_get_focused_widget(gui.window) == gui.gear);
  key(&gui, R_KEY_ENTER, 0);
  key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(Rtable_get_column_count(gui.table) == 3 && Rtable_get_row_count(gui.table) == 4);
  key(&gui, R_KEY_ENTER, 0);
  key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(Rtable_get_column_count(gui.table) == 4 && Rtable_get_row_count(gui.table) == 4);

  Rwidget_focus(gui.severity);
  key(&gui, R_KEY_ENTER, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(gui.popup_count == LOG_LEVEL_COUNT + 1);
  await_count(&gui, 3);
  key(&gui, R_KEY_ENTER, 0);
  await_count(&gui, 4);
  key(&gui, R_KEY_ESCAPE, 0);
  assert(Rwindow_get_focused_widget(gui.window) == gui.severity);

  double paint_deadline = seconds() + 3;
  const char *message = Rtable_get_cell(gui.table, 0, 3);
  while (strcmp(message, "{\"level\":\"error\",\"message\":\"needle \\u006Eeedle\"}")) {
    frame(&gui);
    assert(seconds() < paint_deadline);
    message = Rtable_get_cell(gui.table, 0, 3);
  }
  assert(gui.cell_style.available && gui.cell_style.json && gui.cell_style.level == LOG_LEVEL_ERROR);

  const char *warning = Rtable_get_cell(gui.table, 2, 3);
  assert(!strcmp(warning, "[WARN] retry"));
  assert(gui.cell_style.available && !gui.cell_style.json && gui.cell_style.level == LOG_LEVEL_WARN);

  submit(&gui, "u006Eeedle");
  await_count(&gui, 1);
  submit(&gui, "~heartbeat");
  await_count(&gui, 2);
  submit(&gui, "~[");
  frame(&gui);
  assert(gui.error[0] && gui.shown == 2 && !strcmp(tabs_active(gui.tabs)->query, "~heartbeat"));
  key(&gui, R_KEY_ESCAPE, 0);
  assert(!strcmp(Rtext_input_get_text(gui.input), "~heartbeat"));

  key(&gui, R_KEY_4, 0);
  await_count(&gui, 1);
  key(&gui, R_KEY_T, 0);
  key(&gui, R_KEY_ESCAPE, 0);
  await_count(&gui, 3);
  key(&gui, R_KEY_0, 0);
  await_count(&gui, 4);

  key(&gui, R_KEY_TAB, 0);
  assert(Rwidget_get_type(Rwindow_get_focused_widget(gui.window)) == R_WIDGET_TREE_VIEW);
  key(&gui, R_KEY_END, 0);
  key(&gui, R_KEY_ENTER, 0);
  await_count(&gui, 2);
  size_t scope = tabs_active(gui.tabs)->scope;
  assert(scope != SEARCH_ALL_SOURCES);
  key(&gui, R_KEY_LEFT, R_MOD_SHIFT);
  await_count(&gui, 1);
  assert(tabs_active(gui.tabs)->scope == SEARCH_ALL_SOURCES);
  key(&gui, R_KEY_RIGHT, R_MOD_SHIFT);
  await_count(&gui, 2);
  assert(tabs_active(gui.tabs)->scope == scope);

  key(&gui, R_KEY_A, 0);
  submit(&gui, "json | level == \"error\"");
  await_count(&gui, 1);
  Rid editor = open_inspector(&gui);
  assert(Rtext_editor_get_token(editor, 0, 0) == R_TOKEN_PUNCTUATION);
  assert(Rtext_editor_get_token(editor, 1, 2) == R_TOKEN_ATTRIBUTE);
  const char *level_line = Rtext_editor_get_line(editor, 1);
  const char *level_value = strstr(level_line, "\"error\"");
  assert(level_value && Rtext_editor_get_token(editor, 1, (int)(level_value - level_line)) == R_TOKEN_STRING);
  key(&gui, R_KEY_SLASH, 0);
  Rwindow_inject_text(gui.window, "needle");
  key(&gui, R_KEY_ENTER, 0);
  assert(Rtext_editor_get_selection(editor, nullptr, nullptr, nullptr, nullptr));
  key(&gui, R_KEY_Y, 0);
  assert(!strcmp(Rclipboard_get_text(), "{\"level\":\"error\",\"message\":\"needle \\u006Eeedle\"}"));
  key(&gui, R_KEY_ESCAPE, 0);
  assert(Rwindow_get_focused_widget(gui.window) == gui.table);

  submit(&gui, "retry");
  await_count(&gui, 1);
  assert(open_inspector(&gui) == editor);
  assert(Rtext_editor_get_token(editor, 0, 0) == R_TOKEN_TEXT);
  float red, blue;
  Rwidget_get_color(editor, R_COLOR_TEXT, &red, nullptr, &blue, nullptr);
  assert(red > blue);
  key(&gui, R_KEY_ESCAPE, 0);

  key(&gui, R_KEY_C, 0);
  await_count(&gui, 4);
  key(&gui, R_KEY_END, 0);
  append(first, "INFO appended\n");
  await_count(&gui, 5);
  assert(Rtable_get_selected(gui.table) == 4);

  Rwidget_focus(gui.gear);
  key(&gui, R_KEY_ENTER, 0);
  assert(gui.popup_count == 6);
  for (int i = 0; i < 3; i++) key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(gui.paused && !gui.popup_count);
  append(first, "INFO paused\n");
  double until = seconds() + 3;
  while (search_status(search).count != 6) {
    frame(&gui);
    assert(seconds() < until);
  }
  assert(gui.shown == 5);
  key(&gui, R_KEY_ENTER, 0);
  for (int i = 0; i < 3; i++) key(&gui, R_KEY_DOWN, 0);
  key(&gui, R_KEY_ENTER, 0);
  await_count(&gui, 6);
  assert(!gui.paused && Rtable_get_selected(gui.table) == 5);

  Rwidget_focus(gui.table);
  test_resize(&gui, first);
  test_tab_strip(&gui);

  Rwidget_focus(gui.table);
  key(&gui, R_KEY_F1, 0);
  assert(Rwindow_has_dialog(gui.window));
  key(&gui, R_KEY_ESCAPE, 0);
  assert(!Rwindow_has_dialog(gui.window));
  key(&gui, R_KEY_Q, 0);
  assert(Rwindow_has_dialog(gui.window));
  key(&gui, R_KEY_N, 0);
  assert(!Rwindow_has_dialog(gui.window));
  key(&gui, R_KEY_Q, 0);
  key(&gui, R_KEY_Y, 0);
  frame(&gui);
  assert(!Rwindow_is_valid(gui.window));

  close_workspace(&gui, search);
  unlink(first);
  unlink(second);
  puts("GUI interaction checks passed");
}

static long peak_rss_kib(void) {
#ifdef __linux__
  /* VmHWM describes this executable, excluding the launching process before exec. */
  FILE *status = fopen("/proc/self/status", "r");
  if (status) {
    char line[256];
    long kib;
    while (fgets(line, sizeof(line), status)) {
      if (sscanf(line, "VmHWM: %ld kB", &kib) == 1) {
        fclose(status);
        return kib;
      }
    }
    fclose(status);
  }
#endif
  struct rusage usage;
  getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
  return usage.ru_maxrss / 1024;
#else
  return usage.ru_maxrss;
#endif
}

static void benchmark(const char *path, int rows) {
  Search *search;
  Gui gui = { 0 };
  double start = seconds();
  assert(search_open(&search, path, "", true) == SOURCE_OPENED);
  open_workspace(&gui, search);
  workspace_present_sources(&gui, 1, path);
  await_count(&gui, rows);
  double ready = seconds();

  int positions[] = { rows - 1, rows / 2, 1234, rows - rows / 8, 0 };
  double seek = 0;
  for (size_t i = 0; i < sizeof(positions) / sizeof(*positions); i++) {
    int row = positions[i];
    Rtable_scroll_to_row(gui.table, row);
    double started = seconds();
    char expected[32];
    snprintf(expected, sizeof(expected), "%d", row + 1);
    while (strcmp(Rtable_get_cell(gui.table, row, COLUMN_RECORD), expected)) {
      frame(&gui);
      assert(seconds() - started < 5);
    }
    assert(*Rtable_get_cell(gui.table, row, COLUMN_SOURCE));
    seek += seconds() - started;
  }

  double idle = seconds();
  clock_t cpu = clock();
  while (seconds() - idle < 1) {
    workspace_refresh(&gui);
    Rdraw_frame();
    usleep(16000);
  }
  double idle_cpu = (double)(clock() - cpu) / CLOCKS_PER_SEC;
  printf(
      "%d rows: ready %.1f ms, mean seek %.1f ms, idle CPU %.1f ms/s, peak RSS %ld KiB\n",
      rows,
      (ready - start) * 1000,
      seek * 200,
      idle_cpu * 1000,
      peak_rss_kib()
  );
  double filtering = seconds();
  submit(&gui, "RARE_MARKER");
  await_count(&gui, 3);
  printf("Three marker records found in %.1f ms\n", (seconds() - filtering) * 1000);
  close_workspace(&gui, search);
}

static SearchStatus await_partial_scan(Gui *gui, Search *search, int rows) {
  double until = seconds() + 5;
  SearchStatus status;
  do {
    frame(gui);
    status = search_status(search);
    assert(seconds() < until);
  } while (!status.searching || !status.scanned || status.scanned >= (size_t)rows);
  return status;
}

static void benchmark_saved(const char *path, int rows) {
  Search *search;
  Gui gui = { 0 };
  assert(search_open(&search, path, "", true) == SOURCE_OPENED);
  open_workspace(&gui, search);
  workspace_present_sources(&gui, 1, path);
  await_count(&gui, rows);
  create_saved(&gui, named(&gui, "New query"), "HTTP records", "json | http.status >= 100 OR http.status == 0");
  click(&gui, named(&gui, "HTTP records"));

  SearchStatus status = await_partial_scan(&gui, search, rows);
  printf("At tab switch: %zu / %d scanned, searching=%d\n", status.scanned, rows, status.searching);
  tabs_new(gui.tabs);
  await_count(&gui, rows);

  tabs_cycle(gui.tabs, -1);
  status = await_partial_scan(&gui, search, rows);
  printf("Old definition in flight: %zu / %d scanned\n", status.scanned, rows);
  click(&gui, named(&gui, "Actions for HTTP records"));
  key(&gui, R_KEY_UP, 0);
  key(&gui, R_KEY_ENTER, 0);
  workspace_refresh(&gui);
  assert(Rwindow_has_dialog(gui.window));
  key(&gui, R_KEY_TAB, 0);
  Rtext_input_set_text(Rwindow_get_focused_widget(gui.window), "json | http.status == 503");
  status = search_status(search);
  printf("At edit commit: %zu / %d scanned, searching=%d\n", status.scanned, rows, status.searching);
  assert(status.searching && status.scanned < (size_t)rows);
  key(&gui, R_KEY_ENTER, 0);
  assert(!Rwindow_has_dialog(gui.window));

  tabs_cycle(gui.tabs, 1);
  await_count(&gui, rows);
  double started = seconds();
  tabs_cycle(gui.tabs, -1);
  await_count(&gui, 1);
  ViewportUpdate update = viewport_update(gui.view);
  assert(update.status.count == (size_t)rows && update.status.scanned == (size_t)rows && !update.status.error);
  explorer_snapshot_destroy(update.sources);
  free(update.detail);

  assert(!strcmp(Rtable_get_cell(gui.table, 0, COLUMN_RECORD), "1000000"));
  printf("%d rows: edited saved query found record 1000000 in %.1f ms after switching back\n", rows, (seconds() - started) * 1000);
  close_workspace(&gui, search);
}

static void wait_cell(Gui *gui, int row, int column, const char *expected) {
  double deadline = seconds() + 5;
  while (strcmp(Rtable_get_cell(gui->table, row, column), expected)) {
    frame(gui);
    if (seconds() >= deadline) {
      fprintf(stderr, "row %d col %d expected %s got %s\n", row, column, expected, Rtable_get_cell(gui->table, row, column));
      abort();
    }
  }
}

static void open_mapping(Gui *gui) {
  Rwidget_focus(gui->gear);
  key(gui, R_KEY_ENTER, 0);
  for (int i = 0; i < 4; i++) key(gui, R_KEY_DOWN, 0);
  key(gui, R_KEY_ENTER, 0);
  frame(gui);
  assert(Rwindow_has_dialog(gui->window));
}

static void test_mapping(void) {
  char config[] = "/tmp/gui-mapping-config-XXXXXX", path[] = "/tmp/gui-mapping-log-XXXXXX";
  assert(mkdtemp(config) && !setenv("XDG_CONFIG_HOME", config, 1));
  assert(close(mkstemp(path)) == 0);
  append(path, "{\"applevel\":\"NOTICE\",\"message\":\"hello\",\"request\":{\"id\":42}}\nINFO fallback\n");
  char long_message[701], long_record[800];
  memset(long_message, 'a', 700);
  memcpy(long_message + 600, "tail", 4);
  long_message[700] = 0;
  snprintf(long_record, sizeof(long_record), "{\"message\":\"%s\"}\n", long_message);
  append(path, long_record);

  Search *search;
  assert(search_open(&search, path, "", true) == SOURCE_OPENED);
  Gui gui = { 0 };
  open_workspace(&gui, search);
  workspace_present_sources(&gui, 1, path);
  await_count(&gui, 3);

  open_mapping(&gui);
  Rtext_input_set_text(gui.mapping_inputs[0], "  applevel \t");
  Rtext_input_set_text(gui.mapping_inputs[1], "message");
  Rtext_input_set_text(gui.mapping_inputs[2], "request.id");
  Rtext_input_set_text(gui.mapping_inputs[3], "   ");
  Rwidget_focus(gui.mapping_inputs[3]);
  key(&gui, R_KEY_TAB, 0);
  key(&gui, R_KEY_TAB, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(!Rwindow_has_dialog(gui.window));
  assert(Rtable_get_column_count(gui.table) == 4);
  wait_cell(&gui, 0, 1, "NOTICE");
  wait_cell(&gui, 0, 2, "42");
  wait_cell(&gui, 0, 3, "hello");
  wait_cell(&gui, 1, 1, "info");
  wait_cell(&gui, 1, 2, "");
  wait_cell(&gui, 1, 3, "INFO fallback");
  wait_cell(&gui, 2, 3, long_message);

  viewport_pan(gui.view, 600);
  wait_cell(&gui, 2, 3, long_message + 600);
  viewport_pan(gui.view, 0);
  wait_cell(&gui, 0, 3, "hello");
  assert(!strcmp(Rtable_get_cell(gui.table, 0, 0), "1"));

  Rtable_set_selected(gui.table, 0);
  Rwidget_focus(gui.table);
  Rid editor = open_inspector(&gui);
  assert(strstr(Rtext_editor_get_text(editor), "applevel"));
  assert(strstr(Rtext_editor_get_text(editor), "request"));
  key(&gui, R_KEY_ESCAPE, 0);

  FieldMapping loaded;
  field_mapping_load(&loaded);
  assert(!strcmp(loaded.paths[0], "applevel") && !strcmp(loaded.paths[2], "request.id") && !*loaded.paths[3]);

  open_mapping(&gui);
  for (size_t i = 0; i < FIELD_MAPPING_COUNT; i++) Rtext_input_set_text(gui.mapping_inputs[i], "");
  Rwidget_focus(gui.mapping_inputs[3]);
  key(&gui, R_KEY_TAB, 0);
  key(&gui, R_KEY_TAB, 0);
  key(&gui, R_KEY_ENTER, 0);
  assert(Rtable_get_column_count(gui.table) == 3);
  wait_cell(&gui, 0, 2, "{\"applevel\":\"NOTICE\",\"message\":\"hello\",\"request\":{\"id\":42}}");
  field_mapping_load(&loaded);
  for (size_t i = 0; i < FIELD_MAPPING_COUNT; i++) assert(!*loaded.paths[i]);

  close_workspace(&gui, search);
  assert(!unlink(path));
  char config_file[sizeof(config) + 32], config_dir[sizeof(config) + 16];
  snprintf(config_file, sizeof(config_file), "%s/log-viewer/field-mapping", config);
  snprintf(config_dir, sizeof(config_dir), "%s/log-viewer", config);
  assert(!unlink(config_file) && !rmdir(config_dir) && !rmdir(config));
}

int main(int argc, char **argv) {
  RInitDesc desc = { .backend = R_BACKEND_NULL, .headless = R_TRUE, .worker_threads = -1 };
  assert(Rinit_ex(&desc));
  if (argc == 1) {
    test_mapping();
    assert(Rinit_ex(&desc));
    test_interaction();
    assert(Rinit_ex(&desc));
    test_saved_query_writers();
    run_saved_query_test();
  } else if (argc == 4 && !strcmp(argv[1], "--benchmark") && atoi(argv[3]) > 1234) benchmark(argv[2], atoi(argv[3]));
  else if (argc == 4 && !strcmp(argv[1], "--benchmark-saved") && atoi(argv[3]) == 1000000) benchmark_saved(argv[2], atoi(argv[3]));
  else return 2;
  return 0;
}
