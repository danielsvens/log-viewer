#ifndef LOG_VIEWER_GUI_TABS_H
#define LOG_VIEWER_GUI_TABS_H

#include <Raven.h>
#include "log_viewer/core/query.h"

typedef struct {
  char query[QUERY_CAPACITY];
  char *draft;
  QuerySelection selections[QUERY_PLAN_LIMIT];
  size_t selection_count;
  LogLevelMask levels;
  size_t scope, horizontal;
  bool follow;
  int selected, top;
} GuiTab;

typedef struct GuiTabs GuiTabs;

/* UI thread only. Appends a row to parent. Creation does not call changed. */
GuiTabs *tabs_create(Rid parent, const GuiTab *initial, void (*changed)(void *), void *context);
/* The returned state belongs to this tab until it is closed. */
GuiTab *tabs_active(GuiTabs *tabs);
void tabs_new(GuiTabs *tabs);
void tabs_close(GuiTabs *tabs);
void tabs_cycle(GuiTabs *tabs, int delta);
void tabs_reset_sources(GuiTabs *tabs);
void tabs_destroy(GuiTabs *tabs);

#endif
