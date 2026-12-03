#include "workspace.h"
#include "open_session.h"
#include "log_viewer/app/session.h"

#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

static int run_gui(Search *search, Query *query, const volatile sig_atomic_t *interrupted) {
  if (!Ris_initialized() && !Rinit(R_BACKEND_VULKAN)) return 1;
  Rtheme_apply(R_THEME_DARK);
  Gui gui = { .view = viewport_create(search) };
  GuiTab initial = { .scope = SEARCH_ALL_SOURCES, .levels = search_levels(search), .follow = true };
  snprintf(initial.query, sizeof(initial.query), "%s", query->text);
  bool built = gui.view && workspace_build(&gui, &initial);
  if (built) {
    while (!*interrupted && Rwait_frame(0.1)) workspace_refresh(&gui);
  }
  viewport_destroy(gui.view);
  explorer_snapshot_destroy(gui.sources);
  inspector_destroy(gui.inspector);
  tabs_destroy(gui.tabs);
  Rshutdown();
  explorer_destroy(gui.explorer);
  return built ? 0 : 1;
}

static bool has_input_stream(void) {
  struct stat input, null_device;
  if (isatty(STDIN_FILENO) || fstat(STDIN_FILENO, &input)) return false;
  return !S_ISCHR(input.st_mode) || stat("/dev/null", &null_device) || input.st_rdev != null_device.st_rdev;
}

static int start_session(Options *options) {
  if (options->input_count || options->dump || has_input_stream()) return session_run(options, run_gui);

  if (!Rinit(R_BACKEND_VULKAN)) return 1;
  Rtheme_apply(R_THEME_DARK);
  if (!gui_choose_inputs(options)) {
    Rshutdown();
    return 0;
  }

  int result = session_run(options, run_gui);
  if (Ris_initialized()) Rshutdown();
  gui_release_chosen_inputs(options);
  return result;
}

int main(int argc, char **argv) {
  setlocale(LC_ALL, "");
  Options options;
  OptionsResult parsed = options_parse(&options, argc, argv);
  int result = 0;
  if (parsed == OPTIONS_HELP) puts(options_usage());
  else if (parsed == OPTIONS_ERROR) {
    fprintf(stderr, "%s\n", options.error);
    result = 2;
  } else result = start_session(&options);
  free(options.inputs);
  return result;
}
