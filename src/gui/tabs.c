#include "tabs.h"
#include "spacing.h"
#include "log_viewer/core/search.h"
#include <stdio.h>
#include <stdlib.h>

struct GuiTabs {
  Rid row, scroll, view;
  size_t next_id;
  void (*changed)(void *);
  void *context;
};

static void size_strip(GuiTabs *tabs) {
  float width = Rtab_view_get_strip_width(tabs->view);
  float height = Rwidget_get_metric(tabs->view, R_METRIC_CONTROL_HEIGHT) + 10;

  Rwidget_set_size(tabs->view, width, height);
  Rslot_set_max_size(tabs->scroll, width);
}

static void reveal_tab(GuiTabs *tabs, int index) {
  float viewport, offset, start = 0, width = 0;
  Rwidget_get_rect(tabs->scroll, nullptr, nullptr, &viewport, nullptr);
  Rscroll_box_get_offset(tabs->scroll, &offset, nullptr);
  Rtab_view_get_tab_bounds(tabs->view, index, &start, &width);

  if (start < offset) Rscroll_box_set_offset(tabs->scroll, start, 0);
  else if (start + width > offset + viewport) Rscroll_box_set_offset(tabs->scroll, start + width - viewport, 0);
}

static void free_state(Rid page, void *state) {
  (void)page;
  free(state);
}

static Rid append_tab(GuiTabs *tabs, const GuiTab *initial) {
  GuiTab *state = malloc(sizeof(*state));

  if (!state) return R_INVALID_ID;
  *state = *initial;

  Rid page = Rwidget_create(R_WIDGET_VBOX);

  if (page == R_INVALID_ID) {
    free(state);
    return R_INVALID_ID;
  }

  Rwidget_set_user_handle(page, state);
  Rwidget_set_destroy_callback(page, free_state, state);

  char title[48];
  snprintf(title, sizeof(title), "Filter %zu", tabs->next_id);
  int index = Rtab_view_add_tab(tabs->view, title, page);

  if (index < 0 || Rwidget_get_parent(page) != tabs->view) {
    Rwidget_destroy(page);
    return R_INVALID_ID;
  }

  tabs->next_id++;
  Rtab_view_set_tab_closable(tabs->view, Rtab_view_get_tab(tabs->view, 0), index > 0);
  size_strip(tabs);

  return page;
}

GuiTab *tabs_active(GuiTabs *tabs) {
  if (!tabs) return nullptr;

  int index = Rtab_view_get_active(tabs->view);
  return Rwidget_get_user_handle(Rtab_view_get_tab(tabs->view, index));
}

static void activated(Rid view, int index, void *context) {
  (void)view;
  GuiTabs *tabs = context;

  reveal_tab(tabs, index);
  if (tabs->changed) tabs->changed(tabs->context);
}

void tabs_new(GuiTabs *tabs) {
  GuiTab *current = tabs_active(tabs);

  if (!current) return;
  GuiTab initial = { .levels = current->levels, .scope = current->scope, .follow = true, .selected = -1 };
  Rid page = append_tab(tabs, &initial);

  if (page != R_INVALID_ID) Rtab_view_show_tab(tabs->view, page);
}

static int close_page(Rid view, int index, Rid page, void *context) {
  GuiTabs *tabs = context;
  int count = Rtab_view_get_tab_count(view);

  if (count < 2) return R_FALSE;

  bool was_active = index == Rtab_view_get_active(view);
  Rwidget_destroy(page);

  if (count == 2) Rtab_view_set_tab_closable(view, Rtab_view_get_tab(view, 0), R_FALSE);
  size_strip(tabs);
  if (was_active) {
    reveal_tab(tabs, Rtab_view_get_active(view));
    if (tabs->changed) tabs->changed(tabs->context);
  }

  /* Raven has already selected the next page (or the previous one at the end). */
  return R_FALSE;
}

void tabs_close(GuiTabs *tabs) {
  if (!tabs) return;

  int index = Rtab_view_get_active(tabs->view);
  close_page(tabs->view, index, Rtab_view_get_tab(tabs->view, index), tabs);
}

void tabs_cycle(GuiTabs *tabs, int delta) {
  if (!tabs) return;

  int count = Rtab_view_get_tab_count(tabs->view);
  int active = Rtab_view_get_active(tabs->view);
  int64_t next = ((int64_t)active + delta) % count;
  if (next < 0) next += count;

  Rtab_view_show_tab(tabs->view, Rtab_view_get_tab(tabs->view, (int)next));
}

static void new_clicked(Rid button, void *context) {
  (void)button;
  tabs_new(context);
}

GuiTabs *tabs_create(Rid parent, const GuiTab *initial, void (*changed)(void *), void *context) {
  if (!Rwidget_is_valid(parent) || Rwidget_get_type(parent) != R_WIDGET_VBOX) return nullptr;
  GuiTabs *tabs = calloc(1, sizeof(*tabs));

  if (!tabs) return nullptr;
  tabs->next_id = 1;
  tabs->changed = changed;
  tabs->context = context;

  tabs->row = Rwidget_add_child(parent, Rwidget_create(R_WIDGET_HBOX));
  if (tabs->row == R_INVALID_ID) {
    free(tabs);
    return nullptr;
  }

  tabs->scroll = Rwidget_add_child(tabs->row, Rwidget_create(R_WIDGET_SCROLL_BOX));
  tabs->view = Rwidget_add_child(tabs->scroll, Rwidget_create(R_WIDGET_TAB_VIEW));
  Rid add = Rwidget_add_child(tabs->row, Rbutton_create("+"));

  if (tabs->scroll == R_INVALID_ID || tabs->view == R_INVALID_ID || add == R_INVALID_ID) {
    tabs_destroy(tabs);
    return nullptr;
  }

  Rtab_view_set_documents(tabs->view, R_TRUE);
  Rwidget_set_name(tabs->view, "filter-tabs");
  Rwidget_add_class(tabs->view, "CompactTabs");
  Rwidget_set_color(tabs->view, R_COLOR_HEADER, 0, 0, 0, 0);
  Rwidget_set_color(tabs->view, R_COLOR_SEPARATOR, 0, 0, 0, 0);
  Rwidget_set_color(tabs->view, R_COLOR_TAB_ACTIVE, 0.13f, 0.24f, 0.28f, 1);
  Rwidget_set_color(tabs->view, R_COLOR_HEADER_HOVERED, 0.13f, 0.18f, 0.23f, 1);

  Rscroll_box_set_orientation(tabs->scroll, R_HORIZONTAL);
  Rwidget_set_metric(tabs->scroll, R_METRIC_SCROLLBAR_SIZE, 5);
  Rslot_set_fill(tabs->scroll, 1);
  float strip_height = Rwidget_get_metric(tabs->view, R_METRIC_CONTROL_HEIGHT) + 10;
  Rwidget_set_size(tabs->scroll, -1, strip_height + Rwidget_get_metric(tabs->scroll, R_METRIC_SCROLLBAR_SIZE));

  Rpanel_set_spacing(tabs->row, GUI_SPACE_SMALL);
  Rslot_set_valign(add, R_VALIGN_CENTER);
  Rwidget_set_min_size(add, 30, 0);
  Rbutton_set_style(add, R_BUTTON_FLAT);
  Rwidget_set_accessible_name(add, "New tab");
  Rwidget_set_tooltip(add, "New tab (T)");
  Rbutton_set_clicked_callback(add, new_clicked, tabs);

  GuiTab defaults = { .levels = LOG_LEVELS_ALL, .scope = SEARCH_ALL_SOURCES, .follow = true, .selected = -1 };
  if (append_tab(tabs, initial ? initial : &defaults) == R_INVALID_ID) {
    tabs_destroy(tabs);
    return nullptr;
  }

  Rtab_view_set_changed_callback(tabs->view, activated, tabs);
  Rtab_view_set_close_callback(tabs->view, close_page, tabs);

  return tabs;
}

void tabs_destroy(GuiTabs *tabs) {
  if (!tabs) return;

  if (Rwidget_is_valid(tabs->row)) Rwidget_destroy(tabs->row);
  free(tabs);
}
