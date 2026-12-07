#pragma once

#include "log_viewer/app/options.h"
#include "log_viewer/core/query.h"
#include "log_viewer/core/search.h"

#include <signal.h>

typedef int (*SessionFrontend)(Search *, Query *, const volatile sig_atomic_t *);
int session_run(const Options *options, SessionFrontend frontend);
