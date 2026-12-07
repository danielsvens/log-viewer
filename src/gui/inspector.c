#include "inspector.h"
#include "log_style.h"
#include "spacing.h"
#include "log_viewer/core/json_support.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Inspector {
  Rid panel, editor, input, status, log_table;
  Rid previous, next, copy, dismiss;
  char *record;
  size_t match;
  bool skip_slash_text;
};

static void show_status(Inspector *inspector, const char *text) {
  Rlabel_set_text(inspector->status, text);
  Rwidget_set_visibility(inspector->status, *text ? R_VISIBLE : R_COLLAPSED);
}

static const char *find_previous(const char *text, const char *query, size_t current) {
  const char *previous = nullptr;
  const char *last = nullptr;

  for (const char *p = text; (p = strcasestr(p, query)); p++) {
    size_t offset = (size_t)(p - text);

    if (offset >= current && previous) break;
    if (offset < current) previous = p;
    last = p;
  }

  return previous ? previous : last;
}

static void find_match(Inspector *inspector, bool backward) {
  const char *query = Rtext_input_get_text(inspector->input);
  if (!query || !*query) return;

  const char *text = Rtext_editor_get_text(inspector->editor);
  if (!text) return;

  const char *match;
  if (backward) {
    match = find_previous(text, query, inspector->match);
  } else {
    const char *start = inspector->match == SIZE_MAX ? text : text + inspector->match + 1;
    match = strcasestr(start, query);
    if (!match && start != text) match = strcasestr(text, query);
  }

  if (!match) {
    show_status(inspector, "No match");
    return;
  }

  int line = 0;
  const char *line_start = text;
  const char *newline;
  while ((newline = memchr(line_start, '\n', (size_t)(match - line_start)))) {
    line++;
    line_start = newline + 1;
  }

  /* Raven's editor columns are UTF-8 byte offsets. */
  int column = (int)(match - line_start);
  Rtext_editor_select(inspector->editor, line, column, line, column + (int)strlen(query));
  inspector->match = (size_t)(match - text);

  char status[48];
  snprintf(status, sizeof(status), "Line %d", line + 1);
  show_status(inspector, status);
}

static void query_changed(Rid input, const char *text, void *data) {
  (void)input;
  (void)text;
  Inspector *inspector = data;

  inspector->match = SIZE_MAX;
  Rtext_editor_set_cursor(inspector->editor, 0, 0);
  show_status(inspector, "");
}

static void query_committed(Rid input, const char *text, void *data) {
  (void)input;
  (void)text;
  Inspector *inspector = data;

  find_match(inspector, false);
  Rwidget_focus(inspector->editor);
}

static void clicked(Rid button, void *data) {
  Inspector *inspector = data;

  if (button == inspector->dismiss) {
    inspector_hide(inspector);
  } else if (button == inspector->copy) {
    Rclipboard_set_text(inspector->record ? inspector->record : "");
  } else {
    find_match(inspector, button == inspector->previous);
  }
}

Inspector *inspector_create(Rid parent, Rid log_table) {
  if (!Rwidget_is_valid(parent) || Rwidget_get_type(parent) != R_WIDGET_VBOX) return nullptr;
  Inspector *inspector = calloc(1, sizeof(*inspector));

  if (!inspector) return nullptr;

  inspector->log_table = log_table;
  inspector->panel = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_VBOX));
  if (inspector->panel == R_INVALID_ID) {
    free(inspector);
    return nullptr;
  }

  Rid bar = Rwidget_add_child(inspector->panel, Rwidget_create(R_WIDGET_HBOX));
  if (bar == R_INVALID_ID) {
    inspector_destroy(inspector);
    return nullptr;
  }

  inspector->input = Rwidget_add_child(bar, Rwidget_create(R_WIDGET_TEXT_INPUT));
  inspector->previous = Rwidget_add_child(bar, Rbutton_create("Previous"));
  inspector->next = Rwidget_add_child(bar, Rbutton_create("Next"));
  inspector->copy = Rwidget_add_child(bar, Rbutton_create("Copy record"));
  inspector->dismiss = Rwidget_add_child(bar, Rbutton_create("Dismiss"));

  inspector->editor = Rwidget_add_child(inspector->panel, Rtext_editor_create(nullptr));
  inspector->status = Rwidget_add_child(inspector->panel, Rlabel_create(""));

  if (inspector->input == R_INVALID_ID || inspector->previous == R_INVALID_ID || inspector->next == R_INVALID_ID || inspector->copy == R_INVALID_ID ||
      inspector->dismiss == R_INVALID_ID || inspector->status == R_INVALID_ID || inspector->editor == R_INVALID_ID) {
    inspector_destroy(inspector);
    return nullptr;
  }

  Rslot_set_fill(inspector->panel, 1.0f);
  Rslot_set_padding(inspector->panel, 0, GUI_SPACE_SECTION, 0, 0);
  Rslot_set_fill(inspector->editor, 1.0f);
  Rslot_set_fill(inspector->input, 1.0f);
  Rpanel_set_spacing(inspector->panel, GUI_SPACE_CONTROL);
  Rpanel_set_spacing(bar, GUI_SPACE_CONTROL);
  Rslot_set_padding(inspector->copy, GUI_SPACE_SMALL, 0, 0, 0);
  Rbutton_set_style(inspector->dismiss, R_BUTTON_FLAT);
  Rtext_editor_set_read_only(inspector->editor, R_TRUE);
  Rtext_editor_set_font(inspector->editor, Rfont_get_monospace(), 0);

  Rtext_input_set_placeholder(inspector->input, "Find in record");
  Rtext_input_set_changed_callback(inspector->input, query_changed, inspector);
  Rtext_input_set_committed_callback(inspector->input, query_committed, inspector);

  Rbutton_set_clicked_callback(inspector->previous, clicked, inspector);
  Rbutton_set_clicked_callback(inspector->next, clicked, inspector);
  Rbutton_set_clicked_callback(inspector->copy, clicked, inspector);
  Rbutton_set_clicked_callback(inspector->dismiss, clicked, inspector);
  inspector_hide(inspector);

  return inspector;
}

void inspector_show(Inspector *inspector, const char *record) {
  if (!inspector) return;
  char *copy = strdup(record ? record : "");

  free(inspector->record);
  inspector->record = copy;
  inspector->match = SIZE_MAX;

  char *formatted = copy ? json_pretty_print(copy) : nullptr;
  Rtext_editor_set_language(inspector->editor, formatted ? "JSON" : nullptr);
  Rwidget_clear_color(inspector->editor, R_COLOR_TEXT);

  if (copy && !formatted) {
    JsonWorkspace json = { 0 };
    LogLevel level;
    if (log_level_detect(copy, strlen(copy), &json, &level) && (level == LOG_LEVEL_ERROR || level == LOG_LEVEL_WARN))
      log_style_severity_text(inspector->editor, level);
    json_workspace_destroy(&json);
  }

  Rtext_editor_set_text(inspector->editor, formatted ? formatted : copy);
  free(formatted);

  Rtext_input_set_text(inspector->input, "");
  show_status(inspector, copy ? "" : "Unable to load record");
  inspector->skip_slash_text = false;
  Rwidget_set_visibility(inspector->panel, R_VISIBLE);
  Rwidget_focus(inspector->editor);
}

bool inspector_handle_key(Inspector *inspector, Rid focused, const REvent *event) {
  if (!inspector || !event || Rwidget_get_visibility(inspector->panel) != R_VISIBLE) return false;
  if (event->type != R_EVENT_KEY_DOWN && event->type != R_EVENT_TEXT) return false;

  Rid owner = focused;
  while (owner != inspector->panel) {
    if (!Rwidget_is_valid(owner) || Rwidget_get_visibility(owner) != R_VISIBLE) return false;
    owner = Rwidget_get_parent(owner);
  }

  /* Raven delivers a separate text event after a printable shortcut. */
  if (event->type == R_EVENT_TEXT) {
    bool skip = inspector->skip_slash_text && focused == inspector->input && event->codepoint == '/';
    inspector->skip_slash_text = false;
    return skip;
  }

  inspector->skip_slash_text = false;
  if (event->modifiers & (R_MOD_CTRL | R_MOD_ALT | R_MOD_SUPER)) return false;

  if (event->key == R_KEY_ESCAPE) {
    inspector_hide(inspector);
    return true;
  }

  if (focused == inspector->input) {
    if (event->key != R_KEY_ENTER && event->key != R_KEY_KP_ENTER) return false;
    query_committed(focused, nullptr, inspector);
    return true;
  }

  switch (event->key) {
  case R_KEY_SLASH:
    if (event->modifiers & R_MOD_SHIFT) return false;
    Rwidget_focus(inspector->input);
    Rtext_input_select_all(inspector->input);
    inspector->skip_slash_text = true;
    return true;
  case R_KEY_ENTER:
  case R_KEY_KP_ENTER:
    if (focused != inspector->editor) return false;
    find_match(inspector, false);
    return true;
  case R_KEY_N:
    find_match(inspector, event->modifiers & R_MOD_SHIFT);
    return true;
  case R_KEY_Y:
    clicked(inspector->copy, inspector);
    return true;
  case R_KEY_Q:
    inspector_hide(inspector);
    return true;
  default:
    return false;
  }
}

void inspector_hide(Inspector *inspector) {
  if (!inspector) return;
  Rid window = Rwidget_get_window(inspector->panel);
  Rid before = Rwindow_get_focused_widget(window);
  Rwidget_set_visibility(inspector->panel, R_COLLAPSED);
  if (before != R_INVALID_ID && Rwindow_get_focused_widget(window) == R_INVALID_ID) Rwidget_focus(inspector->log_table);
}

void inspector_destroy(Inspector *inspector) {
  if (!inspector) return;

  if (Rwidget_is_valid(inspector->panel)) Rwidget_destroy(inspector->panel);
  free(inspector->record);
  free(inspector);
}
