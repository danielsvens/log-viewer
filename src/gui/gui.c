#include "workspace.h"
#include "open_session.h"
#include "log_viewer/app/session.h"

#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
  Search *search;
  Options chosen;
} GuiSession;

static volatile sig_atomic_t interrupted;

static void handle_signal(int number) {
  (void)number;
  interrupted = 1;
}

static void close_session(GuiSession *session) {
  search_close(session->search);
  gui_release_chosen_inputs(&session->chosen);
  *session = (GuiSession){ 0 };
}

static bool has_input_stream(void) {
  struct stat input, null_device;
  if (isatty(STDIN_FILENO) || fstat(STDIN_FILENO, &input)) return false;
  return !S_ISCHR(input.st_mode) || stat("/dev/null", &null_device) || input.st_rdev != null_device.st_rdev;
}

static void show_sources(Gui *gui, const Options *options, size_t count) {
  char name[256] = "";
  if (count > 1) snprintf(name, sizeof(name), "%zu sources", count);
  else if (count == 1) {
    const InputSpec *input = options->input_count ? &options->inputs[0] : nullptr;
    if (!input || (input->kind == INPUT_PATH && !strcmp(input->value, "-"))) {
      snprintf(name, sizeof(name), "Standard input");
    } else if (input->kind == INPUT_PATH) {
      size_t end = strlen(input->value);
      while (end > 1 && input->value[end - 1] == '/') end--;
      size_t start = end;
      while (start && input->value[start - 1] != '/') start--;
      if (start == end) start = 0;
      size_t length = end - start;
      if (length >= sizeof(name)) length = sizeof(name) - 1;
      snprintf(name, sizeof(name), "%.*s", (int)length, input->value + start);
    } else {
      snprintf(name, sizeof(name), "%s", input->value);
    }
  }
  workspace_present_sources(gui, count, name);
}

static void choose_sources(Gui *gui, GuiSession *pending, const char *docker_tail) {
  gui->select_sources = false;
  gui->choosing_sources = true;
  Options chosen = { .docker_tail = docker_tail };
  bool accepted = gui_choose_inputs(gui->window, &chosen);
  gui->choosing_sources = false;
  Rwidget_focus(gui->gear);
  if (!accepted) return;

  close_session(pending);
  Search *search;
  GuiTab *tab = tabs_active(gui->tabs);
  if (search_open_inputs(&search, chosen.inputs, chosen.input_count, chosen.docker_tail, tab->query, true) != SOURCE_OPENED) {
    snprintf(gui->error, sizeof(gui->error), "Unable to open sources: %s", strerror(errno));
    gui_release_chosen_inputs(&chosen);
    return;
  }
  *pending = (GuiSession){ .search = search, .chosen = chosen };
  snprintf(gui->error, sizeof(gui->error), "Opening selected sources…");
}

static void try_replace(Gui *gui, GuiSession *current, GuiSession *pending) {
  if (!pending->search) return;
  SearchStatus status = search_status(pending->search);
  if (status.error || status.connector_failed) {
    snprintf(gui->error, sizeof(gui->error), "Unable to open sources: %s", status.error ? strerror(status.error) : "source connection failed");
    close_session(pending);
    return;
  }
  if (status.connector_opening) return;

  Viewport *view = viewport_create(pending->search);
  if (!view) {
    snprintf(gui->error, sizeof(gui->error), "Unable to open sources: viewport allocation failed");
    close_session(pending);
    return;
  }

  viewport_destroy(gui->view);
  close_session(current);
  *current = *pending;
  *pending = (GuiSession){ 0 };
  gui->view = view;
  viewport_set_mapping(view, &gui->mapping);
  tabs_reset_sources(gui->tabs);
  explorer_snapshot_destroy(gui->sources);
  gui->sources = nullptr;
  explorer_apply(gui->explorer, nullptr);
  show_sources(gui, &current->chosen, current->chosen.input_count);
  workspace_sync_controls(gui);
  workspace_configure(gui);
}

static int start_workspace(const Options *options) {
  Query query = { 0 };
  if (!query_compile(&query, options->filter)) {
    fprintf(stderr, "%s\n", query.error);
    bool allocation_failed = query.allocation_failed;
    query_destroy(&query);
    return allocation_failed ? 1 : 2;
  }

  size_t count = options->input_count ? options->input_count : has_input_stream();
  GuiSession current = { 0 }, pending = { 0 };
  SourceOpenResult opened = count ? search_open_inputs(&current.search, options->inputs, options->input_count, options->docker_tail, query.text, true)
                                  : search_open_empty(&current.search, query.text);
  GuiTab initial = { .scope = SEARCH_ALL_SOURCES, .levels = options->levels, .follow = true, .selected = -1 };
  snprintf(initial.query, sizeof(initial.query), "%s", query.text);
  query_destroy(&query);
  if (opened != SOURCE_OPENED) {
    if (opened == SOURCE_INPUT_REQUIRED) fprintf(stderr, "Provide a log file or pipe: command | log-viewer-gui\n");
    else perror(options->path_count == 1 ? options->path : "Log inputs");
    return opened == SOURCE_INPUT_REQUIRED ? 2 : 1;
  }
  search_set_levels(current.search, initial.levels);

  if (!Rinit(R_BACKEND_VULKAN)) {
    close_session(&current);
    return 1;
  }
  log_style_apply();
  Gui gui = { .view = viewport_create(current.search) };
  bool built = gui.view && workspace_build(&gui, &initial);
  if (built) {
    show_sources(&gui, options, count);
    void (*previous_interrupt)(int) = signal(SIGINT, handle_signal);
    void (*previous_terminate)(int) = signal(SIGTERM, handle_signal);
    while (!interrupted && Rwait_frame(0.1) && Rwindow_is_valid(gui.window)) {
      if (gui.select_sources) choose_sources(&gui, &pending, current.chosen.docker_tail ? current.chosen.docker_tail : options->docker_tail);
      try_replace(&gui, &current, &pending);
      workspace_refresh(&gui);
    }
    signal(SIGINT, previous_interrupt);
    signal(SIGTERM, previous_terminate);
  }
  viewport_destroy(gui.view);
  close_session(&pending);
  close_session(&current);
  explorer_snapshot_destroy(gui.sources);
  inspector_destroy(gui.inspector);
  tabs_destroy(gui.tabs);
  Rshutdown();
  explorer_destroy(gui.explorer);
  saved_queries_destroy(gui.saved);
  return built ? 0 : 1;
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
  } else result = options.dump ? session_run(&options, nullptr) : start_workspace(&options);
  free(options.inputs);
  return result;
}
