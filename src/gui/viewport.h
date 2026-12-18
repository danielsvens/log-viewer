#pragma once

#include "explorer.h"
#include "field_mapping.h"
#include "log_style.h"
#include "log_viewer/core/query.h"

typedef struct Viewport Viewport;

typedef struct {
  SearchStatus status;
  bool repaint;
  char *detail;
  ExplorerSnapshot *sources;
} ViewportUpdate;

Viewport *viewport_create(Search *search);
void viewport_destroy(Viewport *view);
void viewport_configure(Viewport *view, const char *expression, LogLevelMask levels, size_t scope, const SavedQueryPlan *plan);
void viewport_reconnect(Viewport *view, size_t scope);
void viewport_pause(Viewport *view, bool paused);
void viewport_inspect(Viewport *view, size_t row);

typedef enum { COLUMN_RECORD, COLUMN_LEVEL, COLUMN_SOURCE, COLUMN_DATA1, COLUMN_DATA2, COLUMN_MESSAGE } LogColumn;

void viewport_set_mapping(Viewport *view, const FieldMapping *mapping);
void viewport_pan(Viewport *view, size_t horizontal);
const char *viewport_cell(Viewport *view, size_t row, LogColumn column, LogCellStyle *style);
/* Transfers ownership of detail and sources to the UI thread. */
ViewportUpdate viewport_update(Viewport *view);
