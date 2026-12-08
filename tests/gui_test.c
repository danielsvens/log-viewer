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
  assert(Rtable_get_column_count(gui.table) == 3 && !gui.tree_visible);
  assert(Rwidget_get_visibility(gui.follow) == R_COLLAPSED);
  workspace_present_sources(&gui, 2, "2 sources");
  assert(Rwidget_get_visibility(gui.follow) == R_VISIBLE);
  assert(Rtable_get_column_count(gui.table) == 4);
  await_count(&gui, 4);

  Rwidget_focus(gui.gear);
  key(&gui, R_KEY_ENTER, 0);
  assert(gui.popup_count == 5);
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
  const char *message = Rtable_get_cell(gui.table, 0, COLUMN_MESSAGE);
  while (strcmp(message, "{\"level\":\"error\",\"message\":\"needle \\u006Eeedle\"}")) {
    frame(&gui);
    assert(seconds() < paint_deadline);
    message = Rtable_get_cell(gui.table, 0, COLUMN_MESSAGE);
  }
  assert(gui.cell_style.available && gui.cell_style.json && gui.cell_style.level == LOG_LEVEL_ERROR);

  const char *warning = Rtable_get_cell(gui.table, 2, COLUMN_MESSAGE);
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
  assert(gui.popup_count == 5);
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

int main(int argc, char **argv) {
  RInitDesc desc = { .backend = R_BACKEND_NULL, .headless = R_TRUE, .worker_threads = -1 };
  assert(Rinit_ex(&desc));
  if (argc == 1) test_interaction();
  else if (argc == 4 && !strcmp(argv[1], "--benchmark") && atoi(argv[3]) > 1234) benchmark(argv[2], atoi(argv[3]));
  else return 2;
  return 0;
}
