#include "workspace.h"
#include "spacing.h"

#include <limits.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *const level_names[] = { "Error", "Warn", "Info", "Debug", "Unclassified", "All levels" };

static Rid button(Rid parent, const char *label, RButtonClickedCallback callback, Gui *gui) {
  Rid widget = Rwidget_add_child(parent, Rbutton_create(label));
  Rbutton_set_clicked_callback(widget, callback, gui);
  Rwidget_set_size(widget, -1, GUI_CONTROL_HEIGHT);
  return widget;
}

static void paint_gear(Rid widget, RPainter *painter, float width, float height, void *context) {
  (void)context;
  static const float points[][2] = {
    { 0, -1 }, { .707f, -.707f }, { 1, 0 }, { .707f, .707f }, { 0, 1 }, { -.707f, .707f }, { -1, 0 }, { -.707f, -.707f },
  };
  float x = width / 2, y = height / 2;
  float r, g, b, a;
  Rwidget_get_color(widget, R_COLOR_TEXT, &r, &g, &b, &a);
  for (size_t i = 0; i < 8; i++) {
    size_t next = (i + 1) % 8;
    float dx = points[i][0], dy = points[i][1];
    Rdraw_line(painter, x + dx * 4.5f, y + dy * 4.5f, x + points[next][0] * 4.5f, y + points[next][1] * 4.5f, 1.8f, r, g, b, a);
    Rdraw_line(painter, x + dx * 4.5f, y + dy * 4.5f, x + dx * 6.7f, y + dy * 6.7f, 2.2f, r, g, b, a);
  }
}

static void paint_chevron(Rid widget, RPainter *painter, float width, float height, void *context) {
  (void)context;
  float x = width / 2, y = height / 2;
  float r, g, b, a;
  Rwidget_get_color(widget, R_COLOR_TEXT, &r, &g, &b, &a);
  Rdraw_line(painter, x - 3, y - 1.5f, x, y + 1.5f, 1, r, g, b, a);
  Rdraw_line(painter, x, y + 1.5f, x + 3, y - 1.5f, 1, r, g, b, a);
}

static LogColumn log_column(const Gui *gui, int column) {
  if (column == 0) return COLUMN_RECORD;
  if (column == 1) return COLUMN_LEVEL;
  int next = 2;
  if (gui->show_source && column == next++) return COLUMN_SOURCE;
  if (*gui->mapping.paths[2] && column == next++) return COLUMN_DATA1;
  if (*gui->mapping.paths[3] && column == next++) return COLUMN_DATA2;
  return COLUMN_MESSAGE;
}

static const char *cell(Rid table, int row, int column, void *context) {
  (void)table;
  Gui *gui = context;
  LogColumn field = log_column(gui, column);
  if (field == COLUMN_MESSAGE && row >= 0 && row < gui->first_painted) gui->first_painted = row;
  return row < 0 ? "" : viewport_cell(gui->view, (size_t)row, field, &gui->cell_style);
}

static int cell_span(Rid table, int row, int column, const char *text, int length, uint32_t *rgb, void *context) {
  (void)table;
  (void)row;
  const Gui *gui = context;
  LogColumn field = log_column(gui, column);
  if (field != COLUMN_LEVEL && field != COLUMN_MESSAGE) return 0;
  return log_style_span(gui->cell_style, field == COLUMN_MESSAGE, text, length, rgb);
}

void workspace_set_follow(Gui *gui, bool enabled) {
  GuiTab *tab = tabs_active(gui->tabs);
  tab->follow = enabled;
  Rlabel_set_text(gui->follow, enabled ? "Following" : "Follow off");
  if (enabled) gui->restore = true;
}

void workspace_sync_controls(Gui *gui) {
  GuiTab *tab = tabs_active(gui->tabs);
  gui->syncing = true;
  Rtext_input_set_text(gui->input, tab->draft);
  const char *caption = "Mixed levels";
  if (tab->levels == LOG_LEVELS_ALL) caption = level_names[LOG_LEVEL_COUNT];
  else if (!tab->levels) caption = "No levels";
  else
    for (int i = 0; i < LOG_LEVEL_COUNT; i++) {
      if (tab->levels == (1u << i)) caption = level_names[i];
    }
  Rlabel_set_text(gui->severity_label, caption);
  Rwidget_set_accessible_name(gui->severity, caption);
  workspace_set_follow(gui, tab->follow);
  explorer_set_scope(gui->explorer, tab->scope);
  gui->syncing = false;
}

void workspace_configure(Gui *gui) {
  GuiTab *tab = tabs_active(gui->tabs);
  gui->error[0] = 0;
  gui->restore = true;
  inspector_hide(gui->inspector);
  if (gui->paused) {
    gui->paused = false;
    viewport_pause(gui->view, false);
  }

  viewport_pan(gui->view, tab->horizontal);
  SavedQueryPlan plan;
  saved_queries_plan(gui->saved, tab, &plan);
  viewport_configure(gui->view, tab->query, tab->levels, tab->scope, &plan);
  Rtable_set_virtual_rows(gui->table, 0, cell, gui);
  gui->shown = 0;
  gui->first_painted = INT_MAX;
}

static void tab_changed(void *context) {
  Gui *gui = context;
  workspace_sync_controls(gui);
  saved_queries_refresh(gui->saved);
  workspace_configure(gui);
  gui->restore_scroll = true;
  Rwidget_focus(gui->input);
}

static void saved_changed(void *context) { workspace_configure(context); }

static void draft_changed(Rid widget, const char *text, void *context) {
  (void)widget;
  Gui *gui = context;
  GuiTab *tab = tabs_active(gui->tabs);
  char *draft = strdup(text);
  if (!draft) return;
  free(tab->draft);
  tab->draft = draft;
}

void workspace_reset_draft(Gui *gui) {
  GuiTab *tab = tabs_active(gui->tabs);
  draft_changed(gui->input, tab->query, gui);
  Rtext_input_set_text(gui->input, tab->draft);
}

static void filter(Rid widget, const char *text, void *context) {
  (void)widget;
  Gui *gui = context;
  GuiTab *tab = tabs_active(gui->tabs);
  Query query = { 0 };
  if (query_compile(&query, text)) {
    snprintf(tab->query, sizeof(tab->query), "%s", query.text);
    workspace_reset_draft(gui);
    workspace_configure(gui);
    Rwidget_focus(gui->table);
  } else {
    snprintf(gui->error, sizeof(gui->error), "%s", query.error);
  }

  query_destroy(&query);
}

void workspace_clear_filter(Rid widget, void *context) { filter(widget, "", context); }

void workspace_all_levels(Rid widget, void *context) {
  (void)widget;
  Gui *gui = context;
  tabs_active(gui->tabs)->levels = LOG_LEVELS_ALL;
  workspace_sync_controls(gui);
  workspace_configure(gui);
}

void workspace_source_action(ExplorerAction action, size_t scope, void *context) {
  Gui *gui = context;
  if (gui->syncing) return;
  GuiTab *tab = tabs_active(gui->tabs);
  if (scope != tab->scope) {
    tab->scope = scope;
    workspace_configure(gui);
  }
  if (action == EXPLORER_RECONNECT) viewport_reconnect(gui->view, scope);
}

void workspace_toggle_sidebar(Gui *gui) {
  gui->sidebar_visible = !gui->sidebar_visible;
  Rwidget_set_visibility(gui->sidebar, gui->sidebar_visible ? R_VISIBLE : R_COLLAPSED);
  Rbutton_set_text(gui->sidebar_button, gui->sidebar_visible ? "Hide sidebar" : "Show sidebar");
  if (!gui->sidebar_visible) Rwidget_focus(gui->table);
}

static void sidebar_clicked(Rid widget, void *context) {
  workspace_toggle_sidebar(context);
  Rwidget_focus(widget);
}

static void selected(Rid widget, int row, void *context) {
  (void)widget;
  Gui *gui = context;
  tabs_active(gui->tabs)->selected = row;
  gui->restore = false;
  workspace_set_follow(gui, false);
}

static void inspect(Rid widget, int row, void *context) {
  (void)widget;
  Gui *gui = context;
  if (row >= 0) viewport_inspect(gui->view, (size_t)row);
}

static void dismiss_dialog(Rid widget, void *context) {
  (void)context;
  Rdialog_close(widget, 0);
}

void workspace_help(Rid widget, void *context) {
  (void)widget;
  Gui *gui = context;
  static constexpr unsigned char text[] = {
#embed "../../resources/help.txt" suffix(, 0) if_empty(0)
  };
  Rid panel = Rwidget_create(R_WIDGET_VBOX);
  Rpanel_set_spacing(panel, GUI_SPACE_SECTION);
  Rid heading = Rwidget_add_child(panel, Rlabel_create("Keyboard shortcuts"));
  Rlabel_set_text_size(heading, 18);

  Rid editor = Rwidget_add_child(panel, Rtext_editor_create((const char *)text));
  int width, height;
  Rwindow_get_size(gui->window, &width, &height);
  Rwidget_set_size(editor, width > 700 ? 620 : width - 80, height > 560 ? 400 : height - 160);
  Rslot_set_fill(editor, 1);
  Rtext_editor_set_font(editor, Rfont_get_monospace(), 0);
  Rtext_editor_set_read_only(editor, R_TRUE);
  Rtext_editor_set_word_wrap(editor, R_TRUE);
  Rslot_set_halign(button(panel, "Close", dismiss_dialog, gui), R_HALIGN_RIGHT);
  Rdialog_open(gui->window, panel, nullptr, nullptr);
  Rwidget_focus(editor);
}

static void decide_quit(Rid widget, void *context) {
  (void)context;
  Rdialog_close(widget, R_MESSAGE_RESULT_YES);
}

static void quit_decided(Rid content, int result, void *context) {
  (void)content;
  Gui *gui = context;
  gui->confirming = false;
  gui->quit_requested = result == R_MESSAGE_RESULT_YES;
}

static int confirm_quit(Rid window, void *context) {
  Gui *gui = context;
  if (gui->confirming) return R_FALSE;
  gui->confirming = true;

  Rid panel = Rwidget_create(R_WIDGET_VBOX);
  Rwidget_set_min_size(panel, 320, 0);
  Rpanel_set_spacing(panel, GUI_SPACE_DIALOG);
  Rid heading = Rwidget_add_child(panel, Rlabel_create("Close this log session?"));
  Rlabel_set_text_size(heading, 18);

  Rid actions = Rwidget_add_child(panel, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_halign(actions, R_HALIGN_RIGHT);
  Rpanel_set_spacing(actions, GUI_SPACE_EDGE);
  Rid cancel = button(actions, "Keep viewing", dismiss_dialog, gui);
  Rid quit = button(actions, "Quit", decide_quit, gui);
  Rwidget_set_min_size(quit, 76, 0);
  log_style_severity_text(quit, LOG_LEVEL_ERROR);

  Rdialog_open(window, panel, quit_decided, gui);
  Rwidget_focus(cancel);
  return R_FALSE;
}

void workspace_move_selection(Gui *gui, int64_t destination, bool follow) {
  if (!gui->shown) return;
  int row = destination < 0 ? 0 : destination >= gui->shown ? gui->shown - 1 : (int)destination;
  workspace_set_follow(gui, follow);
  tabs_active(gui->tabs)->selected = row;
  Rtable_set_selected(gui->table, row);
  Rtable_scroll_to_row(gui->table, row);
}

static void set_columns(Gui *gui) {
  int selection = Rtable_get_selected(gui->table);
  Rtable_clear_columns(gui->table);
  Rtable_add_column(gui->table, "Record", 80);
  Rtable_add_column(gui->table, "Level", 72);
  if (gui->show_source) Rtable_add_column(gui->table, "Source", 150);
  if (*gui->mapping.paths[2]) Rtable_add_column(gui->table, gui->mapping.paths[2], 150);
  if (*gui->mapping.paths[3]) Rtable_add_column(gui->table, gui->mapping.paths[3], 150);
  int message = Rtable_add_column(gui->table, "Message", 160);
  Rtable_set_column_fill(gui->table, message, 1);
  for (int i = 0; i <= message; i++) Rtable_set_column_sortable(gui->table, i, R_FALSE);
  Rtable_set_virtual_rows(gui->table, gui->shown, cell, gui);
  if (selection >= 0) {
    Rtable_set_selected(gui->table, selection);
    Rtable_scroll_to_row(gui->table, selection);
  }
}

void workspace_present_sources(Gui *gui, size_t count, const char *name) {
  gui->input_count = count;
  gui->show_source = count > 1;
  Rlabel_set_text(gui->source_label, name);
  Rwidget_set_tooltip(gui->source_label, name);
  Rwidget_set_visibility(gui->source_label, count ? R_VISIBLE : R_COLLAPSED);
  Rwidget_set_visibility(gui->empty, count ? R_COLLAPSED : R_VISIBLE);
  Rwidget_set_visibility(gui->follow, count ? R_VISIBLE : R_COLLAPSED);
  set_columns(gui);
}

static void mapping_cancel(Rid widget, void *context) {
  (void)context;
  Rdialog_close(widget, 0);
}

static void mapping_save(Rid widget, void *context) {
  Gui *gui = context;
  FieldMapping mapping = { 0 };

  for (size_t i = 0; i < FIELD_MAPPING_COUNT; i++) {
    const char *text = Rtext_input_get_text(gui->mapping_inputs[i]);
    while (*text == ' ' || *text == '\t') text++;

    size_t length = strlen(text);
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t')) length--;

    if (length >= FIELD_PATH_SIZE || memchr(text, '\r', length) || memchr(text, '\n', length)) {
      Rlabel_set_text(gui->mapping_error, "Field paths must be shorter than 128 bytes and fit on one line.");
      Rwidget_set_visibility(gui->mapping_error, R_VISIBLE);
      return;
    }

    memcpy(mapping.paths[i], text, length);
  }

  if (!field_mapping_save(&mapping)) {
    char error[256];
    snprintf(error, sizeof(error), "Unable to save mapping: %s", strerror(errno));
    Rlabel_set_text(gui->mapping_error, error);
    Rwidget_set_visibility(gui->mapping_error, R_VISIBLE);
    return;
  }

  gui->mapping = mapping;
  viewport_set_mapping(gui->view, &mapping);
  set_columns(gui);
  Rdialog_close(widget, 1);
}

static void mapping_dialog(Gui *gui) {
  static const char *labels[] = { "Level field", "Message field", "Additional field 1", "Additional field 2" };
  Rid panel = Rwidget_create(R_WIDGET_VBOX);
  Rwidget_set_size(panel, 430, -1);
  Rpanel_set_spacing(panel, GUI_SPACE_CONTROL);

  Rid title = Rwidget_add_child(panel, Rlabel_create("Field to column mapping"));
  Rlabel_set_text_size(title, 18);
  Rwidget_add_child(panel, Rlabel_create("JSON paths; leave blank to use the default. Missing fields use the default."));

  for (size_t i = 0; i < FIELD_MAPPING_COUNT; i++) {
    Rwidget_add_child(panel, Rlabel_create(labels[i]));
    gui->mapping_inputs[i] = Rwidget_add_child(panel, Rwidget_create(R_WIDGET_TEXT_INPUT));
    Rwidget_set_accessible_name(gui->mapping_inputs[i], labels[i]);
    Rtext_input_set_text(gui->mapping_inputs[i], gui->mapping.paths[i]);
    Rtext_input_set_placeholder(gui->mapping_inputs[i], i == 0 ? "e.g. applevel" : "e.g. request.id");
  }

  gui->mapping_error = Rwidget_add_child(panel, Rlabel_create(""));
  Rlabel_set_wrap(gui->mapping_error, R_TRUE);
  Rwidget_set_visibility(gui->mapping_error, R_COLLAPSED);

  Rid actions = Rwidget_add_child(panel, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_halign(actions, R_HALIGN_RIGHT);
  Rpanel_set_spacing(actions, GUI_SPACE_CONTROL);
  button(actions, "Cancel", mapping_cancel, gui);
  button(actions, "Save", mapping_save, gui);

  Rdialog_open(gui->window, panel, nullptr, nullptr);
  Rwidget_focus(gui->mapping_inputs[0]);
}

typedef enum { SELECT_SOURCES, TOGGLE_SIDEBAR, TOGGLE_COLUMN, TOGGLE_PAUSE, MAP_FIELDS, SHOW_HELP, SETTINGS_COUNT } SettingsItem;

static void popup_closed(Rid content, int result, void *context) {
  Gui *gui = context;
  Rid anchor = gui->popup_anchor;
  gui->popup = R_INVALID_ID;
  gui->popup_count = 0;
  Rwidget_destroy(content);
  if (Rwidget_is_valid(anchor)) Rwidget_focus(anchor);
  if (!result) return;

  int item = result - 1;
  switch ((SettingsItem)item) {
  case SELECT_SOURCES:
    gui->select_sources = true;
    break;
  case TOGGLE_SIDEBAR:
    workspace_toggle_sidebar(gui);
    break;
  case TOGGLE_COLUMN:
    gui->show_source = !gui->show_source;
    set_columns(gui);
    break;
  case TOGGLE_PAUSE:
    gui->paused = !gui->paused;
    viewport_pause(gui->view, gui->paused);
    break;
  case MAP_FIELDS:
    gui->open_mapping = true;
    break;
  case SHOW_HELP:
    workspace_help(0, gui);
    break;
  case SETTINGS_COUNT:
    break;
  }
}

static void update_level_rows(Gui *gui) {
  LogLevelMask mask = tabs_active(gui->tabs)->levels;
  for (int i = 0; i <= LOG_LEVEL_COUNT; i++) {
    bool checked = i == LOG_LEVEL_COUNT ? mask == LOG_LEVELS_ALL : (mask >> i) & 1;
    char caption[64];
    snprintf(caption, sizeof(caption), "[%c]  %s", checked ? 'x' : ' ', level_names[i]);
    Rbutton_set_text(gui->popup_items[i], caption);
  }
}

static void popup_item_clicked(Rid widget, void *context) {
  Gui *gui = context;
  for (int i = 0; i < gui->popup_count; i++) {
    if (gui->popup_items[i] != widget) continue;
    if (gui->popup_anchor == gui->severity) {
      GuiTab *tab = tabs_active(gui->tabs);
      if (i == LOG_LEVEL_COUNT) tab->levels = LOG_LEVELS_ALL;
      else tab->levels ^= 1u << i;
      workspace_sync_controls(gui);
      workspace_configure(gui);
      update_level_rows(gui);
    } else Rpopup_close(widget, i + 1);
    return;
  }
}

static void open_popup(Rid anchor, void *context) {
  Gui *gui = context;
  if (gui->popup_count) {
    Rpopup_close(gui->popup, 0);
    return;
  }

  if (gui->choosing_sources) return;
  gui->popup_anchor = anchor;
  gui->popup = Rwidget_create(R_WIDGET_BORDER);
  bool gear = anchor == gui->gear;
  float width = gear ? GUI_SETTINGS_WIDTH : GUI_SEVERITY_WIDTH + 56;
  Rwidget_set_size(gui->popup, width, -1);
  Rborder_set_padding(gui->popup, GUI_SPACE_CONTROL, GUI_SPACE_CONTROL, GUI_SPACE_CONTROL, GUI_SPACE_CONTROL);
  float r, g, b, a;
  Rwidget_get_color(anchor, R_COLOR_POPUP, &r, &g, &b, &a);
  Rborder_set_background(gui->popup, r, g, b, a);
  Rwidget_get_color(anchor, R_COLOR_POPUP_BORDER, &r, &g, &b, &a);
  Rborder_set_outline(gui->popup, 1, r, g, b, a);
  Rid rows = Rwidget_add_child(gui->popup, Rwidget_create(R_WIDGET_VBOX));
  const char *settings[] = {
    "Select sources…",
    gui->sidebar_visible ? "Hide sidebar (s)" : "Show sidebar (s)",
    gui->show_source ? "Hide Source column" : "Show Source column",
    gui->paused ? "Resume updates" : "Pause updates",
    "Field to column mapping…",
    "Keyboard shortcuts (F1)",
  };
  gui->popup_count = gear ? SETTINGS_COUNT : LOG_LEVEL_COUNT + 1;
  for (int i = 0; i < gui->popup_count; i++) {
    gui->popup_items[i] = button(rows, gear ? settings[i] : "", popup_item_clicked, gui);
    Rbutton_set_style(gui->popup_items[i], R_BUTTON_FLAT);
    Rslot_set_halign(Rwidget_get_child(gui->popup_items[i], 0), R_HALIGN_LEFT);
    if (!gear && i < LOG_LEVEL_COUNT) log_style_severity_text(gui->popup_items[i], (LogLevel)i);
  }

  if (!gear) update_level_rows(gui);

  float x, y, w, h;
  Rwidget_get_rect(anchor, &x, &y, &w, &h);
  Rpopup_open(gui->window, gui->popup, x + w - width, y + h + GUI_SPACE_CONTROL, popup_closed, gui);
  Rwidget_focus(gui->popup_items[0]);
}

void workspace_open_settings(Gui *gui) { open_popup(gui->gear, gui); }

bool workspace_popup_key(Gui *gui, RKey key, bool shift) {
  if (!gui->popup_count) return false;
  Rid focused = Rwindow_get_focused_widget(gui->window);
  int index = 0;
  for (int i = 0; i < gui->popup_count; i++) {
    if (gui->popup_items[i] == focused) index = i;
  }

  switch (key) {
  case R_KEY_ESCAPE:
    Rpopup_close(gui->popup, 0);
    return true;
  case R_KEY_ENTER:
  case R_KEY_KP_ENTER:
    popup_item_clicked(gui->popup_items[index], gui);
    return true;
  case R_KEY_UP:
  case R_KEY_DOWN:
  case R_KEY_TAB: {
    int delta = key == R_KEY_UP || (key == R_KEY_TAB && shift) ? -1 : 1;
    int next = (index + gui->popup_count + delta) % gui->popup_count;
    Rwidget_focus(gui->popup_items[next]);
    return true;
  }
  default:
    return key != R_KEY_SPACE;
  }
}

bool workspace_build(Gui *gui, const GuiTab *initial) {
  /* A distant log jump should paint its destination immediately. */
  Raccessibility_set_reduce_motion(R_TRUE);
  field_mapping_load(&gui->mapping);
  viewport_set_mapping(gui->view, &gui->mapping);
  gui->window = Rwindow_create("Log viewer", 1280, 820, R_WINDOW_DEFAULT);
  if (gui->window == R_INVALID_ID) return false;
  Rwindow_set_min_size(gui->window, 720, 480);
  Rid root = Rwidget_create(R_WIDGET_VBOX);
  Rwindow_set_content(gui->window, root);

  Rid top = Rwidget_add_child(root, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_padding(top, GUI_SPACE_EDGE, GUI_SPACE_EDGE, GUI_SPACE_EDGE, GUI_SPACE_CONTROL);
  Rpanel_set_spacing(top, GUI_SPACE_CONTROL);
  Rid tab_container = Rwidget_add_child(top, Rwidget_create(R_WIDGET_VBOX));
  Rslot_set_fill(tab_container, 1);
  gui->tabs = tabs_create(tab_container, initial, tab_changed, gui);
  gui->source_label = Rwidget_add_child(top, Rlabel_create(""));
  Rslot_set_valign(gui->source_label, R_VALIGN_CENTER);
  Rwidget_set_max_size(gui->source_label, 192, GUI_CONTROL_HEIGHT);
  gui->gear = button(top, nullptr, open_popup, gui);
  Rwidget_set_size(gui->gear, GUI_CONTROL_HEIGHT, GUI_CONTROL_HEIGHT);
  Rwidget_set_tooltip(gui->gear, "Workspace settings (F10)");
  Rwidget_set_accessible_name(gui->gear, "Workspace settings");
  Rid icon = Rwidget_add_child(gui->gear, Rwidget_create(R_WIDGET_CUSTOM));
  Rwidget_set_hit_testable(icon, R_FALSE);
  Rcustom_set_paint_callback(icon, paint_gear, nullptr);

  Rid toolbar = Rwidget_add_child(root, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_padding(toolbar, GUI_SPACE_EDGE, 0, GUI_SPACE_EDGE, GUI_SPACE_CONTROL);
  Rpanel_set_spacing(toolbar, GUI_SPACE_CONTROL);
  gui->input = Rwidget_add_child(toolbar, Rwidget_create(R_WIDGET_TEXT_INPUT));
  Rslot_set_fill(gui->input, 1);
  Rwidget_set_size(gui->input, -1, GUI_CONTROL_HEIGHT);
  Rtext_input_set_placeholder(gui->input, "Filter logs · Enter to apply");
  Rtext_input_set_committed_callback(gui->input, filter, gui);
  Rtext_input_set_changed_callback(gui->input, draft_changed, gui);
  gui->severity = button(toolbar, nullptr, open_popup, gui);
  Rwidget_set_size(gui->severity, GUI_SEVERITY_WIDTH, GUI_CONTROL_HEIGHT);
  Rwidget_set_tooltip(gui->severity, "Filter by severity");
  Rid severity_content = Rwidget_add_child(gui->severity, Rwidget_create(R_WIDGET_HBOX));
  Rwidget_set_hit_testable(severity_content, R_FALSE);
  gui->severity_label = Rwidget_add_child(severity_content, Rlabel_create(""));
  Rslot_set_fill(gui->severity_label, 1);
  Rslot_set_valign(gui->severity_label, R_VALIGN_CENTER);
  Rlabel_set_text_align(gui->severity_label, R_TEXT_ALIGN_CENTER);
  Rid chevron = Rwidget_add_child(severity_content, Rwidget_create(R_WIDGET_CUSTOM));
  Rwidget_set_size(chevron, 8, 8);
  Rslot_set_valign(chevron, R_VALIGN_CENTER);
  Rwidget_set_hit_testable(chevron, R_FALSE);
  Rcustom_set_paint_callback(chevron, paint_chevron, nullptr);

  gui->sidebar_button = button(toolbar, "Hide sidebar", sidebar_clicked, gui);
  gui->sidebar_visible = true;
  Rid chips = Rwidget_add_child(root, Rwidget_create(R_WIDGET_VBOX));
  Rid workspace = Rwidget_add_child(root, Rwidget_create(R_WIDGET_SPLITTER));
  Rsplitter_set_orientation(workspace, R_HORIZONTAL);
  Rsplitter_set_min_pane_size(workspace, 208);
  Rwidget_set_color(workspace, R_COLOR_SEPARATOR, 0, 0, 0, 0);
  Rwidget_set_focusable(workspace, R_TRUE);
  Rwidget_set_accessible_name(workspace, "Resize sidebar and log view");
  Rslot_set_fill(workspace, 1);
  Rslot_set_padding(workspace, GUI_SPACE_EDGE, 0, GUI_SPACE_EDGE, 0);
  gui->sidebar = Rwidget_add_child(workspace, Rwidget_create(R_WIDGET_SPLITTER));
  Rsplitter_set_orientation(gui->sidebar, R_VERTICAL);
  Rsplitter_set_min_pane_size(gui->sidebar, 64);
  Rslot_set_fill(gui->sidebar, 0.22f);
  Rwidget_set_focusable(gui->sidebar, R_TRUE);
  Rwidget_set_accessible_name(gui->sidebar, "Resize Sources and Saved Queries");
  gui->explorer = explorer_create(gui->sidebar, workspace_source_action, gui);
  if (!gui->tabs || !gui->explorer) return false;
  gui->saved = saved_queries_create(gui->window, gui->sidebar, chips, gui->input, gui->tabs, saved_changed, gui);
  if (!gui->saved) return false;
  Rid editor = Rwidget_add_child(workspace, Rwidget_create(R_WIDGET_VBOX));
  Rslot_set_fill(editor, 0.78f);

  Rid records = Rwidget_add_child(editor, Rwidget_create(R_WIDGET_OVERLAY));
  Rslot_set_fill(records, 1);
  gui->table = Rwidget_add_child(records, Rwidget_create(R_WIDGET_TABLE));
  Rwidget_set_font(gui->table, Rfont_get_monospace());
  Rwidget_set_metric(gui->table, R_METRIC_ROW_HEIGHT, GUI_LOG_ROW_HEIGHT);
  Rwidget_set_metric(gui->table, R_METRIC_CONTROL_HEIGHT, GUI_LOG_ROW_HEIGHT);
  Rtable_set_virtual_rows(gui->table, 0, cell, gui);
  Rtable_set_striped(gui->table, R_TRUE);
  Rtable_set_cell_span_callback(gui->table, cell_span, gui);
  Rtable_set_activated_callback(gui->table, inspect, gui);
  Rtable_set_selection_changed_callback(gui->table, selected, gui);

  gui->empty = Rwidget_add_child(records, Rwidget_create(R_WIDGET_VBOX));
  Rslot_set_halign(gui->empty, R_HALIGN_CENTER);
  Rslot_set_valign(gui->empty, R_VALIGN_CENTER);
  Rwidget_set_hit_testable(gui->empty, R_FALSE);
  Rpanel_set_spacing(gui->empty, GUI_SPACE_CONTROL);
  Rid heading = Rwidget_add_child(gui->empty, Rlabel_create("No sources open"));
  Rlabel_set_text_size(heading, 18);
  Rslot_set_halign(heading, R_HALIGN_CENTER);
  Rwidget_set_hit_testable(heading, R_FALSE);
  Rid hint = Rwidget_add_child(gui->empty, Rlabel_create("Choose Select sources… from the gear menu."));
  Rwidget_set_hit_testable(hint, R_FALSE);

  gui->inspector = inspector_create(editor, gui->table);
  Rid footer = Rwidget_add_child(root, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_padding(footer, GUI_SPACE_EDGE, GUI_SPACE_CONTROL, GUI_SPACE_EDGE, GUI_SPACE_EDGE);
  Rpanel_set_spacing(footer, GUI_SPACE_CONTROL);
  gui->status_label = Rwidget_add_child(footer, Rlabel_create(""));
  Rslot_set_valign(gui->status_label, R_VALIGN_CENTER);
  gui->follow = Rwidget_add_child(footer, Rlabel_create(""));
  Rslot_set_valign(gui->follow, R_VALIGN_CENTER);
  workspace_present_sources(gui, 0, "");
  if (!gui->tabs || !gui->inspector || !gui->explorer) return false;

  workspace_sync_controls(gui);
  Rwindow_set_event_hook(gui->window, workspace_key_event, gui);
  Rwindow_set_close_callback(gui->window, confirm_quit, gui);
  Rwidget_focus(gui->table);
  gui->restore = true;
  gui->first_painted = INT_MAX;
  return true;
}

void workspace_refresh(Gui *gui) {
  if (gui->open_mapping) {
    gui->open_mapping = false;
    mapping_dialog(gui);
  }

  /* Native input dispatch may still need the window after a quit keystroke. */
  if (gui->quit_requested) {
    Rwindow_set_close_callback(gui->window, nullptr, nullptr);
    Rwindow_close(gui->window);
    return;
  }
  saved_queries_update(gui->saved);
  GuiTab *tab = tabs_active(gui->tabs);
  if (!gui->restore && gui->first_painted != INT_MAX) tab->top = gui->first_painted;
  gui->first_painted = INT_MAX;

  ViewportUpdate update = viewport_update(gui->view);
  if (update.sources) {
    if (!explorer_snapshot_equal(gui->sources, update.sources)) {
      explorer_apply(gui->explorer, update.sources);
      explorer_snapshot_destroy(gui->sources);
      gui->sources = update.sources;
    } else explorer_snapshot_destroy(update.sources);
  }

  if (update.detail) {
    inspector_show(gui->inspector, update.detail);
    free(update.detail);
  }

  SearchStatus status = update.status;
  int count = status.matches > INT_MAX ? INT_MAX : (int)status.matches;
  bool changed = count != gui->shown;
  if (changed) {
    Rtable_set_virtual_rows(gui->table, count, cell, gui);
    gui->shown = count;
  } else if (update.repaint) Rwidget_invalidate(gui->table);

  float width, height;
  Rwidget_get_rect(gui->table, nullptr, nullptr, &width, &height);
  bool resized = width != gui->table_width || height != gui->table_height;
  gui->table_width = width;
  gui->table_height = height;

  bool restore_pending = gui->restore && status.searching;
  bool position_selection = gui->restore ? !restore_pending : tab->follow && changed;
  if (tab->follow && resized) position_selection = true;
  if (count && position_selection) {
    int row = tab->follow ? count - 1 : tab->selected;
    if (row < 0) row = 0;
    workspace_move_selection(gui, row, tab->follow);
    if (gui->restore_scroll && !tab->follow && tab->top < count) {
      Rtable_scroll_to_row(gui->table, count - 1);
      Rtable_scroll_to_row(gui->table, tab->top);
    }
    gui->restore_scroll = false;
    gui->restore = restore_pending;
  }

  char label[sizeof(gui->last_label)];
  snprintf(
      label,
      sizeof(label),
      "%zu indexed · %zu matches%s%s%s%s%s%s",
      status.count,
      status.matches,
      status.cached      ? " · refreshing cached results"
      : status.searching ? " · searching"
                         : "",
      gui->paused ? " · paused" : "",
      status.unavailable ? " · unavailable history" : "",
      status.connector_failed ? " · source disconnected" : "",
      (status.error || gui->error[0]) ? " · " : "",
      gui->error[0]  ? gui->error
      : status.error ? strerror(status.error)
                     : ""
  );
  if (strcmp(label, gui->last_label)) {
    strcpy(gui->last_label, label);
    Rlabel_set_text(gui->status_label, label);
  }
}
