#pragma once

#include "tabs.h"

typedef struct SavedQueries SavedQueries;

SavedQueries *saved_queries_create(Rid window, Rid sidebar, Rid root, Rid filter, GuiTabs *tabs, void (*changed)(void *), void *context);
void saved_queries_destroy(SavedQueries *saved);
void saved_queries_update(SavedQueries *saved);
void saved_queries_refresh(SavedQueries *saved);
void saved_queries_plan(const SavedQueries *saved, const GuiTab *tab, SavedQueryPlan *plan);
bool saved_queries_key(SavedQueries *saved, RKey key);
