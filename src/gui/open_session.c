#include "open_session.h"
#include "spacing.h"

#include <Raven.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef struct {
  Options chosen;
  Rid window, list, status;
  Rid files, folder, container, target, context, namespace_input, docker_tail, kube_tail;
  bool accepted, cancelled;
} Chooser;

static void show_status(Chooser *chooser, const char *text) {
  Rlabel_set_text(chooser->status, text);
  Rwidget_set_visibility(chooser->status, *text ? R_VISIBLE : R_COLLAPSED);
}

static void free_input(InputSpec *input) {
  free((char *)input->value);
  free((char *)input->kube_context);
  free((char *)input->kube_namespace);
  free((char *)input->kube_tail);
}

void gui_release_chosen_inputs(Options *options) {
  for (size_t i = 0; i < options->input_count; i++) free_input(&options->inputs[i]);

  free(options->inputs);
  free(options->paths);
  free((char *)options->docker_tail);
  options->inputs = nullptr;
  options->input_count = 0;
  options->paths = nullptr;
  options->path = nullptr;
  options->path_count = 0;
  options->docker_tail = nullptr;
}

static bool append_input(Chooser *chooser, InputSpec spec, const char *label) {
  Options *chosen = &chooser->chosen;
  if (chosen->input_count >= INT_MAX) return false;

  InputSpec copy = {
    .kind = spec.kind,
    .value = strdup(spec.value),
    .kube_context = spec.kube_context ? strdup(spec.kube_context) : nullptr,
    .kube_namespace = spec.kube_namespace ? strdup(spec.kube_namespace) : nullptr,
    .kube_tail = spec.kube_tail ? strdup(spec.kube_tail) : nullptr,
  };

  if (!copy.value || (spec.kube_context && !copy.kube_context) || (spec.kube_namespace && !copy.kube_namespace) || (spec.kube_tail && !copy.kube_tail)) {
    free_input(&copy);
    return false;
  }

  InputSpec *inputs = reallocarray(chosen->inputs, chosen->input_count + 1, sizeof(*inputs));
  if (!inputs) {
    free_input(&copy);
    return false;
  }

  chosen->inputs = inputs;
  if (Rlist_view_add_item(chooser->list, label) < 0) {
    free_input(&copy);
    return false;
  }

  inputs[chosen->input_count++] = copy;
  show_status(chooser, "");
  return true;
}

static void browse(Rid button, void *data) {
  Chooser *chooser = data;
  bool files = button == chooser->files;
  RFileDialogDesc dialog = {
    .parent = chooser->window,
    .title = files ? "Add log files" : "Add log directory",
    .flags = R_FILE_DIALOG_RAVEN | (files ? R_FILE_DIALOG_MULTIPLE : 0),
  };

  const char *first = files ? Rfile_dialog_open(&dialog) : Rfile_dialog_select_folder(&dialog);
  if (!first || !Rwindow_is_valid(chooser->window)) return;

  int count = Rfile_dialog_get_result_count();
  for (int i = 0; i < count; i++) {
    const char *path = Rfile_dialog_get_result(i);
    struct stat info;
    if (!path || stat(path, &info) || (files ? !S_ISREG(info.st_mode) : !S_ISDIR(info.st_mode)) || access(path, files ? R_OK : R_OK | X_OK)) {
      show_status(chooser, "Choose a readable file or directory.");
      break;
    }

    if (!append_input(chooser, (InputSpec){ .kind = INPUT_PATH, .value = path }, path)) {
      show_status(chooser, "Unable to add this path.");
      break;
    }
  }
}

static void add_container(Rid button, void *data) {
  (void)button;
  Chooser *chooser = data;
  const char *name = Rtext_input_get_text(chooser->container);
  const char *alnum = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";

  if (!*name || !strchr(alnum, *name) || name[strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")]) {
    show_status(chooser, "Enter a Docker container name or ID.");
    return;
  }

  char *label = nullptr;
  if (asprintf(&label, "Docker · %s", name) < 0 || !append_input(chooser, (InputSpec){ .kind = INPUT_DOCKER, .value = name }, label)) {
    show_status(chooser, "Unable to add this container.");
  } else {
    Rtext_input_set_text(chooser->container, "");
  }
  free(label);
}

static void add_kube(Rid button, void *data) {
  (void)button;
  Chooser *chooser = data;
  const char *target = Rtext_input_get_text(chooser->target);
  const char *ns = Rtext_input_get_text(chooser->namespace_input);
  const char *context = Rtext_input_get_text(chooser->context);

  size_t length = strlen(ns);
  if (length && (length > 63 || *ns == '-' || ns[length - 1] == '-' || ns[strspn(ns, "abcdefghijklmnopqrstuvwxyz0123456789-")])) {
    show_status(chooser, "Enter a valid Kubernetes namespace.");
    return;
  }
  if (*context && (context[strspn(context, " \t")] == '\0' || strpbrk(context, "\r\n\t"))) {
    show_status(chooser, "Enter a Kubernetes context name.");
    return;
  }

  /* Use the same target and history validation as the command line. */
  char *argv[] = { "log-viewer", "--kube", (char *)target, "--kube-tail", (char *)Rtext_input_get_text(chooser->kube_tail) };
  Options parsed;
  if (options_parse(&parsed, 5, argv) != OPTIONS_RUN) {
    show_status(chooser, parsed.error[0] ? parsed.error : "Unable to add this target.");
    free(parsed.inputs);
    return;
  }

  InputSpec spec = parsed.inputs[0];
  spec.kube_namespace = *ns ? ns : nullptr;
  spec.kube_context = *context ? context : nullptr;
  if (append_input(chooser, spec, target)) Rtext_input_set_text(chooser->target, "");
  else show_status(chooser, "Unable to add this target.");
  free(parsed.inputs);
}

static void remove_selected(Rid button, void *data) {
  (void)button;
  Chooser *chooser = data;
  int row = Rlist_view_get_selected(chooser->list);
  if (row < 0) return;

  Options *chosen = &chooser->chosen;
  free_input(&chosen->inputs[row]);
  chosen->input_count--;
  memmove(chosen->inputs + row, chosen->inputs + row + 1, (chosen->input_count - (size_t)row) * sizeof(*chosen->inputs));
  Rlist_view_remove_item(chooser->list, row);
}

static void open_session(Rid button, void *data) {
  (void)button;
  Chooser *chooser = data;
  Options *chosen = &chooser->chosen;
  if (!chosen->input_count) {
    show_status(chooser, "Add at least one source.");
    return;
  }

  const char *tail = Rtext_input_get_text(chooser->docker_tail);
  if (!*tail || (strcmp(tail, "all") && tail[strspn(tail, "0123456789")])) {
    show_status(chooser, "Docker history must be a nonnegative integer or all.");
    return;
  }

  char **paths = calloc(chosen->input_count, sizeof(*paths));
  char *docker_tail = strdup(tail);
  if (!paths || !docker_tail) {
    free(paths);
    free(docker_tail);
    show_status(chooser, "Unable to open these sources.");
    return;
  }

  for (size_t i = 0; i < chosen->input_count; i++) {
    if (chosen->inputs[i].kind == INPUT_PATH) paths[chosen->path_count++] = (char *)chosen->inputs[i].value;
  }
  chosen->paths = paths;
  chosen->path = paths[0];
  chosen->docker_tail = docker_tail;
  chooser->accepted = true;
}

static void cancel(Rid button, void *data) {
  (void)button;
  ((Chooser *)data)->cancelled = true;
}

static Rid add_row(Rid root) {
  Rid row = Rwidget_add_child(root, Rwidget_create(R_WIDGET_HBOX));
  Rpanel_set_spacing(row, GUI_SPACE_CONTROL);
  return row;
}

static Rid add_button(Rid row, const char *text, RButtonClickedCallback callback, Chooser *chooser) {
  Rid button = Rwidget_add_child(row, Rbutton_create(text));
  Rbutton_set_clicked_callback(button, callback, chooser);
  return button;
}

static Rid add_field(Rid row, float label_width, const char *label, const char *placeholder, const char *value) {
  Rid caption = Rwidget_add_child(row, Rlabel_create(label));
  Rslot_set_valign(caption, R_VALIGN_CENTER);
  Rwidget_set_min_size(caption, label_width, 0);
  Rid input = Rwidget_add_child(row, Rwidget_create(R_WIDGET_TEXT_INPUT));
  Rslot_set_fill(input, 1);
  Rtext_input_set_placeholder(input, placeholder);
  if (value) Rtext_input_set_text(input, value);
  return input;
}

bool gui_choose_inputs(Options *options) {
  if (!options || options->input_count) return false;
  Chooser chooser = { .window = Rwindow_create("Open log sources", 740, 530, R_WINDOW_DEFAULT) };
  if (chooser.window == R_INVALID_ID) return false;

  Rwindow_set_min_size(chooser.window, 560, 420);
  Rid border = Rwidget_create(R_WIDGET_BORDER);
  Rwindow_set_content(chooser.window, border);
  Rborder_set_padding(border, GUI_SPACE_SECTION, GUI_SPACE_SECTION, GUI_SPACE_SECTION, GUI_SPACE_SECTION);
  Rid root = Rwidget_add_child(border, Rwidget_create(R_WIDGET_VBOX));
  Rpanel_set_spacing(root, GUI_SPACE_CONTROL);

  Rid local = add_row(root);
  chooser.files = add_button(local, "Add files…", browse, &chooser);
  chooser.folder = add_button(local, "Add directory…", browse, &chooser);

  constexpr float source_label_width = 132;
  constexpr float add_button_width = 106;
  Rid docker = add_row(root);
  Rslot_set_padding(docker, 0, GUI_SPACE_CONTROL, 0, 0);
  chooser.container = add_field(docker, source_label_width, "Docker container", "Name or ID", nullptr);
  Rwidget_set_min_size(add_button(docker, "Add container", add_container, &chooser), add_button_width, 0);
  chooser.docker_tail =
      add_field(add_row(root), source_label_width, "History per container", "Lines or all", options->docker_tail ? options->docker_tail : "1000");

  Rid kube = add_row(root);
  Rslot_set_padding(kube, 0, GUI_SPACE_CONTROL, 0, 0);
  chooser.target = add_field(kube, source_label_width, "Kubernetes target", "pod/name or deployment/name", nullptr);
  Rwidget_set_min_size(add_button(kube, "Add target", add_kube, &chooser), add_button_width, 0);
  Rid config = add_row(root);
  chooser.context = add_field(config, 0, "Context", "Current", nullptr);
  chooser.namespace_input = add_field(config, 0, "Namespace", "Current", nullptr);
  chooser.kube_tail = add_field(add_row(root), source_label_width, "History for this target", "Lines or all", "1000");

  Rid selection = Rwidget_add_child(root, Rlabel_create("Selected sources"));
  Rslot_set_padding(selection, 0, GUI_SPACE_CONTROL, 0, 0);
  chooser.list = Rwidget_add_child(root, Rwidget_create(R_WIDGET_LIST_VIEW));
  Rslot_set_fill(chooser.list, 1);
  chooser.status = Rwidget_add_child(root, Rlabel_create(""));
  Rlabel_set_wrap(chooser.status, R_TRUE);
  show_status(&chooser, "");
  Rid actions = add_row(root);
  Rbutton_set_style(add_button(actions, "Remove selected", remove_selected, &chooser), R_BUTTON_FLAT);
  Rslot_set_fill(Rwidget_add_child(actions, Rwidget_create(R_WIDGET_SPACER)), 1);
  add_button(actions, "Cancel", cancel, &chooser);
  Rbutton_set_style(add_button(actions, "Open sources", open_session, &chooser), R_BUTTON_PRIMARY);

  while (!chooser.accepted && !chooser.cancelled && Rwindow_is_valid(chooser.window) && Rwait_frame(-1)) {}
  if (Rwindow_is_valid(chooser.window)) Rwindow_destroy(chooser.window);

  if (!chooser.accepted) {
    gui_release_chosen_inputs(&chooser.chosen);
    return false;
  }

  free(options->inputs);
  options->inputs = chooser.chosen.inputs;
  options->input_count = chooser.chosen.input_count;
  options->path = chooser.chosen.path;
  options->paths = chooser.chosen.paths;
  options->path_count = chooser.chosen.path_count;
  options->docker_tail = chooser.chosen.docker_tail;
  return true;
}
