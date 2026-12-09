#include "saved_queries.h"
#include "saved_query_store.h"
#include "spacing.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  SavedQueries *owner;
  uint64_t id;
} QueryButton;

enum { MENU_DISMISS, MENU_INCLUDE, MENU_EXCLUDE, MENU_CLEAR, MENU_EDIT, MENU_COUNT };

struct SavedQueries {
  SavedQueryStore store;
  GuiTabs *tabs;
  void (*changed)(void *);
  void *context;
  Rid window, filter, library, chips, new_button;
  Rid dialog, name, expression, error, save_button, return_focus;
  Rid menu, menu_anchor, menu_items[MENU_COUNT - 1];
  uint64_t editing, menu_id, pending_edit;
  Rid pending_anchor;
  size_t rendered;
  bool edited_active, edit_conflict, limit_reached;
};

static Rid child(Rid parent, RWidgetType type) { return Rwidget_add_child(parent, Rwidget_create(type)); }

static Rid button(Rid parent, const char *label, RButtonClickedCallback callback, void *context) {
  Rid result = Rwidget_add_child(parent, Rbutton_create(label));
  Rbutton_set_clicked_callback(result, callback, context);
  return result;
}

static const SavedQuery *find_query(const SavedQueries *saved, uint64_t id) {
  for (size_t i = 0; i < saved->store.count; i++)
    if (saved->store.items[i].id == id) return &saved->store.items[i];
  return nullptr;
}

static QueryMode selected_mode(const GuiTab *tab, uint64_t id) {
  for (size_t i = 0; i < tab->selection_count; i++)
    if (tab->selections[i].id == id) return tab->selections[i].mode;
  return QUERY_INACTIVE;
}

static void set_mode(SavedQueries *saved, uint64_t id, QueryMode mode) {
  GuiTab *tab = tabs_active(saved->tabs);
  size_t index = 0;
  while (index < tab->selection_count && tab->selections[index].id != id) index++;

  if (index == tab->selection_count) {
    if (mode == QUERY_INACTIVE) return;
    if (index == QUERY_PLAN_LIMIT) {
      saved->limit_reached = true;
      return;
    }
    tab->selection_count++;
  } else if (tab->selections[index].mode == mode) return;

  if (mode == QUERY_INACTIVE) {
    tab->selection_count--;
    memmove(&tab->selections[index], &tab->selections[index + 1], (tab->selection_count - index) * sizeof(*tab->selections));
  } else tab->selections[index] = (QuerySelection){ .id = id, .mode = mode };

  saved_queries_refresh(saved);
  saved->changed(saved->context);
}

static void toggle(Rid widget, void *context) {
  (void)widget;
  QueryButton *row = context;
  GuiTab *tab = tabs_active(row->owner->tabs);
  set_mode(row->owner, row->id, selected_mode(tab, row->id) == QUERY_INACTIVE ? QUERY_INCLUDE : QUERY_INACTIVE);
}

static void remove_chip(Rid widget, void *context) {
  (void)widget;
  QueryButton *chip = context;
  Rwidget_focus(chip->owner->filter);
  set_mode(chip->owner, chip->id, QUERY_INACTIVE);
}

static void close_dialog(Rid content, int result, void *context) {
  SavedQueries *saved = context;
  saved->dialog = R_INVALID_ID;
  Rwidget_destroy(content);
  Rwidget_focus(Rwidget_is_valid(saved->return_focus) ? saved->return_focus : saved->new_button);
  if (!result) return;

  saved_queries_refresh(saved);
  if (saved->edited_active) saved->changed(saved->context);
}

static void cancel(Rid widget, void *context) {
  (void)context;
  Rdialog_close(widget, 0);
}

static bool active_plan_changed(SavedQueries *saved, const SavedQueryPlan *previous) {
  SavedQueryPlan current;
  saved_queries_plan(saved, tabs_active(saved->tabs), &current);
  if (current.count != previous->count) return true;
  for (size_t i = 0; i < current.count; i++) {
    if (current.selections[i].id != previous->selections[i].id || current.selections[i].revision != previous->selections[i].revision) return true;
  }
  return false;
}

static void save(Rid widget, void *context) {
  (void)widget;
  SavedQueries *saved = context;
  if (saved->edit_conflict) return;

  SavedQueryPlan previous;
  saved_queries_plan(saved, tabs_active(saved->tabs), &previous);
  char error[160];
  SavedQuerySaveResult result =
      saved_query_store_save(&saved->store, saved->editing, Rtext_input_get_text(saved->name), Rtext_input_get_text(saved->expression), error, sizeof(error));
  if (result == SAVED_QUERY_SAVED) {
    saved->edited_active = active_plan_changed(saved, &previous);
    Rdialog_close(saved->dialog, 1);
    return;
  }

  if (result == SAVED_QUERY_CONFLICT) {
    saved->edit_conflict = true;
    Rwidget_set_enabled(saved->save_button, R_FALSE);
    saved_queries_refresh(saved);
    if (active_plan_changed(saved, &previous)) saved->changed(saved->context);
  }

  Rlabel_set_text(saved->error, error);
  Rwidget_set_visibility(saved->error, R_VISIBLE);
  Rwidget_focus(saved->expression);
}

static void submit(Rid widget, const char *text, void *context) {
  (void)text;
  save(widget, context);
}

static void open_dialog(SavedQueries *saved, uint64_t id, Rid anchor) {
  const SavedQuery *item = find_query(saved, id);
  saved->editing = id;
  saved->edit_conflict = false;
  saved->return_focus = anchor;
  saved->dialog = Rwidget_create(R_WIDGET_VBOX);
  Rwidget_set_size(saved->dialog, 430, -1);
  Rpanel_set_spacing(saved->dialog, GUI_SPACE_CONTROL);
  Rid title = Rwidget_add_child(saved->dialog, Rlabel_create(item ? "Edit query" : "New query"));
  Rlabel_set_text_size(title, 18);
  Rwidget_add_child(saved->dialog, Rlabel_create("Name"));
  saved->name = child(saved->dialog, R_WIDGET_TEXT_INPUT);
  Rwidget_set_accessible_name(saved->name, "Name");
  Rwidget_add_child(saved->dialog, Rlabel_create("Query"));
  saved->expression = child(saved->dialog, R_WIDGET_TEXT_INPUT);
  Rwidget_set_accessible_name(saved->expression, "Query");
  Rtext_input_set_placeholder(saved->expression, "json | http.status >= 500");
  Rtext_input_set_committed_callback(saved->expression, submit, saved);
  if (item) {
    Rtext_input_set_text(saved->name, item->name);
    Rtext_input_set_text(saved->expression, item->expression);
  }
  saved->error = Rwidget_add_child(saved->dialog, Rlabel_create(""));
  Rlabel_set_wrap(saved->error, R_TRUE);
  Rlabel_set_color(saved->error, 1.0f, .73f, .73f, 1.0f);
  Rwidget_set_visibility(saved->error, R_COLLAPSED);
  Rid actions = child(saved->dialog, R_WIDGET_HBOX);
  Rslot_set_halign(actions, R_HALIGN_RIGHT);
  Rpanel_set_spacing(actions, GUI_SPACE_CONTROL);
  button(actions, "Cancel", cancel, saved);
  saved->save_button = button(actions, "Save", save, saved);
  Rdialog_open(saved->window, saved->dialog, close_dialog, saved);
  Rwidget_focus(saved->name);
}

static void new_query(Rid widget, void *context) { open_dialog(context, 0, widget); }

static void menu_closed(Rid content, int result, void *context) {
  SavedQueries *saved = context;
  saved->menu = R_INVALID_ID;
  Rwidget_destroy(content);
  if (Rwidget_is_valid(saved->menu_anchor)) Rwidget_focus(saved->menu_anchor);

  switch (result) {
  case MENU_INCLUDE:
    set_mode(saved, saved->menu_id, QUERY_INCLUDE);
    break;
  case MENU_EXCLUDE:
    set_mode(saved, saved->menu_id, QUERY_EXCLUDE);
    break;
  case MENU_CLEAR:
    set_mode(saved, saved->menu_id, QUERY_INACTIVE);
    break;
  case MENU_EDIT:
    saved->pending_edit = saved->menu_id;
    saved->pending_anchor = saved->menu_anchor;
    break;
  }
}

static void choose_menu(Rid widget, void *context) {
  SavedQueries *saved = context;
  for (int i = 0; i < MENU_COUNT - 1; i++)
    if (saved->menu_items[i] == widget) {
      Rpopup_close(widget, i + 1);
      return;
    }
}

static void open_menu(Rid anchor, void *context) {
  QueryButton *row = context;
  SavedQueries *saved = row->owner;
  saved->menu_id = row->id;
  saved->menu_anchor = anchor;
  saved->menu = Rwidget_create(R_WIDGET_BORDER);
  Rwidget_set_size(saved->menu, 164, -1);
  Rborder_set_padding(saved->menu, GUI_SPACE_SMALL, GUI_SPACE_SMALL, GUI_SPACE_SMALL, GUI_SPACE_SMALL);
  float r, g, b, a;
  Rwidget_get_color(anchor, R_COLOR_POPUP, &r, &g, &b, &a);
  Rborder_set_background(saved->menu, r, g, b, a);
  Rwidget_get_color(anchor, R_COLOR_POPUP_BORDER, &r, &g, &b, &a);
  Rborder_set_outline(saved->menu, 1, r, g, b, a);
  Rid items = child(saved->menu, R_WIDGET_VBOX);
  const char *labels[] = { "Include", "Exclude", "Clear", "Edit…" };
  for (int i = 0; i < MENU_COUNT - 1; i++) saved->menu_items[i] = button(items, labels[i], choose_menu, saved);
  float x, y, h;
  Rwidget_get_rect(anchor, &x, &y, nullptr, &h);
  Rpopup_open(saved->window, saved->menu, x, y + h, menu_closed, saved);
  Rwidget_focus(saved->menu_items[0]);
}

void saved_queries_update(SavedQueries *saved) {
  /* Raven finishes closing the popup after its closed callback returns. */
  if (saved->pending_edit) {
    uint64_t id = saved->pending_edit;
    saved->pending_edit = 0;
    open_dialog(saved, id, saved->pending_anchor);
  }
  if (saved->limit_reached) {
    saved->limit_reached = false;
    Rmessage_box(saved->window, "Saved Queries", "Clear an active query before applying another. Each tab supports 32 active saved queries.", R_MESSAGE_OK);
  }
}

bool saved_queries_key(SavedQueries *saved, RKey key) {
  if (!saved) return false;
  if (saved->dialog != R_INVALID_ID) {
    if (key == R_KEY_ESCAPE) {
      Rdialog_close(saved->dialog, 0);
      return true;
    }
    return false;
  }
  if (saved->menu == R_INVALID_ID) return false;
  if (key == R_KEY_ESCAPE) {
    Rpopup_close(saved->menu, 0);
    return true;
  }
  if (key != R_KEY_UP && key != R_KEY_DOWN) return false;

  Rid focused = Rwindow_get_focused_widget(saved->window);
  int index = 0;
  while (index < MENU_COUNT - 2 && saved->menu_items[index] != focused) index++;
  int count = MENU_COUNT - 1;
  Rwidget_focus(saved->menu_items[(index + (key == R_KEY_DOWN ? 1 : count - 1)) % count]);
  return true;
}

static void free_button(Rid widget, void *context) {
  (void)widget;
  free(context);
}

static QueryButton *bind_button(SavedQueries *saved, Rid widget, uint64_t id) {
  QueryButton *state = malloc(sizeof(*state));
  if (!state) return nullptr;

  *state = (QueryButton){ saved, id };
  Rwidget_set_destroy_callback(widget, free_button, state);
  Rwidget_set_user_handle(widget, state);
  return state;
}

static const char *mode_caption(QueryMode mode) {
  switch (mode) {
  case QUERY_INCLUDE:
    return "+ Include ";
  case QUERY_EXCLUDE:
    return "− Exclude ";
  default:
    return "";
  }
}

void saved_queries_refresh(SavedQueries *saved) {
  if (!saved) return;
  GuiTab *tab = tabs_active(saved->tabs);

  size_t retained = 0;
  while (retained < saved->rendered && retained < saved->store.count) {
    Rid row = Rwidget_get_child(saved->library, (int)retained);
    QueryButton *state = Rwidget_get_user_handle(row);
    if (state->id != saved->store.items[retained].id) break;
    retained++;
  }

  if (saved->store.count || saved->rendered)
    while (Rwidget_get_child_count(saved->library) > (int)retained) Rwidget_destroy(Rwidget_get_child(saved->library, (int)retained));
  saved->rendered = retained;
  if (!saved->store.count && !Rwidget_get_child_count(saved->library)) Rwidget_add_child(saved->library, Rlabel_create("No saved queries"));

  while (saved->rendered < saved->store.count) {
    const SavedQuery *item = &saved->store.items[saved->rendered];
    Rid row = child(saved->library, R_WIDGET_HBOX);
    QueryButton *context = bind_button(saved, row, item->id);
    if (!context) {
      Rwidget_destroy(row);
      break;
    }
    Rpanel_set_spacing(row, GUI_SPACE_SMALL);
    Rid main = button(row, item->name, toggle, context);
    Rslot_set_fill(main, 1);
    Rwidget_set_clipping(main, R_TRUE);
    Rslot_set_halign(Rwidget_get_child(main, 0), R_HALIGN_LEFT);
    Rid menu = button(row, "…", open_menu, context);
    Rwidget_set_size(menu, GUI_CONTROL_HEIGHT, GUI_CONTROL_HEIGHT);
    saved->rendered++;
  }

  for (size_t i = 0; i < saved->rendered; i++) {
    const SavedQuery *item = &saved->store.items[i];
    Rid row = Rwidget_get_child(saved->library, (int)i);
    Rid main = Rwidget_get_child(row, 0), menu = Rwidget_get_child(row, 1);
    char caption[96], menu_name[96];
    snprintf(caption, sizeof(caption), "%s%s", mode_caption(selected_mode(tab, item->id)), item->name);
    snprintf(menu_name, sizeof(menu_name), "Actions for %s", item->name);
    Rbutton_set_text(main, caption);
    Rwidget_set_tooltip(main, caption);
    Rwidget_set_accessible_name(menu, menu_name);
    Rwidget_set_tooltip(menu, menu_name);
  }

  while (Rwidget_get_child_count(saved->chips)) Rwidget_destroy(Rwidget_get_child(saved->chips, 0));
  for (size_t i = 0; i < tab->selection_count; i++) {
    QuerySelection selection = tab->selections[i];
    const SavedQuery *item = find_query(saved, selection.id);
    if (!item) continue;

    char caption[96];
    snprintf(caption, sizeof(caption), "%s%s ×", mode_caption(selection.mode), item->name);
    Rid chip = Rwidget_add_child(saved->chips, Rbutton_create(caption));
    QueryButton *context = bind_button(saved, chip, item->id);
    if (!context) {
      Rwidget_destroy(chip);
      break;
    }
    Rbutton_set_clicked_callback(chip, remove_chip, context);
    Rwidget_set_size(chip, -1, GUI_CONTROL_HEIGHT);
    Rslot_set_valign(chip, R_VALIGN_CENTER);
    Rwidget_set_tooltip(chip, caption);
    snprintf(caption, sizeof(caption), "Clear %s%s", mode_caption(selection.mode), item->name);
    Rwidget_set_accessible_name(chip, caption);
  }
  Rwidget_set_visibility(Rwidget_get_parent(saved->chips), tab->selection_count ? R_VISIBLE : R_COLLAPSED);
}

void saved_queries_plan(const SavedQueries *saved, const GuiTab *tab, SavedQueryPlan *plan) {
  plan->count = 0;
  for (size_t i = 0; i < saved->store.count && tab->selection_count; i++) {
    const SavedQuery *item = &saved->store.items[i];
    QueryMode mode = selected_mode(tab, item->id);
    if (mode == QUERY_INACTIVE) continue;

    size_t index = plan->count++;
    plan->selections[index] = (QuerySelection){ item->id, item->revision, mode };
    memcpy(plan->expressions[index], item->expression, sizeof(item->expression));
  }
}

SavedQueries *saved_queries_create(Rid window, Rid sidebar, Rid root, Rid filter, GuiTabs *tabs, void (*changed)(void *), void *context) {
  SavedQueries *saved = calloc(1, sizeof(*saved));
  if (!saved) return nullptr;

  *saved =
      (SavedQueries){ .window = window, .filter = filter, .tabs = tabs, .changed = changed, .context = context, .dialog = R_INVALID_ID, .menu = R_INVALID_ID };
  saved_query_store_load(&saved->store);
  Rid pane = child(sidebar, R_WIDGET_VBOX);
  Rslot_set_fill(pane, 1);
  Rid header = child(pane, R_WIDGET_HBOX);
  Rslot_set_padding(header, GUI_SPACE_SMALL, GUI_SPACE_SMALL, GUI_SPACE_SMALL, GUI_SPACE_SMALL);
  Rpanel_set_spacing(header, GUI_SPACE_SMALL);
  Rid title = Rwidget_add_child(header, Rlabel_create("Saved Queries"));
  Rslot_set_fill(title, 1);
  Rslot_set_valign(title, R_VALIGN_CENTER);
  saved->new_button = button(header, "New query", new_query, saved);
  Rid scroll = child(pane, R_WIDGET_SCROLL_BOX);
  Rslot_set_fill(scroll, 1);
  saved->library = child(scroll, R_WIDGET_VBOX);
  Rslot_set_padding(saved->library, GUI_SPACE_SMALL, 0, GUI_SPACE_SMALL, 0);
  Rpanel_set_spacing(saved->library, GUI_SPACE_SMALL);
  if (!saved->store.count) Rwidget_add_child(saved->library, Rlabel_create("No saved queries"));

  Rid strip = child(root, R_WIDGET_SCROLL_BOX);
  Rscroll_box_set_orientation(strip, R_HORIZONTAL);
  Rwidget_set_size(strip, -1, GUI_CONTROL_HEIGHT + GUI_SPACE_CONTROL);
  Rslot_set_padding(strip, GUI_SPACE_EDGE, 0, GUI_SPACE_EDGE, GUI_SPACE_SMALL);
  saved->chips = child(strip, R_WIDGET_HBOX);
  Rpanel_set_spacing(saved->chips, GUI_SPACE_SMALL);
  saved_queries_refresh(saved);
  return saved;
}

void saved_queries_destroy(SavedQueries *saved) {
  if (!saved) return;
  saved_query_store_destroy(&saved->store);
  free(saved);
}
