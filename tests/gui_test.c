#ifdef NDEBUG
#undef NDEBUG
#endif
#include "workspace.h"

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

static void check_tab_overflow(Gui *gui) {
  Rid view = Rwidget_find(gui->window, "filter-tabs");
  assert(view != R_INVALID_ID);
  Rid scroll = Rwidget_get_parent(view);
  int old_count = Rtab_view_get_tab_count(view);

  for (int i = 0; i < 12; i++) {
    Rwidget_focus(gui->table);
    key(gui, R_KEY_T, 0);
  }
  int last = old_count + 11;
  assert(Rtab_view_get_active(view) == last);

  float offset, x, width, viewport;
  Rscroll_box_get_offset(scroll, &offset, nullptr);
  Rwidget_get_rect(scroll, nullptr, nullptr, &viewport, nullptr);
  Rtab_view_get_tab_bounds(view, last, &x, &width);
  assert(offset > 0 && x >= offset && x + width <= offset + viewport + 1);

  Rwidget_focus(gui->table);
  key(gui, R_KEY_RIGHT, R_MOD_SHIFT);
  Rscroll_box_get_offset(scroll, &offset, nullptr);
  assert(Rtab_view_get_active(view) == 0 && offset <= 4);
  key(gui, R_KEY_LEFT, R_MOD_SHIFT);
  assert(Rtab_view_get_active(view) == last);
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
  search_close(search);
}

static void test_interaction(void) {
  log_style_apply();
  char first[] = "/tmp/gui-log-a-XXXXXX", second[] = "/tmp/gui-log-b-XXXXXX";
  assert(close(mkstemp(first)) == 0 && close(mkstemp(second)) == 0);
  append(first, "{\"level\":\"error\",\"message\":\"needle needle\"}\nINFO heartbeat\n");
  append(second, "[WARN] retry\nDEBUG heartbeat\n");

  const char *paths[] = { first, second };
  Search *search;
  assert(search_open_paths(&search, paths, 2, "", true) == SOURCE_OPENED);
  Gui gui = { 0 };
  open_workspace(&gui, search);
  await_count(&gui, 4);

  double paint_deadline = seconds() + 3;
  const char *json = Rtable_get_cell(gui.table, 0, COLUMN_MESSAGE);
  while (*json != '{') {
    frame(&gui);
    assert(seconds() < paint_deadline);
    json = Rtable_get_cell(gui.table, 0, COLUMN_MESSAGE);
  }
  assert(gui.cell_style.available && gui.cell_style.json && gui.cell_style.level == LOG_LEVEL_ERROR);
  uint32_t key_color = 0, value_color = 0;
  assert(log_style_span(gui.cell_style, true, json + 1, (int)strlen(json + 1), &key_color) == 7);
  assert(log_style_span(gui.cell_style, true, json + 9, (int)strlen(json + 9), &value_color) == 7);
  assert(key_color != value_color);

  const char *warning = Rtable_get_cell(gui.table, 2, COLUMN_MESSAGE);
  assert(!strcmp(warning, "[WARN] retry"));
  assert(gui.cell_style.available && !gui.cell_style.json && gui.cell_style.level == LOG_LEVEL_WARN);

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
  float key_r, key_g, key_b;
  Rtheme_get_token_color(R_TOKEN_ATTRIBUTE, &key_r, &key_g, &key_b, nullptr);
  uint32_t preview_key = ((uint32_t)(key_r * 255 + 0.5f) << 16) | ((uint32_t)(key_g * 255 + 0.5f) << 8) | (uint32_t)(key_b * 255 + 0.5f);
  assert(preview_key == key_color);
  key(&gui, R_KEY_SLASH, 0);
  Rwindow_inject_text(gui.window, "needle");
  key(&gui, R_KEY_ENTER, 0);
  assert(Rtext_editor_get_selection(editor, nullptr, nullptr, nullptr, nullptr));
  key(&gui, R_KEY_Y, 0);
  assert(!strcmp(Rclipboard_get_text(), "{\"level\":\"error\",\"message\":\"needle needle\"}"));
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

  Rwidget_focus(gui.pause);
  key(&gui, R_KEY_SPACE, 0);
  assert(gui.paused);
  append(first, "INFO paused\n");
  double until = seconds() + 3;
  while (search_status(search).count != 6) {
    frame(&gui);
    assert(seconds() < until);
  }
  assert(gui.shown == 5);
  key(&gui, R_KEY_SPACE, 0);
  await_count(&gui, 6);
  assert(!gui.paused && Rtable_get_selected(gui.table) == 5);

  check_tab_overflow(&gui);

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
    assert(*Rtable_get_cell(gui.table, row, COLUMN_MESSAGE));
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

int main(int argc, char **argv) {
  RInitDesc desc = { .backend = R_BACKEND_NULL, .headless = R_TRUE, .worker_threads = -1 };
  assert(Rinit_ex(&desc));
  if (argc == 1) test_interaction();
  else if (argc == 4 && !strcmp(argv[1], "--benchmark") && atoi(argv[3]) > 1234) benchmark(argv[2], atoi(argv[3]));
  else return 2;
  return 0;
}
