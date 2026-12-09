#include "saved_query_store.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool ensure_directory(char *path) {
  for (char *part = path + 1; *part; part++) {
    if (*part != '/' || part[-1] == '/') continue;
    *part = 0;
    int result = mkdir(path, 0700);
    *part = '/';
    if (result && errno != EEXIST) return false;
  }
  return !mkdir(path, 0700) || errno == EEXIST;
}

static char *config_path(bool create) {
  const char *xdg = getenv("XDG_CONFIG_HOME");
  const char *home = getenv("HOME");
  char *base = nullptr, *directory = nullptr, *path = nullptr;

  if (xdg && *xdg == '/') base = strdup(xdg);
  else if (home && *home == '/') {
    if (asprintf(&base, "%s/.config", home) < 0) return nullptr;
  } else {
    errno = ENOENT;
    return nullptr;
  }

  if (!base) return nullptr;
  if (asprintf(&directory, "%s/log-viewer", base) < 0) {
    directory = nullptr;
    goto done;
  }
  if (create && !ensure_directory(directory)) goto done;
  if (asprintf(&path, "%s/saved-queries", directory) < 0) path = nullptr;

done:
  free(directory);
  free(base);
  return path;
}

static bool nonblank(const char *text) {
  while (isspace((unsigned char)*text)) text++;
  return *text != 0;
}

static bool validate(const char *name, const char *expression, char *error, size_t size) {
  if (!nonblank(name) || strlen(name) >= SAVED_QUERY_NAME_CAPACITY) {
    snprintf(error, size, "Enter a name of 1–%zu bytes", SAVED_QUERY_NAME_CAPACITY - 1);
    return false;
  }
  if (!nonblank(expression)) {
    snprintf(error, size, "Enter a query");
    return false;
  }

  Query query = { 0 };
  bool valid = query_compile(&query, expression);
  if (!valid) snprintf(error, size, "%s", query.error);
  query_destroy(&query);
  return valid;
}

static size_t index_of(const SavedQueryStore *store, uint64_t id) {
  size_t index = 0;
  while (index < store->count && store->items[index].id != id) index++;
  return index;
}

void saved_query_store_load(SavedQueryStore *store) {
  char *path = config_path(false);
  if (!path) return;
  FILE *file = fopen(path, "rb");
  free(path);
  if (!file) return;

  char header[128], error[160];
  if (!fgets(header, sizeof(header), file) || strcmp(header, "log-viewer saved queries 1\n")) goto done;

  while (fgets(header, sizeof(header), file)) {
    SavedQuery item = { .revision = 1 };
    size_t name_length, length;
    int consumed = 0;
    errno = 0;
    if (!isdigit((unsigned char)*header) || sscanf(header, "%" SCNu64 " %zu %zu%n", &item.id, &name_length, &length, &consumed) != 3 || errno == ERANGE ||
        strcmp(header + consumed, "\n") || name_length >= sizeof(item.name) || length >= sizeof(item.expression))
      break;
    if (fread(item.name, 1, name_length, file) != name_length || fread(item.expression, 1, length, file) != length || fgetc(file) != '\n') break;
    if (!item.id || index_of(store, item.id) != store->count || strlen(item.name) != name_length || strlen(item.expression) != length ||
        !validate(item.name, item.expression, error, sizeof(error)))
      continue;

    SavedQuery *items = realloc(store->items, (store->count + 1) * sizeof(*items));
    if (!items) break;
    store->items = items;
    store->items[store->count++] = item;
  }

done:
  fclose(file);
}

static bool write_store(const SavedQueryStore *store, size_t index, const SavedQuery *updated) {
  char *path = config_path(true), *temporary;
  if (!path) return false;
  if (asprintf(&temporary, "%s.XXXXXX", path) < 0) {
    free(path);
    return false;
  }

  int fd = mkstemp(temporary);
  bool ok = false;
  if (fd >= 0) {
    FILE *file = fdopen(fd, "wb");
    if (file) {
      ok = fputs("log-viewer saved queries 1\n", file) >= 0;
      size_t count = store->count + (index == store->count);
      for (size_t i = 0; i < count && ok; i++) {
        const SavedQuery *item = i == index ? updated : &store->items[i];
        ok = fprintf(file, "%" PRIu64 " %zu %zu\n%s%s\n", item->id, strlen(item->name), strlen(item->expression), item->name, item->expression) >= 0;
      }
      if (ok) ok = fflush(file) == 0 && fsync(fd) == 0;
      if (fclose(file)) ok = false;
      if (ok) ok = rename(temporary, path) == 0;
    } else close(fd);
    if (!ok) {
      int error = errno;
      unlink(temporary);
      errno = error;
    }
  }

  free(temporary);
  free(path);
  return ok;
}

bool saved_query_store_save(SavedQueryStore *store, uint64_t id, const char *name, const char *expression, char *error, size_t error_size) {
  if (!validate(name, expression, error, error_size)) return false;

  size_t index = index_of(store, id);
  SavedQuery updated = { .id = id, .revision = 1 };
  snprintf(updated.name, sizeof(updated.name), "%s", name);
  snprintf(updated.expression, sizeof(updated.expression), "%s", expression);

  if (id) {
    if (index == store->count || store->items[index].revision == UINT64_MAX) {
      snprintf(error, error_size, "Unable to update this saved query");
      return false;
    }
    updated.revision = store->items[index].revision + 1;
  } else {
    for (size_t i = 0; i < store->count; i++)
      if (store->items[i].id > updated.id) updated.id = store->items[i].id;
    if (updated.id == UINT64_MAX) {
      snprintf(error, error_size, "No available saved query IDs");
      return false;
    }
    updated.id++;
    SavedQuery *items = realloc(store->items, (store->count + 1) * sizeof(*items));
    if (!items) goto failure;
    store->items = items;
  }

  if (!write_store(store, index, &updated)) goto failure;
  store->items[index] = updated;
  if (!id) store->count++;
  return true;

failure:
  snprintf(error, error_size, "Unable to save query: %s", strerror(errno));
  return false;
}

void saved_query_store_destroy(SavedQueryStore *store) {
  free(store->items);
  *store = (SavedQueryStore){ 0 };
}
