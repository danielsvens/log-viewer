#include "workspace.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static Rid button(Rid parent, const char *label, RButtonClickedCallback callback, Gui *gui) {
  Rid widget = Rwidget_add_child(parent, Rbutton_create(label));
  Rbutton_set_clicked_callback(widget, callback, gui);
  return widget;
}

static const char *cell(Rid table, int row, int column, void *context) {
  (void)table;
  Gui *gui = context;
  if (column == COLUMN_MESSAGE && row >= 0 && row < gui->first_painted) gui->first_painted = row;
  return row < 0 ? "" : viewport_cell(gui->view, (size_t)row, (LogColumn)column, &gui->cell_style);
}

static int cell_span(Rid table, int row, int column, const char *text, int length, uint32_t *rgb, void *context) {
  (void)table;
  (void)row;
  const Gui *gui = context;
  if (column != COLUMN_LEVEL && column != COLUMN_MESSAGE) return 0;
  return log_style_span(gui->cell_style, column == COLUMN_MESSAGE, text, length, rgb);
}

void workspace_set_follow(Gui *gui, bool enabled) {
  GuiTab *tab = tabs_active(gui->tabs);
  tab->follow = enabled;
  Rbutton_set_text(gui->follow, enabled ? "Follow: on" : "Follow: off");
  Rbutton_set_style(gui->follow, enabled ? R_BUTTON_PRIMARY : R_BUTTON_DEFAULT);
  if (enabled) gui->restore = true;
}

void workspace_sync_controls(Gui *gui) {
  GuiTab *tab = tabs_active(gui->tabs);
  gui->syncing = true;
  Rtext_input_set_text(gui->input, tab->query);
  for (int i = 0; i < LOG_LEVEL_COUNT; i++) Rcheckbox_set_checked(gui->levels[i], (tab->levels >> i) & 1);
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
    Rbutton_set_text(gui->pause, "Pause");
  }

  viewport_pan(gui->view, tab->horizontal);
  viewport_configure(gui->view, tab->query, tab->levels, tab->scope);
  Rtable_set_virtual_rows(gui->table, 0, cell, gui);
  gui->shown = 0;
  gui->first_painted = INT_MAX;
}

static void tab_changed(void *context) {
  Gui *gui = context;
  workspace_sync_controls(gui);
  workspace_configure(gui);
  gui->restore_scroll = true;
  Rwidget_focus(gui->input);
}

static void filter(Rid widget, const char *text, void *context) {
  (void)widget;
  Gui *gui = context;
  GuiTab *tab = tabs_active(gui->tabs);
  Query query = { 0 };
  if (query_compile(&query, text)) {
    snprintf(tab->query, sizeof(tab->query), "%s", query.text);
    Rtext_input_set_text(gui->input, tab->query);
    workspace_configure(gui);
    Rwidget_focus(gui->table);
  } else {
    snprintf(gui->error, sizeof(gui->error), "%s", query.error);
  }

  query_destroy(&query);
}

void workspace_clear_filter(Rid widget, void *context) { filter(widget, "", context); }

void workspace_follow_clicked(Rid widget, void *context) {
  (void)widget;
  Gui *gui = context;
  workspace_set_follow(gui, !tabs_active(gui->tabs)->follow);
}

static void pause_clicked(Rid widget, void *context) {
  Gui *gui = context;
  gui->paused = !gui->paused;
  viewport_pause(gui->view, gui->paused);
  Rbutton_set_text(widget, gui->paused ? "Resume" : "Pause");
}

static void levels_changed(Rid widget, int checked, void *context) {
  (void)widget;
  (void)checked;
  Gui *gui = context;
  if (gui->syncing) return;

  GuiTab *tab = tabs_active(gui->tabs);
  tab->levels = 0;
  for (int i = 0; i < LOG_LEVEL_COUNT; i++) {
    if (Rcheckbox_is_checked(gui->levels[i])) tab->levels |= 1u << i;
  }
  workspace_configure(gui);
}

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

static void toggle_explorer(Rid widget, void *context) {
  (void)widget;
  Gui *gui = context;
  explorer_toggle(gui->explorer);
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

static void inspect_selected(Rid widget, void *context) {
  Gui *gui = context;
  inspect(widget, Rtable_get_selected(gui->table), gui);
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
  Rid editor = Rwidget_add_child(panel, Rtext_editor_create((const char *)text));
  Rwidget_set_size(editor, 620, 400);
  Rtext_editor_set_read_only(editor, R_TRUE);
  button(panel, "Close help", dismiss_dialog, gui);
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
  if (result == R_MESSAGE_RESULT_YES) {
    Rwindow_set_close_callback(gui->window, nullptr, nullptr);
    Rwindow_close(gui->window);
  }
}

static int confirm_quit(Rid window, void *context) {
  Gui *gui = context;
  if (gui->confirming) return R_FALSE;
  gui->confirming = true;

  Rid panel = Rwidget_create(R_WIDGET_VBOX);
  Rwidget_add_child(panel, Rlabel_create("Close this log session?"));
  Rid actions = Rwidget_add_child(panel, Rwidget_create(R_WIDGET_HBOX));
  Rid cancel = button(actions, "Keep viewing", dismiss_dialog, gui);
  button(actions, "Quit", decide_quit, gui);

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

bool workspace_build(Gui *gui, const GuiTab *initial) {
  /* A distant log jump should paint its destination immediately. */
  Raccessibility_set_reduce_motion(R_TRUE);
  gui->window = Rwindow_create("Log viewer", 1280, 820, R_WINDOW_DEFAULT);
  if (gui->window == R_INVALID_ID) return false;
  Rwindow_set_min_size(gui->window, 720, 480);
  Rid root = Rwidget_create(R_WIDGET_VBOX);
  Rwindow_set_content(gui->window, root);

  Rid workspace = Rwidget_add_child(root, Rwidget_create(R_WIDGET_SPLITTER));
  Rsplitter_set_orientation(workspace, R_HORIZONTAL);
  Rsplitter_set_min_pane_size(workspace, 160);
  Rslot_set_fill(workspace, 1);
  gui->explorer = explorer_create(workspace, workspace_source_action, gui);
  Rid editor = Rwidget_add_child(workspace, Rwidget_create(R_WIDGET_VBOX));
  Rslot_set_fill(editor, 0.78f);
  gui->tabs = tabs_create(editor, initial, tab_changed, gui);

  Rid toolbar = Rwidget_add_child(editor, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_padding(toolbar, 8, 6, 8, 4);
  Rpanel_set_spacing(toolbar, 6);
  button(toolbar, "Sources", toggle_explorer, gui);
  gui->input = Rwidget_add_child(toolbar, Rwidget_create(R_WIDGET_TEXT_INPUT));
  Rslot_set_fill(gui->input, 1);
  Rtext_input_set_placeholder(gui->input, "Filter logs · Enter to apply");
  Rtext_input_set_committed_callback(gui->input, filter, gui);
  button(toolbar, "Clear", workspace_clear_filter, gui);
  gui->follow = button(toolbar, "Follow", workspace_follow_clicked, gui);
  gui->pause = button(toolbar, "Pause", pause_clicked, gui);
  button(toolbar, "Inspect", inspect_selected, gui);
  Rbutton_set_style(button(toolbar, "Help", workspace_help, gui), R_BUTTON_FLAT);

  Rid levels = Rwidget_add_child(editor, Rwidget_create(R_WIDGET_HBOX));
  Rslot_set_padding(levels, 8, 2, 8, 6);
  Rpanel_set_spacing(levels, 8);
  static const char *const labels[] = { "Error", "Warn", "Info", "Debug", "Unclassified" };
  for (int i = 0; i < LOG_LEVEL_COUNT; i++) {
    gui->levels[i] = Rwidget_add_child(levels, Rcheckbox_create(labels[i]));
    Rcheckbox_set_changed_callback(gui->levels[i], levels_changed, gui);
    log_style_level_control(gui->levels[i], (LogLevel)i);
  }
  button(levels, "All levels", workspace_all_levels, gui);

  gui->table = Rwidget_add_child(editor, Rwidget_create(R_WIDGET_TABLE));
  Rslot_set_fill(gui->table, 1);
  Rwidget_set_font(gui->table, Rfont_get_monospace());
  Rtable_add_column(gui->table, "Record", 80);
  Rtable_add_column(gui->table, "Level", 72);
  Rtable_add_column(gui->table, "Source", 150);
  Rtable_add_column(gui->table, "Message", 1800);
  for (int i = COLUMN_RECORD; i <= COLUMN_MESSAGE; i++) Rtable_set_column_sortable(gui->table, i, R_FALSE);
  Rtable_set_virtual_rows(gui->table, 0, cell, gui);
  Rtable_set_striped(gui->table, R_TRUE);
  Rtable_set_cell_span_callback(gui->table, cell_span, gui);
  Rtable_set_activated_callback(gui->table, inspect, gui);
  Rtable_set_selection_changed_callback(gui->table, selected, gui);

  gui->inspector = inspector_create(editor, gui->table);
  gui->status_label = Rwidget_add_child(root, Rlabel_create("Opening logs…"));
  Rslot_set_padding(gui->status_label, 12, 6, 12, 6);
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

  /* Keep the scroll position while the first results arrive in batches. */
  bool position = gui->restore ? !status.searching : tab->follow && changed;
  if (count && position) {
    int row = tab->follow ? count - 1 : tab->selected;
    if (row < 0) row = 0;
    workspace_move_selection(gui, row, tab->follow);
    if (gui->restore_scroll && !tab->follow && tab->top < count) {
      Rtable_scroll_to_row(gui->table, count - 1);
      Rtable_scroll_to_row(gui->table, tab->top);
    }
    gui->restore_scroll = false;
    gui->restore = false;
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
