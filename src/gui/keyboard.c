#include "workspace.h"

static void half_page(Gui *gui, bool forward) {
  float height;
  Rwidget_get_rect(gui->table, nullptr, nullptr, nullptr, &height);
  float row_height = Rwidget_get_metric(gui->table, R_METRIC_ROW_HEIGHT);
  int rows = row_height > 0 ? (int)(height / row_height / 2) : 1;
  int selected = Rtable_get_selected(gui->table);

  workspace_move_selection(gui, (int64_t)selected + (forward ? rows : -rows), false);
}

static bool navigate(Gui *gui, RKey key, bool shift, bool previous_g) {
  GuiTab *tab = tabs_active(gui->tabs);
  int selected = Rtable_get_selected(gui->table);

  switch (key) {
  case R_KEY_LEFT:
  case R_KEY_H:
    tab->horizontal = tab->horizontal > 8 ? tab->horizontal - 8 : 0;
    break;
  case R_KEY_RIGHT:
  case R_KEY_L:
    if (tab->horizontal < SIZE_MAX / 2) tab->horizontal += 8;
    break;
  case R_KEY_J:
  case R_KEY_K:
    workspace_move_selection(gui, (int64_t)selected + (key == R_KEY_J ? 1 : -1), false);
    return true;
  case R_KEY_G:
    if (shift) workspace_move_selection(gui, gui->shown - 1, true);
    else if (previous_g) workspace_move_selection(gui, 0, false);
    else gui->pending_g = true;
    return true;
  case R_KEY_HOME:
    workspace_move_selection(gui, 0, false);
    return true;
  case R_KEY_END:
    workspace_move_selection(gui, gui->shown - 1, true);
    return true;
  default:
    return false;
  }

  viewport_pan(gui->view, tab->horizontal);
  Rwidget_invalidate(gui->table);
  return true;
}

static bool shortcut(Gui *gui, const REvent *event, bool log_focus) {
  bool shift = (event->modifiers & R_MOD_SHIFT) != 0;
  bool previous_g = gui->pending_g;
  gui->pending_g = false;

  if (event->modifiers & (R_MOD_ALT | R_MOD_SUPER)) return false;
  if (event->modifiers & R_MOD_CTRL) {
    if (!log_focus || (event->key != R_KEY_D && event->key != R_KEY_U)) return false;
    half_page(gui, event->key == R_KEY_D);
    return true;
  }

  GuiTab *tab = tabs_active(gui->tabs);
  if (shift && (event->key == R_KEY_LEFT || event->key == R_KEY_RIGHT)) {
    tabs_cycle(gui->tabs, event->key == R_KEY_LEFT ? -1 : 1);
    Rwidget_focus(gui->table);
    return true;
  }
  if (event->key >= R_KEY_1 && event->key <= R_KEY_5) {
    tab->levels ^= 1u << (event->key - R_KEY_1);
    workspace_sync_controls(gui);
    workspace_configure(gui);
    return true;
  }

  switch (event->key) {
  case R_KEY_SLASH:
    if (shift) workspace_help(0, gui);
    else {
      Rwidget_focus(gui->input);
      gui->skip_slash = true;
    }
    break;
  case R_KEY_F1:
    workspace_help(0, gui);
    break;
  case R_KEY_F10:
    workspace_open_settings(gui);
    break;
  case R_KEY_Q:
    Rwindow_close(gui->window);
    break;
  case R_KEY_S:
    workspace_toggle_sidebar(gui);
    break;
  case R_KEY_TAB:
    if (shift) return false;
    if (log_focus) {
      if (!gui->input_count && !gui->sidebar_visible) Rwidget_focus(gui->gear);
      else {
        if (!gui->sidebar_visible) workspace_toggle_sidebar(gui);
        explorer_focus(gui->explorer);
      }
    } else if (Rwidget_get_type(Rwindow_get_focused_widget(gui->window)) == R_WIDGET_TREE_VIEW) Rwidget_focus(gui->table);
    else return false;
    break;
  case R_KEY_A:
    workspace_source_action(EXPLORER_SELECT, SEARCH_ALL_SOURCES, gui);
    explorer_set_scope(gui->explorer, SEARCH_ALL_SOURCES);
    break;
  case R_KEY_R:
    if (!shift) return false;
    viewport_reconnect(gui->view, tab->scope);
    break;
  case R_KEY_T:
    tabs_new(gui->tabs);
    break;
  case R_KEY_X:
    tabs_close(gui->tabs);
    break;
  case R_KEY_C:
    workspace_clear_filter(0, gui);
    break;
  case R_KEY_F:
    workspace_set_follow(gui, !tab->follow);
    break;
  case R_KEY_0:
    workspace_all_levels(0, gui);
    break;
  default:
    return log_focus && navigate(gui, event->key, shift, previous_g);
  }
  return true;
}

int workspace_key_event(Rid window, const REvent *event, void *context) {
  Gui *gui = context;
  Rid focused = Rwindow_get_focused_widget(window);
  if (event->type == R_EVENT_KEY_DOWN && saved_queries_key(gui->saved, event->key)) return R_TRUE;
  if (Rwindow_has_dialog(window)) {
    if (event->type == R_EVENT_KEY_DOWN && focused != R_INVALID_ID) {
      if ((!gui->choosing_sources && Rwidget_get_type(focused) != R_WIDGET_TEXT_INPUT && event->key == R_KEY_Q) || event->key == R_KEY_ESCAPE ||
          (gui->confirming && event->key == R_KEY_N)) {
        Rdialog_close(focused, R_MESSAGE_RESULT_CANCEL);
        return R_TRUE;
      }
      if (gui->confirming && event->key == R_KEY_Y) {
        Rdialog_close(focused, R_MESSAGE_RESULT_YES);
        return R_TRUE;
      }
    }
    return R_FALSE;
  }

  if (inspector_handle_key(gui->inspector, focused, event)) return R_TRUE;
  if (event->type == R_EVENT_TEXT && gui->skip_slash) {
    gui->skip_slash = false;
    return event->codepoint == '/';
  }
  if (event->type == R_EVENT_MOUSE_WHEEL && event->target == gui->table && event->wheel_y != 0) {
    gui->restore = gui->restore_scroll = false;
    workspace_set_follow(gui, false);
  }
  if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
  gui->skip_slash = false;

  if (workspace_popup_key(gui, event->key, (event->modifiers & R_MOD_SHIFT) != 0)) return R_TRUE;
  if (gui->popup_count) return R_FALSE;

  if (focused == gui->input && event->key == R_KEY_ESCAPE) {
    workspace_reset_draft(gui);
    gui->error[0] = 0;
    Rwidget_focus(gui->table);
    return R_TRUE;
  }

  if (focused != R_INVALID_ID) {
    RWidgetType type = Rwidget_get_type(focused);
    if (type == R_WIDGET_TEXT_INPUT || type == R_WIDGET_TEXT_EDITOR) return R_FALSE;
  }
  return shortcut(gui, event, focused == gui->table);
}
