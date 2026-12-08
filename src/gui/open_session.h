#pragma once

#include <Raven.h>
#include "log_viewer/app/options.h"

/*
 * Call on Raven's UI thread with zero inputs. Cancellation leaves Options
 * intact. Success installs owned inputs and a copy of docker_tail.
 */
bool gui_choose_inputs(Rid window, Options *options);

/* Release owned fields after the search closes. Only pass chosen inputs. */
void gui_release_chosen_inputs(Options *options);
