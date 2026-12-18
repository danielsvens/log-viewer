#include "field_mapping.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static constexpr char MAPPING_HEADER[] = "log-viewer field mapping 1\n";

static char *path_for_mapping(bool create) {
  const char *base = getenv("XDG_CONFIG_HOME"), *home = getenv("HOME");
  char *dir = nullptr, *path = nullptr;
  if (!base || *base != '/') {
    if (!home || *home != '/' || asprintf(&dir, "%s/.config", home) < 0) return nullptr;
  } else dir = strdup(base);

  if (!dir) return nullptr;

  if (create) {
    for (char *p = dir + 1; *p; p++) {
      if (*p == '/') {
        *p = 0;
        if (mkdir(dir, 0700) && errno != EEXIST) {
          free(dir);
          return nullptr;
        }
        *p = '/';
      }
    }

    if (mkdir(dir, 0700) && errno != EEXIST) {
      free(dir);
      return nullptr;
    }
  }

  char *app = nullptr;
  if (asprintf(&app, "%s/log-viewer", dir) >= 0) {
    if ((!create || !mkdir(app, 0700) || errno == EEXIST) && asprintf(&path, "%s/field-mapping", app) < 0) path = nullptr;
    free(app);
  }

  free(dir);
  return path;
}

void field_mapping_load(FieldMapping *mapping) {
  *mapping = (FieldMapping){ 0 };
  char *path = path_for_mapping(false);

  FILE *file = path ? fopen(path, "r") : nullptr;
  free(path);

  if (!file) return;

  FieldMapping loaded = { 0 };
  char line[FIELD_PATH_SIZE + 2];
  bool valid = fgets(line, sizeof(line), file) && !strcmp(line, MAPPING_HEADER);

  for (size_t i = 0; valid && i < FIELD_MAPPING_COUNT; i++) {
    valid = fgets(line, sizeof(line), file) != nullptr;

    char *end = valid ? strchr(line, '\n') : nullptr;
    if (!end) {
      valid = false;
      break;
    }

    *end = 0;
    if (strlen(line) >= FIELD_PATH_SIZE) {
      valid = false;
      break;
    }

    strcpy(loaded.paths[i], line);
  }

  if (valid && fgetc(file) == EOF && !ferror(file)) *mapping = loaded;
  fclose(file);
}

bool field_mapping_save(const FieldMapping *mapping) {
  for (size_t i = 0; i < FIELD_MAPPING_COUNT; i++) {
    if (strnlen(mapping->paths[i], FIELD_PATH_SIZE) >= FIELD_PATH_SIZE || strpbrk(mapping->paths[i], "\r\n")) {
      errno = EINVAL;
      return false;
    }
  }

  char *path = path_for_mapping(true), *tmp = nullptr;
  if (!path) return false;
  if (asprintf(&tmp, "%s.XXXXXX", path) < 0) {
    free(path);
    return false;
  }

  int fd = mkstemp(tmp);
  bool ok = false;
  if (fd >= 0) {
    FILE *file = fdopen(fd, "w");
    if (file) {
      ok = fputs(MAPPING_HEADER, file) >= 0;
      for (size_t i = 0; ok && i < FIELD_MAPPING_COUNT; i++) ok = fprintf(file, "%s\n", mapping->paths[i]) >= 0;
      if (ok) ok = fflush(file) == 0 && fsync(fd) == 0;
      if (fclose(file)) ok = false;
      if (ok) ok = rename(tmp, path) == 0;
    } else close(fd);
    if (!ok) {
      int error = errno;
      unlink(tmp);
      errno = error;
    }
  }

  free(tmp);
  free(path);
  return ok;
}
