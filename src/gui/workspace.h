#pragma once

#include "explorer.h"
#include "inspector.h"
#include "tabs.h"
#include "saved_queries.h"
#include "viewport.h"

typedef struct {
  Viewport *view;
  FieldMapping mapping;
  Rid mapping_inputs[FIELD_MAPPING_COUNT], mapping_error;
  GuiTabs *tabs;
  Inspector *inspector;
  Explorer *explorer;
  SavedQueries *saved;
  Rid sidebar, sidebar_button;
  ExplorerSnapshot *sources;
  Rid window, table, input, follow, status_label, source_label, empty, gear, severity, severity_label;
  Rid popup, popup_anchor, popup_items[LOG_LEVEL_COUNT + 1];
  int popup_count;
  bool show_source, sidebar_visible, choosing_sources, select_sources, quit_requested, open_mapping;
  size_t input_count;
  bool paused, syncing, restore, pending_g, skip_slash, confirming, restore_scroll;
  int shown, first_painted;
  float table_width, table_height;
  LogCellStyle cell_style;
  char error[160], last_label[512];
} Gui;

void workspace_set_follow(Gui *gui, bool enabled);
void workspace_sync_controls(Gui *gui);
void workspace_configure(Gui *gui);
void workspace_reset_draft(Gui *gui);
void workspace_clear_filter(Rid widget, void *context);
void workspace_all_levels(Rid widget, void *context);
void workspace_source_action(ExplorerAction action, size_t scope, void *context);
void workspace_present_sources(Gui *gui, size_t count, const char *name);
void workspace_toggle_sidebar(Gui *gui);
void workspace_open_settings(Gui *gui);
bool workspace_popup_key(Gui *gui, RKey key, bool shift);
void workspace_help(Rid widget, void *context);
void workspace_move_selection(Gui *gui, int64_t destination, bool follow);
int workspace_key_event(Rid window, const REvent *event, void *context);
bool workspace_build(Gui *gui, const GuiTab *initial);
void workspace_refresh(Gui *gui);
