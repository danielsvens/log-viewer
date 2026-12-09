#include "saved_query_store.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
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
  bool allocation_failed = query.allocation_failed;
  query_destroy(&query);
  errno = allocation_failed ? ENOMEM : 0;
  return valid;
}

static size_t index_of(const SavedQueryStore *store, uint64_t id) {
  size_t index = 0;
  while (index < store->count && store->items[index].id != id) index++;
  return index;
}

static bool read_store(const char *path, SavedQueryStore *store) {
  FILE *file = fopen(path, "rb");
  if (!file) return errno == ENOENT;

  int failure = EINVAL;
  char header[128], error[160];
  if (!fgets(header, sizeof(header), file) || strcmp(header, "log-viewer saved queries 1\n")) goto done;

  while (fgets(header, sizeof(header), file)) {
    SavedQuery item = { .revision = 1 };
    size_t name_length, length;
    int consumed = 0;
    errno = 0;
    if (!isdigit((unsigned char)*header) || sscanf(header, "%" SCNu64 " %zu %zu%n", &item.id, &name_length, &length, &consumed) != 3 || errno == ERANGE ||
        strcmp(header + consumed, "\n") || name_length >= sizeof(item.name) || length >= sizeof(item.expression))
      goto done;
    if (fread(item.name, 1, name_length, file) != name_length || fread(item.expression, 1, length, file) != length || fgetc(file) != '\n') goto done;
    if (!item.id || index_of(store, item.id) != store->count || strlen(item.name) != name_length || strlen(item.expression) != length) continue;
    if (!validate(item.name, item.expression, error, sizeof(error))) {
      if (errno != ENOMEM) continue;
      failure = ENOMEM;
      goto done;
    }

    SavedQuery *items = realloc(store->items, (store->count + 1) * sizeof(*items));
    if (!items) {
      failure = ENOMEM;
      goto done;
    }
    store->items = items;
    store->items[store->count++] = item;
  }
  failure = ferror(file) ? EIO : 0;

done:
  if (fclose(file) && !failure) failure = errno;
  errno = failure;
  return !failure;
}

void saved_query_store_load(SavedQueryStore *store) {
  char *path = config_path(false);
  if (!path) return;
  read_store(path, store);
  free(path);
}

static bool write_store(const char *path, const SavedQueryStore *store) {
  char *temporary;
  if (asprintf(&temporary, "%s.XXXXXX", path) < 0) return false;

  int fd = mkstemp(temporary);
  bool ok = false;
  if (fd >= 0) {
    FILE *file = fdopen(fd, "wb");
    if (file) {
      ok = fputs("log-viewer saved queries 1\n", file) >= 0;
      for (size_t i = 0; i < store->count && ok; i++) {
        const SavedQuery *item = &store->items[i];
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
  return ok;
}

static int lock_store(const char *path) {
  /* Lock a stable inode. The data file is replaced on every successful save. */
  char *lock;
  if (asprintf(&lock, "%s.lock", path) < 0) return -1;

  int fd = open(lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  free(lock);
  if (fd < 0) return -1;

  int result;
  do {
    result = flock(fd, LOCK_EX);
  } while (result < 0 && errno == EINTR);

  if (result == 0) return fd;
  int failure = errno;
  close(fd);
  errno = failure;
  return -1;
}

static bool same_definition(const SavedQuery *a, const SavedQuery *b) { return !strcmp(a->name, b->name) && !strcmp(a->expression, b->expression); }

static bool reconcile_revisions(SavedQueryStore *fresh, const SavedQueryStore *previous) {
  for (size_t i = 0; i < fresh->count; i++) {
    SavedQuery *item = &fresh->items[i];
    size_t index = index_of(previous, item->id);
    if (index == previous->count) continue;

    const SavedQuery *old = &previous->items[index];
    item->revision = old->revision;
    if (same_definition(item, old)) continue;
    if (item->revision == UINT64_MAX) {
      errno = EOVERFLOW;
      return false;
    }
    item->revision++;
  }
  return true;
}

static SavedQuerySaveResult save_locked(const char *path, SavedQueryStore *fresh, const SavedQueryStore *previous, SavedQuery *updated) {
  if (!read_store(path, fresh) || !reconcile_revisions(fresh, previous)) return SAVED_QUERY_ERROR;

  size_t index = index_of(fresh, updated->id);
  if (updated->id) {
    size_t expected = index_of(previous, updated->id);
    if (expected == previous->count || index == fresh->count || !same_definition(&fresh->items[index], &previous->items[expected])) return SAVED_QUERY_CONFLICT;
    if (fresh->items[index].revision == UINT64_MAX) {
      errno = EOVERFLOW;
      return SAVED_QUERY_ERROR;
    }
    updated->revision = fresh->items[index].revision + 1;
  } else {
    for (size_t i = 0; i < fresh->count; i++)
      if (fresh->items[i].id > updated->id) updated->id = fresh->items[i].id;
    if (updated->id == UINT64_MAX) {
      errno = EOVERFLOW;
      return SAVED_QUERY_ERROR;
    }
    updated->id++;
    SavedQuery *items = realloc(fresh->items, (fresh->count + 1) * sizeof(*items));
    if (!items) return SAVED_QUERY_ERROR;
    fresh->items = items;
    fresh->count++;
  }

  fresh->items[index] = *updated;
  return write_store(path, fresh) ? SAVED_QUERY_SAVED : SAVED_QUERY_ERROR;
}

SavedQuerySaveResult saved_query_store_save(SavedQueryStore *store, uint64_t id, const char *name, const char *expression, char *error, size_t error_size) {
  if (!validate(name, expression, error, error_size)) return SAVED_QUERY_ERROR;

  SavedQuery updated = { .id = id, .revision = 1 };
  snprintf(updated.name, sizeof(updated.name), "%s", name);
  snprintf(updated.expression, sizeof(updated.expression), "%s", expression);

  SavedQueryStore fresh = { 0 };
  char *path = config_path(true);
  int lock = path ? lock_store(path) : -1;
  SavedQuerySaveResult result = lock >= 0 ? save_locked(path, &fresh, store, &updated) : SAVED_QUERY_ERROR;
  int failure = errno;
  if (lock >= 0) close(lock);
  free(path);

  if (result == SAVED_QUERY_ERROR) {
    saved_query_store_destroy(&fresh);
    snprintf(error, error_size, "Unable to save query: %s", strerror(failure));
    return result;
  }

  saved_query_store_destroy(store);
  *store = fresh;
  if (result == SAVED_QUERY_CONFLICT)
    snprintf(error, error_size, "This query changed in another window. Copy your draft if needed, then cancel and reopen Edit to use the latest version.");
  return result;
}

void saved_query_store_destroy(SavedQueryStore *store) {
  free(store->items);
  *store = (SavedQueryStore){ 0 };
}
