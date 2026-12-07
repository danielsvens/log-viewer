#include "log_viewer/app/app.h"
#include "log_viewer/app/session.h"
#include "log_viewer/tui/tui.h"

int app_run(const Options *options) { return session_run(options, tui_run); }
