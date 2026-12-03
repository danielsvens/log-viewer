#include "open_session.h"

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
  Rlabel_set_text(chooser->status, "");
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
      Rlabel_set_text(chooser->status, "Choose a readable file or directory.");
      break;
    }

    if (!append_input(chooser, (InputSpec){ .kind = INPUT_PATH, .value = path }, path)) {
      Rlabel_set_text(chooser->status, "Unable to add this path.");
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
    Rlabel_set_text(chooser->status, "Enter a Docker container name or ID.");
    return;
  }

  char *label = nullptr;
  if (asprintf(&label, "Docker · %s", name) < 0 || !append_input(chooser, (InputSpec){ .kind = INPUT_DOCKER, .value = name }, label)) {
    Rlabel_set_text(chooser->status, "Unable to add this container.");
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
    Rlabel_set_text(chooser->status, "Enter a valid Kubernetes namespace.");
    return;
  }
  if (*context && (context[strspn(context, " \t")] == '\0' || strpbrk(context, "\r\n\t"))) {
    Rlabel_set_text(chooser->status, "Enter a Kubernetes context name.");
    return;
  }

  /* Use the same target and history validation as the command line. */
  char *argv[] = { "log-viewer", "--kube", (char *)target, "--kube-tail", (char *)Rtext_input_get_text(chooser->kube_tail) };
  Options parsed;
  if (options_parse(&parsed, 5, argv) != OPTIONS_RUN) {
    Rlabel_set_text(chooser->status, parsed.error[0] ? parsed.error : "Unable to add this target.");
    free(parsed.inputs);
    return;
  }

  InputSpec spec = parsed.inputs[0];
  spec.kube_namespace = *ns ? ns : nullptr;
  spec.kube_context = *context ? context : nullptr;
  if (append_input(chooser, spec, target)) Rtext_input_set_text(chooser->target, "");
  else Rlabel_set_text(chooser->status, "Unable to add this target.");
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
    Rlabel_set_text(chooser->status, "Add at least one source.");
    return;
  }

  const char *tail = Rtext_input_get_text(chooser->docker_tail);
  if (!*tail || (strcmp(tail, "all") && tail[strspn(tail, "0123456789")])) {
    Rlabel_set_text(chooser->status, "Docker history must be a nonnegative integer or all.");
    return;
  }

  char **paths = calloc(chosen->input_count, sizeof(*paths));
  char *docker_tail = strdup(tail);
  if (!paths || !docker_tail) {
    free(paths);
    free(docker_tail);
    Rlabel_set_text(chooser->status, "Unable to open these sources.");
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
  Rpanel_set_spacing(row, 8);
  return row;
}

static Rid add_button(Rid row, const char *text, RButtonClickedCallback callback, Chooser *chooser) {
  Rid button = Rwidget_add_child(row, Rbutton_create(text));
  Rbutton_set_clicked_callback(button, callback, chooser);
  return button;
}

static Rid add_field(Rid row, const char *label, const char *placeholder, const char *value) {
  Rwidget_add_child(row, Rlabel_create(label));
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
  Rborder_set_padding(border, 12, 12, 12, 12);
  Rid root = Rwidget_add_child(border, Rwidget_create(R_WIDGET_VBOX));
  Rpanel_set_spacing(root, 8);


  Rid local = add_row(root);
  chooser.files = add_button(local, "Add files…", browse, &chooser);
  chooser.folder = add_button(local, "Add directory…", browse, &chooser);

  Rid docker = add_row(root);
  chooser.container = add_field(docker, "Docker container", "Name or ID", nullptr);
  add_button(docker, "Add container", add_container, &chooser);
  chooser.docker_tail = add_field(add_row(root), "History for all Docker containers", "Lines or all", options->docker_tail ? options->docker_tail : "1000");

  Rid kube = add_row(root);
  chooser.target = add_field(kube, "Kubernetes target", "pod/name or deployment/name", nullptr);
  add_button(kube, "Add target", add_kube, &chooser);
  Rid config = add_row(root);
  chooser.context = add_field(config, "Context", "Current", nullptr);
  chooser.namespace_input = add_field(config, "Namespace", "Current", nullptr);
  chooser.kube_tail = add_field(add_row(root), "History for this target", "Lines or all", "1000");

  chooser.list = Rwidget_add_child(root, Rwidget_create(R_WIDGET_LIST_VIEW));
  Rslot_set_fill(chooser.list, 1);
  chooser.status = Rwidget_add_child(root, Rlabel_create(""));
  Rid actions = add_row(root);
  add_button(actions, "Remove selected", remove_selected, &chooser);
  add_button(actions, "Cancel", cancel, &chooser);
  add_button(actions, "Open sources", open_session, &chooser);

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
