#ifndef LOG_VIEWER_GUI_INSPECTOR_H
#define LOG_VIEWER_GUI_INSPECTOR_H

#include <Raven.h>

typedef struct Inspector Inspector;

/* UI thread only. The panel starts collapsed inside parent (a VBox). */
Inspector *inspector_create(Rid parent, Rid log_table);
/* Copies the sanitized record supplied by the reader. The caller may release it on return. */
void inspector_show(Inspector *inspector, const char *record);
/* Forward key-down and text events before window-wide shortcuts or widget dispatch. */
bool inspector_handle_key(Inspector *inspector, Rid focused, const REvent *event);
void inspector_hide(Inspector *inspector);
void inspector_destroy(Inspector *inspector);

#endif
