#pragma once

#include "explorer.h"
#include "inspector.h"
#include "tabs.h"
#include "viewport.h"

typedef struct {
  Viewport *view;
  GuiTabs *tabs;
  Inspector *inspector;
  Explorer *explorer;
  ExplorerSnapshot *sources;
  Rid window, table, input, follow, pause, status_label, levels[LOG_LEVEL_COUNT];
  bool paused, syncing, restore, pending_g, skip_slash, confirming, restore_scroll;
  int shown, first_painted;
  LogCellStyle cell_style;
  char error[160], last_label[512];
} Gui;

void workspace_set_follow(Gui *gui, bool enabled);
void workspace_sync_controls(Gui *gui);
void workspace_configure(Gui *gui);
void workspace_clear_filter(Rid widget, void *context);
void workspace_follow_clicked(Rid widget, void *context);
void workspace_all_levels(Rid widget, void *context);
void workspace_source_action(ExplorerAction action, size_t scope, void *context);
void workspace_help(Rid widget, void *context);
void workspace_move_selection(Gui *gui, int64_t destination, bool follow);
int workspace_key_event(Rid window, const REvent *event, void *context);
bool workspace_build(Gui *gui, const GuiTab *initial);
void workspace_refresh(Gui *gui);
