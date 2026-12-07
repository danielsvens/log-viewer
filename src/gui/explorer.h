#pragma once

#include <Raven.h>
#include "log_viewer/core/search.h"

typedef struct Explorer Explorer;
typedef struct ExplorerSnapshot ExplorerSnapshot;

typedef enum {
  EXPLORER_SELECT,
  EXPLORER_RECONNECT,
} ExplorerAction;

typedef void (*ExplorerCallback)(ExplorerAction action, size_t scope, void *context);

/* UI thread only. Raven owns the widgets. Destroy the explorer after Rshutdown(). */
Explorer *explorer_create(Rid workspace, ExplorerCallback callback, void *context);
void explorer_toggle(Explorer *explorer);
void explorer_focus(Explorer *explorer);
void explorer_set_scope(Explorer *explorer, size_t scope);
/* Borrows the snapshot for this call. */
void explorer_apply(Explorer *explorer, const ExplorerSnapshot *snapshot);
void explorer_destroy(Explorer *explorer);

/* Capture on the reader thread. A successful snapshot owns all its text and
 * can be used after Search closes. NULL means capture failed or should be retried. */
ExplorerSnapshot *explorer_snapshot_create(Search *search);
void explorer_snapshot_destroy(ExplorerSnapshot *snapshot);
bool explorer_snapshot_equal(const ExplorerSnapshot *a, const ExplorerSnapshot *b);
