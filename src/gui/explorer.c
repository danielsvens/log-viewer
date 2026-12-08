#include "explorer.h"
#include "spacing.h"
#include "log_viewer/core/source_tree.h"

#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char *text;
  size_t name_length, parent, scope;
  bool directory;
} ExplorerRow;

struct ExplorerSnapshot {
  size_t count;
  ExplorerRow rows[];
};

struct Explorer {
  Rid pane, tree;
  ExplorerCallback callback;
  void *context;
  size_t scope;
  bool visible;
  ExplorerSnapshot *snapshot;
  Rid *items;
};

static ExplorerSnapshot *allocate_snapshot(size_t count) {
  if (count > (SIZE_MAX - sizeof(ExplorerSnapshot)) / sizeof(ExplorerRow)) return nullptr;
  ExplorerSnapshot *snapshot = calloc(1, sizeof(*snapshot) + count * sizeof(snapshot->rows[0]));
  if (snapshot) snapshot->count = count;
  return snapshot;
}

void explorer_snapshot_destroy(ExplorerSnapshot *snapshot) {
  if (!snapshot) return;
  for (size_t i = 0; i < snapshot->count; i++) free(snapshot->rows[i].text);
  free(snapshot);
}

static const char *row_status(Search *search, SourceTreeRow row) {
  if (row.directory || row.source == SEARCH_ALL_SOURCES) return "";
  const char *status = search_source_status(search, row.source);
  if (!strcmp(status, "stopped; R reconnect")) return "stopped";
  if (!strcmp(status, "error; R reconnect")) return "error";
  return status;
}

ExplorerSnapshot *explorer_snapshot_create(Search *search) {
  SourceTree tree = { 0 };
  size_t revision = search_registry_revision(search);
  bool synced = source_tree_sync(&tree, search);
  ExplorerSnapshot *snapshot = synced ? allocate_snapshot(tree.count) : nullptr;

  if (snapshot) {
    size_t parent = SIZE_MAX;
    for (size_t i = 0; i < tree.count; i++) {
      SourceTreeRow row = tree.rows[i];
      if (i && row.depth > tree.rows[i - 1].depth) {
        parent = i - 1;
      } else {
        while (parent != SIZE_MAX && tree.rows[parent].depth >= row.depth) parent = snapshot->rows[parent].parent;
      }

      const char *status = row_status(search, row);
      const char *separator = *status ? " · " : "";
      char *text;
      if (row.length > INT_MAX || asprintf(&text, "%.*s%s%s", (int)row.length, row.name, separator, status) < 0) {
        explorer_snapshot_destroy(snapshot);
        snapshot = nullptr;
        break;
      }
      snapshot->rows[i] = (ExplorerRow){ text, row.length, parent, row.source, row.directory };
    }
  }

  source_tree_destroy(&tree);
  if (snapshot && revision != search_registry_revision(search)) {
    explorer_snapshot_destroy(snapshot);
    return nullptr;
  }
  return snapshot;
}

static bool same_node(const ExplorerRow *a, const ExplorerRow *b) {
  return a->scope == b->scope && a->directory == b->directory && a->name_length == b->name_length && !memcmp(a->text, b->text, a->name_length);
}

static bool same_row(const ExplorerRow *a, const ExplorerRow *b) { return a->parent == b->parent && same_node(a, b); }

bool explorer_snapshot_equal(const ExplorerSnapshot *a, const ExplorerSnapshot *b) {
  if (a == b) return true;
  if (!a || !b || a->count != b->count) return false;
  for (size_t i = 0; i < a->count; i++) {
    if (!same_row(&a->rows[i], &b->rows[i]) || strcmp(a->rows[i].text, b->rows[i].text)) return false;
  }
  return true;
}

static ExplorerSnapshot *copy_snapshot(const ExplorerSnapshot *source) {
  ExplorerSnapshot *copy = allocate_snapshot(source->count);
  if (!copy) return nullptr;

  for (size_t i = 0; i < source->count; i++) {
    copy->rows[i] = source->rows[i];
    copy->rows[i].text = strdup(source->rows[i].text);
    if (!copy->rows[i].text) {
      explorer_snapshot_destroy(copy);
      return nullptr;
    }
  }
  return copy;
}

static void select_item(Rid tree, Rid item, void *context) {
  (void)tree;
  Explorer *explorer = context;
  if (item == R_INVALID_ID) return;

  const ExplorerRow *row = Rtree_item_get_user_handle(item);
  if (!row || row->directory || row->scope == explorer->scope) return;

  explorer->scope = row->scope;
  explorer->callback(EXPLORER_SELECT, explorer->scope, explorer->context);
}

static void reconnect(Rid button, void *context) {
  (void)button;
  Explorer *explorer = context;
  explorer->callback(EXPLORER_RECONNECT, explorer->scope, explorer->context);
}

static Rid add_child(Rid parent, Rid child) {
  if (child == R_INVALID_ID) return R_INVALID_ID;
  if (Rwidget_add_child(parent, child) != R_INVALID_ID) return child;
  Rwidget_destroy(child);
  return R_INVALID_ID;
}

Explorer *explorer_create(Rid workspace, ExplorerCallback callback, void *context) {
  Explorer *explorer = calloc(1, sizeof(*explorer));
  if (!explorer) return nullptr;

  explorer->pane = add_child(workspace, Rwidget_create(R_WIDGET_VBOX));
  if (explorer->pane == R_INVALID_ID) {
    free(explorer);
    return nullptr;
  }

  Rid header = add_child(explorer->pane, Rwidget_create(R_WIDGET_HBOX));
  if (header == R_INVALID_ID) goto fail;
  Rid heading = add_child(header, Rlabel_create("Sources"));
  Rid button = add_child(header, Rbutton_create("Reconnect"));
  explorer->tree = add_child(explorer->pane, Rwidget_create(R_WIDGET_TREE_VIEW));
  if (heading == R_INVALID_ID || button == R_INVALID_ID || explorer->tree == R_INVALID_ID) goto fail;

  explorer->visible = true;
  explorer->scope = SEARCH_ALL_SOURCES;
  explorer->callback = callback;
  explorer->context = context;

  Rslot_set_fill(explorer->pane, 0.22f);
  Rslot_set_padding(header, GUI_SPACE_CONTROL, 0, GUI_SPACE_CONTROL, GUI_SPACE_CONTROL);
  Rpanel_set_spacing(header, GUI_SPACE_CONTROL);
  Rslot_set_valign(heading, R_VALIGN_CENTER);
  Rslot_set_fill(heading, 1.0f);
  Rslot_set_fill(explorer->tree, 1.0f);
  Rbutton_set_clicked_callback(button, reconnect, explorer);
  Rtree_view_set_selection_changed_callback(explorer->tree, select_item, explorer);
  Rtree_view_set_activated_callback(explorer->tree, select_item, explorer);
  return explorer;

fail:
  Rwidget_destroy(explorer->pane);
  free(explorer);
  return nullptr;
}

void explorer_toggle(Explorer *explorer) {
  if (!explorer) return;
  explorer->visible = !explorer->visible;
  Rwidget_set_visibility(explorer->pane, explorer->visible ? R_VISIBLE : R_COLLAPSED);
}

void explorer_focus(Explorer *explorer) {
  if (!explorer) return;
  if (!explorer->visible) explorer_toggle(explorer);
  Rwidget_focus(explorer->tree);
}

void explorer_set_scope(Explorer *explorer, size_t scope) {
  if (!explorer) return;
  explorer->scope = scope;
  Rid item = R_INVALID_ID;
  if (explorer->snapshot) {
    for (size_t i = 0; i < explorer->snapshot->count; i++) {
      const ExplorerRow *row = &explorer->snapshot->rows[i];
      if (!row->directory && row->scope == scope) {
        item = explorer->items[i];
        break;
      }
    }
  }
  Rtree_view_set_selected_item(explorer->tree, item);
}

static bool same_tree(const ExplorerSnapshot *a, const ExplorerSnapshot *b) {
  if (!a || a->count != b->count) return false;
  for (size_t i = 0; i < a->count; i++) {
    if (!same_row(&a->rows[i], &b->rows[i])) return false;
  }
  return true;
}

static bool same_path(const ExplorerSnapshot *a, size_t i, const ExplorerSnapshot *b, size_t j) {
  while (i != SIZE_MAX && j != SIZE_MAX) {
    if (!same_node(&a->rows[i], &b->rows[j])) return false;
    i = a->rows[i].parent;
    j = b->rows[j].parent;
  }
  return i == j;
}

static void save_collapsed_branches(Explorer *explorer, const ExplorerSnapshot *next, bool *collapsed) {
  if (!explorer->snapshot) return;
  for (size_t i = 0; i < explorer->snapshot->count; i++) {
    Rid item = explorer->items[i];
    if (!Rtree_item_get_child_count(item) || Rtree_item_is_expanded(item)) continue;
    for (size_t j = 0; j < next->count; j++) {
      if (!same_path(explorer->snapshot, i, next, j)) continue;
      collapsed[j] = true;
      break;
    }
  }
}

void explorer_apply(Explorer *explorer, const ExplorerSnapshot *snapshot) {
  if (!explorer) return;
  if (!snapshot) {
    Rtree_view_clear_items(explorer->tree);
    explorer_snapshot_destroy(explorer->snapshot);
    free(explorer->items);
    explorer->snapshot = nullptr;
    explorer->items = nullptr;
    return;
  }
  if (same_tree(explorer->snapshot, snapshot)) {
    for (size_t i = 0; i < snapshot->count; i++) {
      Rid item = explorer->items[i];
      if (strcmp(Rtree_item_get_text(item), snapshot->rows[i].text)) Rtree_item_set_text(item, snapshot->rows[i].text);
    }
    return;
  }

  ExplorerSnapshot *copy = copy_snapshot(snapshot);
  Rid *items = calloc(snapshot->count, sizeof(*items));
  bool *collapsed = calloc(snapshot->count, sizeof(*collapsed));
  if (!copy || !items || !collapsed) {
    explorer_snapshot_destroy(copy);
    free(items);
    free(collapsed);
    return;
  }

  save_collapsed_branches(explorer, copy, collapsed);
  Rtree_view_clear_items(explorer->tree);
  explorer_snapshot_destroy(explorer->snapshot);
  free(explorer->items);
  explorer->snapshot = nullptr;
  explorer->items = nullptr;

  size_t i = 0;
  for (; i < copy->count; i++) {
    ExplorerRow *row = &copy->rows[i];
    Rid parent = row->parent == SIZE_MAX ? R_INVALID_ID : items[row->parent];
    items[i] = Rtree_view_add_item(explorer->tree, parent, row->text);
    if (items[i] == R_INVALID_ID) break;
    Rtree_item_set_user_handle(items[i], row);
    Rtree_item_set_expanded(items[i], !collapsed[i]);
  }
  free(collapsed);
  if (i != copy->count) {
    Rtree_view_clear_items(explorer->tree);
    explorer_snapshot_destroy(copy);
    free(items);
    return;
  }

  explorer->snapshot = copy;
  explorer->items = items;
  explorer_set_scope(explorer, explorer->scope);
}

void explorer_destroy(Explorer *explorer) {
  if (!explorer) return;
  explorer_snapshot_destroy(explorer->snapshot);
  free(explorer->items);
  free(explorer);
}
