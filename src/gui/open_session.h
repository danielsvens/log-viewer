#pragma once

#include "log_viewer/app/options.h"

/*
 * Call on Raven's UI thread after options_parse returned OPTIONS_RUN with zero
 * inputs. Cancellation leaves Options intact, including its parser-owned array.
 * Success frees that array and installs owned inputs, their strings, a paths
 * index (path and paths[i] alias input values), and a copy of docker_tail.
 * Other fields retain their original ownership, including the borrowed filter.
 */
bool gui_choose_inputs(Options *options);

/* After successful selection, call once in place of free(options->inputs).
 * Clears the owned fields. Never pass a populated CLI-parsed Options here. */
void gui_release_chosen_inputs(Options *options);
