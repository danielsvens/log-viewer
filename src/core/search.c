#include "log_viewer/core/search.h"
#include "log_viewer/core/query.h"
#include "log_viewer/core/source_set.h"
#include "log_viewer/core/kube.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static constexpr size_t SEARCH_BATCH = 8192;
static constexpr size_t RESULTS_PER_PAGE = 65536;

static constexpr size_t SEARCH_CACHE_BYTES = 8 * 1024 * 1024;
static constexpr size_t SEARCH_CACHE_ENTRIES = 8;

typedef struct {
  char expression[QUERY_CAPACITY];
  QuerySelection selections[QUERY_PLAN_LIMIT];
  size_t selection_count, source, matches, scanned;
  LogLevelMask levels;
  uint64_t epoch, used;
  size_t *ids;
  bool valid, all;
} SearchSnapshot;

struct Search {
  pthread_mutex_t mutex;
  pthread_cond_t wake;
  pthread_t thread;
  bool started, follow_file, all;
  atomic_bool stop;
  atomic_uint_fast64_t requested;
  uint64_t published;
  size_t requested_source;
  LogLevelMask requested_levels;
  char expression[QUERY_CAPACITY];
  SavedQueryPlan plan;
  SourceSet sources;
  LogStore store;
  size_t **results, result_pages, result_capacity, matches, scanned;
  int error;
  SearchSnapshot cache[SEARCH_CACHE_ENTRIES], preview;
  size_t cache_bytes, reused;
  uint64_t history_epoch, cache_clock, preview_revision;
};

static const SourceGroup *scope_group(const SourceSet *sources, size_t scope) {
  if (scope < SOURCE_GROUP_BASE || scope == SEARCH_ALL_SOURCES) return nullptr;

  size_t group = scope - SOURCE_GROUP_BASE;

  return group < sources->group_count ? &sources->groups[group] : nullptr;
}

static bool scope_exists(const SourceSet *sources, size_t scope) {
  return scope == SEARCH_ALL_SOURCES || scope < sources->count || scope_group(sources, scope) != nullptr;
}

static size_t result_id(const Search *search, size_t index) {
  return search->all ? index : search->results[index / RESULTS_PER_PAGE][index % RESULTS_PER_PAGE];
}

static bool has_preview(const Search *search) { return search->preview.valid && search->preview_revision == atomic_load(&search->requested); }

static size_t view_result_id(const Search *search, size_t index) {
  if (!has_preview(search)) return result_id(search, index);

  return search->preview.all ? index : search->preview.ids[index];
}

static void snapshot_destroy(SearchSnapshot *snapshot) {
  free(snapshot->ids);
  *snapshot = (SearchSnapshot){ 0 };
}

static size_t snapshot_bytes(const SearchSnapshot *snapshot) { return snapshot->all ? 0 : snapshot->matches * sizeof(size_t); }

static void evict_snapshot(Search *search, size_t index) {
  search->cache_bytes -= snapshot_bytes(&search->cache[index]);
  snapshot_destroy(&search->cache[index]);
}

static bool
same_snapshot(const SearchSnapshot *snapshot, const char *expression, size_t source, LogLevelMask levels, const QuerySelection *selections, size_t count) {
  if (!snapshot->valid || snapshot->source != source || snapshot->levels != levels || snapshot->selection_count != count ||
      strcmp(snapshot->expression, expression))
    return false;

  for (size_t i = 0; i < count; i++) {
    QuerySelection a = snapshot->selections[i], b = selections[i];
    if (a.id != b.id || a.revision != b.revision || a.mode != b.mode) return false;
  }

  return true;
}

/* Cache failure is optional: keep searching normally rather than failing the application. */
static void cache_current(Search *search) {
  SearchSnapshot snapshot = { 0 };
  bool preview = has_preview(search);

  if (!preview && search->published != atomic_load(&search->requested)) return;

  if (preview) snapshot = search->preview;
  else {
    if (!search->all && search->matches > SEARCH_CACHE_BYTES / sizeof(size_t)) return;

    snapshot = (SearchSnapshot){ .source = search->requested_source,
                                 .levels = search->requested_levels,
                                 .matches = search->matches,
                                 .scanned = search->scanned,
                                 .epoch = search->history_epoch,
                                 .all = search->all,
                                 .valid = true };
    memcpy(snapshot.expression, search->expression, sizeof(snapshot.expression));
    snapshot.selection_count = search->plan.count;
    memcpy(snapshot.selections, search->plan.selections, snapshot.selection_count * sizeof(*snapshot.selections));
  }

  size_t bytes = snapshot_bytes(&snapshot);

  for (size_t i = 0; i < SEARCH_CACHE_ENTRIES; i++) {
    if (same_snapshot(&search->cache[i], snapshot.expression, snapshot.source, snapshot.levels, snapshot.selections, snapshot.selection_count))
      evict_snapshot(search, i);
  }

  size_t slot = SEARCH_CACHE_ENTRIES;

  while (slot == SEARCH_CACHE_ENTRIES || search->cache_bytes > SEARCH_CACHE_BYTES - bytes) {
    size_t oldest = 0;

    for (size_t i = 0; i < SEARCH_CACHE_ENTRIES; i++) {
      if (!search->cache[i].valid) slot = i;
      else if (!search->cache[oldest].valid || search->cache[i].used < search->cache[oldest].used) oldest = i;
    }

    if (slot != SEARCH_CACHE_ENTRIES && search->cache_bytes <= SEARCH_CACHE_BYTES - bytes) break;

    evict_snapshot(search, oldest);
    slot = oldest;
  }

  if (!preview && bytes) {
    snapshot.ids = malloc(bytes);

    if (!snapshot.ids) return;

    for (size_t i = 0; i < snapshot.matches; i++) snapshot.ids[i] = result_id(search, i);
  }

  snapshot.used = ++search->cache_clock;
  search->cache[slot] = snapshot;
  search->cache_bytes += bytes;

  if (preview) search->preview = (SearchSnapshot){ 0 };
}

static void restore_preview(Search *search) {
  snapshot_destroy(&search->preview);

  for (size_t i = 0; i < SEARCH_CACHE_ENTRIES; i++) {
    if (!same_snapshot(&search->cache[i], search->expression, search->requested_source, search->requested_levels, search->plan.selections, search->plan.count))
      continue;

    search->preview = search->cache[i];
    search->cache_bytes -= snapshot_bytes(&search->preview);
    search->cache[i] = (SearchSnapshot){ 0 };
    search->preview_revision = atomic_load(&search->requested);
    break;
  }
}

static void finish_preview(Search *search) {
  if (search->published == atomic_load(&search->requested) && search->scanned == search->store.count && !search->sources.loading) {
    snapshot_destroy(&search->preview);
  }
}

static size_t view_lower_bound(const Search *search, size_t id) {
  size_t low = 0, high = has_preview(search) ? search->preview.matches : search->matches;

  while (low < high) {
    size_t middle = low + (high - low) / 2;

    if (view_result_id(search, middle) < id) low = middle + 1;
    else high = middle;
  }

  return low;
}

static size_t lower_bound(const Search *search, size_t id) {
  size_t low = 0, high = search->matches;

  while (low < high) {
    size_t middle = low + (high - low) / 2;

    if (result_id(search, middle) < id) low = middle + 1;
    else high = middle;
  }

  return low;
}

static bool append_result(Search *search, size_t id) {
  size_t page = search->matches / RESULTS_PER_PAGE;

  if (page == search->result_pages) {
    if (page == search->result_capacity) {
      size_t capacity = search->result_capacity ? search->result_capacity * 2 : 16;

      if (capacity > SIZE_MAX / sizeof(size_t *)) {
        errno = ENOMEM;
        return false;
      }

      size_t **pages = realloc(search->results, capacity * sizeof(*pages));

      if (!pages) return false;

      search->results = pages;
      search->result_capacity = capacity;
    }

    size_t *ids = malloc(RESULTS_PER_PAGE * sizeof(*ids));

    if (!ids) return false;

    search->results[search->result_pages++] = ids;
  }

  search->results[page][search->matches++ % RESULTS_PER_PAGE] = id;

  return true;
}

static void wait_for_work(Search *search) {
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);

  until.tv_nsec += 20 * 1000 * 1000;

  if (until.tv_nsec >= 1000000000) {
    until.tv_sec++;
    until.tv_nsec -= 1000000000;
  }

  pthread_cond_timedwait(&search->wake, &search->mutex, &until);
}

static QueryResult
match_record(Search *search, uint64_t revision, const Query *query, RecordLocation location, RecordReader *reader, QueryScratch *scratch, LogLevelMask levels) {
  if (levels != LOG_LEVELS_ALL || query->kind != QUERY_TEXT || location.length <= SOURCE_READ_BYTES) {
    const char *text;
    int read = record_reader_get(reader, location, &text);

    if (read < 0) return QUERY_FAILURE;

    return read ? query_match_filtered_span(query, text, (size_t)location.length, scratch, levels) : QUERY_NO_MATCH;
  }

  if (!location.available) return QUERY_NO_MATCH;

  QueryStream stream = { 0 };
  uint64_t remaining = location.length;

  while (remaining) {
    if (atomic_load(&search->stop) || revision != atomic_load(&search->requested)) return QUERY_NO_MATCH;

    location.length = remaining > SOURCE_READ_BYTES ? SOURCE_READ_BYTES : remaining;

    const char *text;
    int read = record_reader_get(reader, location, &text);

    if (read < 0) return QUERY_FAILURE;
    if (!read) return QUERY_NO_MATCH;

    QueryResult result = query_match_text_chunk(query, text, (size_t)location.length, &stream, scratch);

    if (result != QUERY_NO_MATCH) return result;

    remaining -= location.length;
    location.offset += location.length;
  }

  return QUERY_NO_MATCH;
}

static QueryResult match_plan_record(
    const Query *query, const QueryPredicate *predicates, size_t count, RecordLocation location, RecordReader *reader, QueryScratch *scratch,
    LogLevelMask levels
) {
  const char *text;
  int read = record_reader_get(reader, location, &text);
  if (read < 0) return QUERY_FAILURE;
  if (!read) return QUERY_NO_MATCH;
  return query_match_plan(query, predicates, count, text, (size_t)location.length, scratch, levels);
}

static void destroy_predicates(Query *queries, size_t count) {
  for (size_t i = 0; i < count; i++) query_destroy(&queries[i]);
  free(queries);
}

static void *search_worker(void *context) {
  Search *search = context;

  Query query = { 0 };
  Query *saved = nullptr;
  QueryPredicate predicates[QUERY_PLAN_LIMIT];
  size_t predicate_count = 0;
  bool invalid_plan = false;
  QueryScratch scratch = { 0 };
  RecordReader reader = { 0 };

  uint64_t revision = 0;
  size_t scanned = 0, selected_source = SEARCH_ALL_SOURCES;
  bool unfiltered = false;
  LogLevelMask levels = LOG_LEVELS_ALL;

  while (!atomic_load(&search->stop)) {
    pthread_mutex_lock(&search->mutex);

    uint64_t requested = atomic_load(&search->requested);

    if (requested != revision) {
      char expression[QUERY_CAPACITY];
      memcpy(expression, search->expression, sizeof(expression));
      size_t source = search->requested_source;
      LogLevelMask requested_levels = search->requested_levels;

      SavedQueryPlan plan;
      plan.count = search->plan.count;
      memcpy(plan.selections, search->plan.selections, plan.count * sizeof(*plan.selections));
      memcpy(plan.expressions, search->plan.expressions, plan.count * sizeof(*plan.expressions));

      pthread_mutex_unlock(&search->mutex);
      query_compile(&query, expression);
      destroy_predicates(saved, predicate_count);
      saved = plan.count ? calloc(plan.count, sizeof(*saved)) : nullptr;
      predicate_count = saved ? plan.count : 0;
      bool allocation_failed = query.allocation_failed || (plan.count && !saved);
      invalid_plan = false;
      for (size_t i = 0; i < predicate_count; i++) {
        if (!query_compile(&saved[i], plan.expressions[i])) invalid_plan = true;
        allocation_failed |= saved[i].allocation_failed;
        predicates[i] = (QueryPredicate){ &saved[i], plan.selections[i].mode };
      }

      pthread_mutex_lock(&search->mutex);

      if (requested != atomic_load(&search->requested)) {
        pthread_mutex_unlock(&search->mutex);
        continue;
      }

      if (allocation_failed) {
        search->error = ENOMEM;
        pthread_mutex_unlock(&search->mutex);
        break;
      }

      selected_source = source;
      levels = requested_levels;
      revision = requested;
      scanned = 0;
      search->reused = 0;

      search->published = revision;
      search->matches = search->scanned = 0;
      unfiltered = !predicate_count && query.kind == QUERY_TEXT && !*query.error && !query.term_count;
      search->all = selected_source == SEARCH_ALL_SOURCES && unfiltered && levels == LOG_LEVELS_ALL;

      if (has_preview(search) && search->preview.epoch == search->history_epoch && search->preview.scanned <= search->store.count) {
        SearchSnapshot *snapshot = &search->preview;

        if (!snapshot->all) {
          for (size_t i = 0; i < snapshot->matches; i++) {
            if (!append_result(search, snapshot->ids[i])) {
              search->error = errno ? errno : ENOMEM;
              break;
            }
          }
        } else search->matches = snapshot->matches;

        scanned = search->scanned = search->reused = snapshot->scanned;
        reader.length = 0;
      }

      if (search->error) {
        pthread_mutex_unlock(&search->mutex);
        break;
      }
    }

    size_t before = search->store.count;
    size_t changed;
    size_t registry_before = search->sources.revision;
    bool ingested = source_set_poll(&search->sources, &search->store, search->follow_file, &changed);

    if (!ingested) {
      search->error = errno ? errno : EIO;
      pthread_mutex_unlock(&search->mutex);
      break;
    }

    if (registry_before != search->sources.revision) {
      search->history_epoch++;
      for (size_t i = 0; i < SEARCH_CACHE_ENTRIES; i++)
        if (search->cache[i].valid && search->cache[i].source >= SOURCE_GROUP_BASE && search->cache[i].source != SEARCH_ALL_SOURCES) evict_snapshot(search, i);
      if (search->preview.valid && search->preview.source >= SOURCE_GROUP_BASE && search->preview.source != SEARCH_ALL_SOURCES)
        snapshot_destroy(&search->preview);
      if (selected_source >= SOURCE_GROUP_BASE && selected_source != SEARCH_ALL_SOURCES) changed = 0;
    }
    if (changed < before) search->history_epoch++;

    if (changed < scanned) {
      scanned = search->scanned = changed;
      search->matches = search->all ? changed : lower_bound(search, changed);
      reader.length = 0;
    }

    size_t count = search->store.count;
    bool idle =
        changed == SIZE_MAX && scanned == count && revision == atomic_load(&search->requested) && search->sources.cycle_complete && !search->sources.loading;

    if (!levels || search->all || *query.error || invalid_plan) {
      search->matches = search->all ? count : 0;
      scanned = count;
      search->scanned = count;

      finish_preview(search);

      if (idle) wait_for_work(search);

      pthread_mutex_unlock(&search->mutex);
      continue;
    }

    pthread_mutex_unlock(&search->mutex);

    size_t ids[SEARCH_BATCH], matched = 0, processed = 0;
    int error = 0;

    while (scanned < count && processed++ < SEARCH_BATCH && revision == atomic_load(&search->requested) && !atomic_load(&search->stop)) {
      RecordLocation location;
      log_store_location(&search->store, scanned, &location);

      QueryResult result = QUERY_NO_MATCH;

      if (source_set_contains(&search->sources, selected_source, location.source_id)) {
        if (unfiltered && levels == LOG_LEVELS_ALL) result = QUERY_MATCH;
        else if (predicate_count) result = match_plan_record(&query, predicates, predicate_count, location, &reader, &scratch, levels);
        else result = match_record(search, revision, &query, location, &reader, &scratch, levels);
      }

      if (result == QUERY_FAILURE) {
        error = errno;
        break;
      }

      if (result == QUERY_MATCH) ids[matched++] = scanned;
      scanned++;
    }

    pthread_mutex_lock(&search->mutex);

    if (revision == atomic_load(&search->requested)) {
      for (size_t i = 0; i < matched && !error; i++)
        if (!append_result(search, ids[i])) error = errno;

      search->scanned = scanned;
      finish_preview(search);
      if (error) search->error = error;
    } else error = 0;
    if (idle && !error) wait_for_work(search);

    pthread_mutex_unlock(&search->mutex);

    if (error) break;
  }

  record_reader_destroy(&reader);
  query_scratch_destroy(&scratch);
  query_destroy(&query);
  destroy_predicates(saved, predicate_count);

  return nullptr;
}

static SourceOpenResult open_inputs(
    Search **output, const char *const *paths, const InputSpec *inputs, size_t count, const char *tail, const char *expression, bool follow, bool empty
) {
  *output = nullptr;

  Search *search = calloc(1, sizeof(*search));

  if (!search) return SOURCE_OPEN_ERROR;

  search->requested_source = SEARCH_ALL_SOURCES;
  search->requested_levels = LOG_LEVELS_ALL;
  atomic_init(&search->stop, false);
  atomic_init(&search->requested, 1);

  int error = pthread_mutex_init(&search->mutex, nullptr);

  if (error) {
    free(search);
    errno = error;
    return SOURCE_OPEN_ERROR;
  }

  error = pthread_cond_init(&search->wake, nullptr);

  if (error) {
    pthread_mutex_destroy(&search->mutex);
    free(search);
    errno = error;
    return SOURCE_OPEN_ERROR;
  }

  SourceOpenResult opened = SOURCE_OPENED;
  if (empty) search->sources.eof = true;
  else if (inputs) opened = source_set_open_inputs(&search->sources, inputs, count, tail);
  else opened = source_set_open(&search->sources, paths, count);

  if (opened != SOURCE_OPENED) {
    int saved = errno;
    search_close(search);
    errno = saved;
    return opened;
  }

  log_store_init(&search->store);
  snprintf(search->expression, sizeof(search->expression), "%s", expression);
  search->follow_file = follow;

  error = pthread_create(&search->thread, nullptr, search_worker, search);

  if (error) {
    search_close(search);
    errno = error;
    return SOURCE_OPEN_ERROR;
  }

  search->started = true;
  *output = search;

  return SOURCE_OPENED;
}

SourceOpenResult search_open_empty(Search **output, const char *expression) {
  return open_inputs(output, nullptr, nullptr, 0, nullptr, expression, false, true);
}

SourceOpenResult search_open_paths(Search **output, const char *const *paths, size_t count, const char *expression, bool follow) {
  return open_inputs(output, paths, nullptr, count, "1000", expression, follow, false);
}

SourceOpenResult search_open_inputs(Search **output, const InputSpec *inputs, size_t count, const char *tail, const char *expression, bool follow) {
  return open_inputs(output, nullptr, inputs, count, tail, expression, follow, false);
}

void search_reconnect(Search *search) {
  pthread_mutex_lock(&search->mutex);
  kube_refresh(&search->sources, search->requested_source);
  for (size_t i = 0; i < search->sources.count; i++) {
    LogSource *source = &search->sources.entries[i].source;
    if (!source_set_contains(&search->sources, search->requested_source, i)) continue;
    if (source->managed && (source->connection == CONNECTION_ERROR || source->connection == CONNECTION_STOPPED)) source->reconnect = true;
  }
  pthread_cond_signal(&search->wake);
  pthread_mutex_unlock(&search->mutex);
}

static const char *connection_status(const LogSource *source) {
  if (!source->managed) return "";

  if (source->replayed) {
    switch (source->connection) {
    case CONNECTION_ERROR:
      return "error; history replayed, duplicates possible";
    case CONNECTION_STOPPED:
      return "stopped; history replayed, duplicates possible";
    default:
      return "history replayed, duplicates possible";
    }
  }

  if (source->kube && source->connection == CONNECTION_ERROR && *source->kube_error) return source->kube_error;

  switch (source->connection) {
  case CONNECTION_PENDING:
    return "connecting";
  case CONNECTION_RESOLVING:
    return "resolving";
  case CONNECTION_RUNNING:
    return "following";
  case CONNECTION_STOPPED:
    return "stopped; R reconnect";
  case CONNECTION_ERROR:
    return "error; R reconnect";
  }

  return "";
}

const char *search_source_status(Search *search, size_t id) {
  static _Thread_local char status_copy[512];
  const char *status = "";
  pthread_mutex_lock(&search->mutex);

  const SourceGroup *group = scope_group(&search->sources, id);

  if (group) status = group->status;
  if (id < search->sources.count) status = connection_status(&search->sources.entries[id].source);

  snprintf(status_copy, sizeof(status_copy), "%s", status);
  pthread_mutex_unlock(&search->mutex);

  return status_copy;
}

SourceOpenResult search_open(Search **output, const char *path, const char *expression, bool follow) {
  return search_open_paths(output, &path, path ? 1 : 0, expression, follow);
}

void search_close(Search *search) {
  if (!search) return;

  atomic_store(&search->stop, true);
  pthread_mutex_lock(&search->mutex);
  pthread_cond_signal(&search->wake);
  pthread_mutex_unlock(&search->mutex);

  if (search->started) pthread_join(search->thread, nullptr);

  source_set_close(&search->sources);
  log_store_destroy(&search->store);

  for (size_t i = 0; i < search->result_pages; i++) free(search->results[i]);

  free(search->results);
  snapshot_destroy(&search->preview);
  for (size_t i = 0; i < SEARCH_CACHE_ENTRIES; i++) snapshot_destroy(&search->cache[i]);

  pthread_cond_destroy(&search->wake);
  pthread_mutex_destroy(&search->mutex);

  free(search);
}

void search_request(Search *search, const char *expression) {
  pthread_mutex_lock(&search->mutex);
  snapshot_destroy(&search->preview);

  snprintf(search->expression, sizeof(search->expression), "%s", expression);
  atomic_fetch_add(&search->requested, 1);

  pthread_cond_signal(&search->wake);
  pthread_mutex_unlock(&search->mutex);
}

void search_configure(Search *search, const char *expression, size_t source, LogLevelMask levels) {
  search_configure_plan(search, expression, source, levels, nullptr);
}

void search_configure_plan(Search *search, const char *expression, size_t source, LogLevelMask levels, const SavedQueryPlan *plan) {
  pthread_mutex_lock(&search->mutex);
  cache_current(search);

  search->plan.count = plan && plan->count <= QUERY_PLAN_LIMIT ? plan->count : 0;
  if (search->plan.count) {
    memcpy(search->plan.selections, plan->selections, plan->count * sizeof(*plan->selections));
    memcpy(search->plan.expressions, plan->expressions, plan->count * sizeof(*plan->expressions));
  }

  snprintf(search->expression, sizeof(search->expression), "%s", expression);
  search->requested_source = scope_exists(&search->sources, source) ? source : SEARCH_ALL_SOURCES;
  search->requested_levels = levels & LOG_LEVELS_ALL;
  atomic_fetch_add(&search->requested, 1);

  restore_preview(search);

  pthread_cond_signal(&search->wake);
  pthread_mutex_unlock(&search->mutex);
}

LogLevelMask search_levels(Search *search) {
  pthread_mutex_lock(&search->mutex);
  LogLevelMask levels = search->requested_levels;
  pthread_mutex_unlock(&search->mutex);

  return levels;
}

void search_set_levels(Search *search, LogLevelMask levels) {
  levels &= LOG_LEVELS_ALL;
  pthread_mutex_lock(&search->mutex);

  if (levels != search->requested_levels) {
    snapshot_destroy(&search->preview);
    search->requested_levels = levels;
    atomic_fetch_add(&search->requested, 1);
    pthread_cond_signal(&search->wake);
  }

  pthread_mutex_unlock(&search->mutex);
}

size_t search_source_count(Search *search) {
  pthread_mutex_lock(&search->mutex);
  size_t count = search->sources.count;
  pthread_mutex_unlock(&search->mutex);

  return count;
}

const char *search_source_name(Search *search, size_t source) {
  const char *name = nullptr;
  pthread_mutex_lock(&search->mutex);

  const SourceGroup *group = scope_group(&search->sources, source);

  if (group) name = group->name;
  if (source < search->sources.count) {
    const SourceEntry *entry = &search->sources.entries[source];
    name = entry->path ? entry->path : "stdin";
  }

  pthread_mutex_unlock(&search->mutex);

  return name;
}

size_t search_selected_source(Search *search) {
  pthread_mutex_lock(&search->mutex);
  size_t source = search->requested_source;
  pthread_mutex_unlock(&search->mutex);

  return source;
}

void search_select_source(Search *search, size_t source) {
  pthread_mutex_lock(&search->mutex);

  if (scope_exists(&search->sources, source) && source != search->requested_source) {
    snapshot_destroy(&search->preview);
    search->requested_source = source;
    atomic_fetch_add(&search->requested, 1);
    pthread_cond_signal(&search->wake);
  }

  pthread_mutex_unlock(&search->mutex);
}

static SearchStatus status_locked(Search *search) {
  bool current = search->published == atomic_load(&search->requested);

  bool cached = has_preview(search);

  bool connector_failed = search->sources.kube_failed;
  bool connector_opening = kube_discovering(&search->sources);
  for (size_t i = 0; i < search->sources.count; i++) {
    const LogSource *source = &search->sources.entries[i].source;
    if (!source->managed) continue;
    connector_failed |= source->connection == CONNECTION_ERROR;
    connector_opening |= source->connection == CONNECTION_PENDING || source->connection == CONNECTION_RESOLVING;
  }

  size_t matches = current ? search->matches : 0;

  if (cached) matches = search->preview.matches;

  return (SearchStatus){ .connector_failed = connector_failed,
                         .connector_opening = connector_opening,
                         .cached = cached,
                         .reused = current ? search->reused : 0,
                         .cache_bytes = search->cache_bytes + snapshot_bytes(&search->preview),
                         .count = search->store.count,
                         .matches = matches,
                         .scanned = current ? search->scanned : 0,
                         .unavailable = search->store.unavailable,
                         .revision = search->published,
                         .history_epoch = search->history_epoch,
                         .eof = search->sources.eof,
                         .searching = !current || search->scanned < search->store.count || search->sources.loading,
                         .error = search->error };
}

SearchStatus search_status(Search *search) {
  pthread_mutex_lock(&search->mutex);

  SearchStatus status = status_locked(search);

  pthread_mutex_unlock(&search->mutex);

  return status;
}

void search_sync_view(Search *search, LogView *view) {
  pthread_mutex_lock(&search->mutex);

  SearchStatus status = status_locked(search);

  view->count = status.count;
  view->matches = status.matches;
  view->unavailable = status.unavailable;
  view->searching = status.searching;
  view->cached = status.cached;

  if (view->follow) view->selected = status.matches ? status.matches - 1 : 0;
  else if (status.matches) {
    size_t nearest = view_lower_bound(search, (size_t)view->anchor);

    if (nearest == status.matches || view_result_id(search, nearest) > view->anchor) {
      if (nearest) nearest--;
    }

    view->selected = nearest;
  } else view->selected = 0;
  view->revision = status.revision;

  pthread_mutex_unlock(&search->mutex);
}

void log_view_move(Search *search, LogView *view, long delta) {
  pthread_mutex_lock(&search->mutex);

  size_t matches = status_locked(search).matches;
  long selected = (long)view->selected + delta;

  if (selected < 0) selected = 0;
  if (matches && (size_t)selected >= matches) selected = (long)matches - 1;

  view->follow = false;
  view->selected = matches ? (size_t)selected : 0;
  if (matches) view->anchor = view_result_id(search, view->selected);

  pthread_mutex_unlock(&search->mutex);
}

void log_view_set_follow(Search *search, LogView *view, bool follow) {
  if (!follow) log_view_move(search, view, 0);

  view->follow = follow;
}

void log_view_first(LogView *view) {
  view->follow = false;
  view->selected = 0;
  view->anchor = 0;
}

int search_read_result(Search *search, size_t index, RecordReader *reader, TextBuffer *buffer, LogRecord *record, size_t max_bytes) {
  pthread_mutex_lock(&search->mutex);

  size_t matches = status_locked(search).matches;
  RecordLocation location;
  size_t id = index < matches ? view_result_id(search, index) : SIZE_MAX;
  bool exists = log_store_location(&search->store, id, &location);
  pthread_mutex_unlock(&search->mutex);

  if (!exists) return 0;

  if (max_bytes && location.length > max_bytes) location.length = max_bytes;

  const char *raw;
  int read = record_reader_get(reader, location, &raw);

  if (read < 0) return -1;

  if (!read) {
    raw = "[record unavailable: source was truncated]";
    location.length = strlen(raw);
  }

  if (!text_buffer_sanitize(buffer, raw, (size_t)location.length)) return -1;

  *record = (LogRecord){ .id = id + 1, .text = buffer->data, .source = location.name };

  return 1;
}

size_t search_registry_revision(Search *search) {
  pthread_mutex_lock(&search->mutex);
  size_t revision = search->sources.revision + search->sources.count;
  pthread_mutex_unlock(&search->mutex);
  return revision;
}

size_t search_group_count(Search *search) {
  pthread_mutex_lock(&search->mutex);
  size_t count = search->sources.group_count;
  pthread_mutex_unlock(&search->mutex);
  return count;
}

const char *search_group_name(Search *search, size_t group, size_t *parent) {
  pthread_mutex_lock(&search->mutex);
  const SourceGroup *g = &search->sources.groups[group];
  const char *name = g->name;
  *parent = g->parent;
  pthread_mutex_unlock(&search->mutex);
  return name;
}

bool search_scope_contains(Search *search, size_t scope, size_t source) {
  pthread_mutex_lock(&search->mutex);
  bool includes = source_set_contains(&search->sources, scope, source);
  pthread_mutex_unlock(&search->mutex);
  return includes;
}
