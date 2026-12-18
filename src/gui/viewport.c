#include "viewport.h"

#include <errno.h>
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

constexpr size_t CACHE_ROWS = 256;
constexpr size_t PREVIEW_BYTES = 4096;

static constexpr size_t FIELD_PREVIEW_BYTES = 511;

typedef struct {
  char message[PREVIEW_BYTES + 1], number[24];
  char fields[FIELD_MAPPING_COUNT][FIELD_PREVIEW_BYTES + 1];
  bool mapped[FIELD_MAPPING_COUNT];
  const char *source;
  LogLevel level;
  bool json;
} Preview;

struct Viewport {
  Search *search;
  FieldMapping mapping;
  pthread_t thread;
  pthread_mutex_t lock;
  pthread_cond_t wake;
  bool stop, configure, reconnect, inspect, paused, repaint, requested_rows;
  size_t scope, retry_scope, detail_row, start, cached_start, cached_count, horizontal;
  uint64_t generation, request, detail_ticket;
  char expression[QUERY_CAPACITY];
  SavedQueryPlan plan;
  LogLevelMask levels;
  Preview *cache;
  SearchStatus status;
  char *detail;
  ExplorerSnapshot *sources;
};

static void signal_request(Viewport *view) {
  view->request++;
  pthread_cond_signal(&view->wake);
}

static bool same_results(SearchStatus a, SearchStatus b) { return a.revision == b.revision && a.history_epoch == b.history_epoch && a.cached == b.cached; }

static size_t read_rows(
    Search *search, size_t start, size_t count, size_t horizontal, Preview *rows, RecordReader *reader, TextBuffer *buffer, JsonWorkspace *json,
    const FieldMapping *mapping
) {
  size_t limit = horizontal + PREVIEW_BYTES;
  for (size_t m = 0; m < FIELD_MAPPING_COUNT; m++) {
    if (*mapping->paths[m]) {
      limit = 0;
      break;
    }
  }

  for (size_t i = 0; i < count; i++) {
    LogRecord record;
    int result = search_read_result(search, start + i, reader, buffer, &record, limit);
    if (!result) return i;

    Preview *row = &rows[i];
    if (result < 0) {
      *row = (Preview){ .message = "[record read failed]", .source = "", .level = LOG_LEVEL_UNKNOWN };
      continue;
    }

    if (!log_level_detect(record.text, buffer->length, json, &row->level)) row->level = LOG_LEVEL_UNKNOWN;

    memset(row->mapped, 0, sizeof(row->mapped));
    for (size_t m = 0; m < FIELD_MAPPING_COUNT; m++) {
      JsonFieldSpan field;
      if (m != 1 && *mapping->paths[m] && json_workspace_log_field(json, mapping->paths[m], &field) == JSON_FIELD_FOUND) {
        size_t n = field.length < sizeof(row->fields[m]) - 1 ? field.length : sizeof(row->fields[m]) - 1;
        while (n < field.length && n && ((unsigned char)field.text[n] & 0xc0) == 0x80) n--;
        for (size_t j = 0; j < n; j++) {
          unsigned char byte = (unsigned char)field.text[j];
          row->fields[m][j] = byte < 32 || byte == 127 ? ' ' : (char)byte;
        }
        row->fields[m][n] = 0;
        row->mapped[m] = true;
      }
    }

    const char *message = record.text;
    size_t length = buffer->length;
    JsonFieldSpan field;
    bool mapped_message = *mapping->paths[1] && json_workspace_log_field(json, mapping->paths[1], &field) == JSON_FIELD_FOUND;
    if (mapped_message) {
      message = field.text;
      length = field.length;
    }

    size_t offset = horizontal > length ? length : horizontal;
    while (offset < length && ((unsigned char)message[offset] & 0xc0) == 0x80) offset++;
    size_t end = length - offset > PREVIEW_BYTES ? offset + PREVIEW_BYTES : length;
    while (end < length && ((unsigned char)message[end] & 0xc0) == 0x80) end--;
    for (size_t j = offset; j < end; j++) {
      unsigned char byte = (unsigned char)message[j];
      row->message[j - offset] = byte < 32 || byte == 127 ? ' ' : (char)byte;
    }
    row->message[end - offset] = 0;

    snprintf(row->number, sizeof(row->number), "%" PRIu64, record.id);
    row->source = record.source ? record.source : "";
    row->json = !mapped_message && !offset && json->root != nullptr;
  }
  return count;
}

static struct timespec deadline(long delay_ns) {
  struct timespec time;
  timespec_get(&time, TIME_UTC);
  time.tv_nsec += delay_ns;
  if (time.tv_nsec >= 1000000000) {
    time.tv_nsec -= 1000000000;
    time.tv_sec++;
  }
  return time;
}

typedef struct {
  uint64_t next_check;
  size_t revision;
  bool captured, managed;
} SourcePoll;

static ExplorerSnapshot *poll_sources(Search *search, SourcePoll *poll) {
  struct timespec time;
  clock_gettime(CLOCK_MONOTONIC, &time);
  uint64_t now = (uint64_t)time.tv_sec * 1000000000 + time.tv_nsec;
  if (now < poll->next_check) return nullptr;

  poll->next_check = now + 500000000;
  size_t revision = search_registry_revision(search);
  bool changed = !poll->captured || revision != poll->revision;
  if (!changed && !poll->managed) return nullptr;

  ExplorerSnapshot *snapshot = explorer_snapshot_create(search);
  if (!snapshot) return nullptr;

  if (changed) {
    poll->managed = search_group_count(search) != 0;
    size_t count = search_source_count(search);
    for (size_t i = 0; i < count && !poll->managed; i++) poll->managed = *search_source_status(search, i) != 0;
  }
  poll->revision = revision;
  poll->captured = true;
  return snapshot;
}

static void *read_viewport(void *context) {
  Viewport *view = context;
  RecordReader reader = { 0 };
  TextBuffer buffer = { 0 };
  JsonWorkspace json = { 0 };
  Preview *rows = calloc(CACHE_ROWS, sizeof(*rows));
  if (!rows) {
    pthread_mutex_lock(&view->lock);
    view->status.error = ENOMEM;
    pthread_mutex_unlock(&view->lock);
    return nullptr;
  }

  SourcePoll sources = { 0 };
  pthread_mutex_lock(&view->lock);
  while (!view->stop) {
    uint64_t generation = view->generation, request = view->request, ticket = view->detail_ticket;
    size_t start = view->start, previous_start = view->cached_start, previous_count = view->cached_count;
    bool requested_rows = view->requested_rows;
    size_t horizontal = view->horizontal;
    size_t scope = view->scope, retry_scope = view->retry_scope, detail_row = view->detail_row;
    bool configure = view->configure, reconnect = view->reconnect, inspect = view->inspect, paused = view->paused;
    LogLevelMask levels = view->levels;
    FieldMapping mapping = view->mapping;
    SearchStatus previous = view->status;
    char expression[QUERY_CAPACITY];
    SavedQueryPlan plan;
    if (configure) {
      memcpy(expression, view->expression, sizeof(expression));
      plan.count = view->plan.count;
      memcpy(plan.selections, view->plan.selections, plan.count * sizeof(*plan.selections));
      memcpy(plan.expressions, view->plan.expressions, plan.count * sizeof(*plan.expressions));
    }

    view->configure = view->reconnect = view->inspect = false;
    pthread_mutex_unlock(&view->lock);

    if (reconnect) {
      search_select_source(view->search, retry_scope);
      search_reconnect(view->search);
    }
    if (configure) search_configure_plan(view->search, expression, scope, levels, &plan);

    ExplorerSnapshot *snapshot = poll_sources(view->search, &sources);
    SearchStatus status = search_status(view->search);
    char *detail = nullptr;
    if (inspect && same_results(status, previous)) {
      LogRecord record;
      int read = search_read_result(view->search, detail_row, &reader, &buffer, &record, 0);
      detail = strdup(read == 1 ? record.text : "Record unavailable");
    }

    size_t matches = paused ? previous.matches : status.matches;
    size_t count = matches > start ? matches - start : 0;
    if (count > CACHE_ROWS) count = CACHE_ROWS;
    bool reload = requested_rows && (!paused || same_results(status, previous)) &&
                  (configure || !same_results(status, previous) || start != previous_start || count != previous_count);
    if (reload) count = read_rows(view->search, start, count, horizontal, rows, &reader, &buffer, &json, &mapping);

    SearchStatus after = (reload || inspect) ? search_status(view->search) : status;
    pthread_mutex_lock(&view->lock);
    if (snapshot) {
      explorer_snapshot_destroy(view->sources);
      view->sources = snapshot;
    }

    if (generation == view->generation && same_results(status, after)) {
      if (detail && ticket == view->detail_ticket) {
        free(view->detail);
        view->detail = detail;
        detail = nullptr;
      }
      if (paused == view->paused && start == view->start) {
        if (reload) {
          Preview *swap = rows;
          rows = view->cache;
          view->cache = swap;
          view->cached_start = start;
          view->cached_count = count;
          view->repaint = true;
        }
        if (!paused) view->status = status;
      }
    }
    free(detail);
    if (reload || inspect || snapshot || (!paused && (previous.matches != status.matches || previous.searching != status.searching))) Rwake_up();

    struct timespec until = deadline(status.searching ? 2000000 : 50000000);
    if (!view->stop && view->request == request) pthread_cond_timedwait(&view->wake, &view->lock, &until);
  }
  pthread_mutex_unlock(&view->lock);

  free(rows);
  record_reader_destroy(&reader);
  text_buffer_destroy(&buffer);
  json_workspace_destroy(&json);
  return nullptr;
}

Viewport *viewport_create(Search *search) {
  Viewport *view = calloc(1, sizeof(*view));
  if (!view) return nullptr;

  view->search = search;
  view->cache = calloc(CACHE_ROWS, sizeof(*view->cache));
  if (!view->cache) goto failed;
  if (pthread_mutex_init(&view->lock, nullptr)) goto failed;
  if (pthread_cond_init(&view->wake, nullptr)) goto release_lock;
  if (pthread_create(&view->thread, nullptr, read_viewport, view)) goto release_condition;
  return view;

release_condition:
  pthread_cond_destroy(&view->wake);
release_lock:
  pthread_mutex_destroy(&view->lock);
failed:
  free(view->cache);
  free(view);
  return nullptr;
}

void viewport_destroy(Viewport *view) {
  if (!view) return;
  pthread_mutex_lock(&view->lock);
  view->stop = true;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
  pthread_join(view->thread, nullptr);

  pthread_cond_destroy(&view->wake);
  pthread_mutex_destroy(&view->lock);
  explorer_snapshot_destroy(view->sources);
  free(view->detail);
  free(view->cache);
  free(view);
}

void viewport_configure(Viewport *view, const char *expression, LogLevelMask levels, size_t scope, const SavedQueryPlan *plan) {
  pthread_mutex_lock(&view->lock);
  snprintf(view->expression, sizeof(view->expression), "%s", expression);
  view->plan.count = plan->count;
  memcpy(view->plan.selections, plan->selections, plan->count * sizeof(*plan->selections));
  memcpy(view->plan.expressions, plan->expressions, plan->count * sizeof(*plan->expressions));
  view->levels = levels;
  view->scope = scope;
  view->generation++;
  view->configure = true;
  view->inspect = false;
  free(view->detail);
  view->detail = nullptr;
  view->status = (SearchStatus){ .searching = true };
  view->start = view->cached_count = 0;
  view->requested_rows = false;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
}

void viewport_reconnect(Viewport *view, size_t scope) {
  pthread_mutex_lock(&view->lock);
  view->retry_scope = scope;
  view->reconnect = true;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
}

void viewport_pause(Viewport *view, bool paused) {
  pthread_mutex_lock(&view->lock);
  view->paused = paused;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
}

void viewport_inspect(Viewport *view, size_t row) {
  pthread_mutex_lock(&view->lock);
  view->inspect = true;
  view->detail_row = row;
  view->detail_ticket++;
  free(view->detail);
  view->detail = nullptr;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
}

void viewport_set_mapping(Viewport *view, const FieldMapping *mapping) {
  pthread_mutex_lock(&view->lock);
  view->mapping = *mapping;
  view->generation++;
  view->cached_count = 0;
  signal_request(view);
  pthread_mutex_unlock(&view->lock);
}

void viewport_pan(Viewport *view, size_t horizontal) {
  pthread_mutex_lock(&view->lock);
  if (horizontal != view->horizontal) {
    view->horizontal = horizontal > SIZE_MAX - PREVIEW_BYTES ? SIZE_MAX - PREVIEW_BYTES : horizontal;
    view->generation++;
    view->cached_count = 0;
    signal_request(view);
  }
  pthread_mutex_unlock(&view->lock);
}

const char *viewport_cell(Viewport *view, size_t row, LogColumn column, LogCellStyle *style) {
  static char text[PREVIEW_BYTES + 1];
  *style = (LogCellStyle){ 0 };
  pthread_mutex_lock(&view->lock);
  if (row >= view->cached_start && row - view->cached_start < view->cached_count) {
    const Preview *preview = &view->cache[row - view->cached_start];
    *style = (LogCellStyle){ .level = preview->level, .json = preview->json, .available = true };
    const char *value = preview->message;
    if (column == COLUMN_RECORD) value = preview->number;
    else if (column == COLUMN_LEVEL) value = log_level_name(preview->level);
    else if (column == COLUMN_SOURCE) value = preview->source;
    else if (column == COLUMN_DATA1) value = preview->mapped[2] ? preview->fields[2] : "";
    else if (column == COLUMN_DATA2) value = preview->mapped[3] ? preview->fields[3] : "";
    if (column == COLUMN_LEVEL && preview->mapped[0]) {
      value = preview->fields[0];
      style->level = LOG_LEVEL_UNKNOWN;
    }

    snprintf(text, sizeof(text), "%s", value);
    pthread_mutex_unlock(&view->lock);
    return text;
  }

  if (!view->requested_rows || row < view->start || row - view->start >= CACHE_ROWS) {
    view->requested_rows = true;
    view->start = row > CACHE_ROWS / 2 ? row - CACHE_ROWS / 2 : 0;
    signal_request(view);
  }
  pthread_mutex_unlock(&view->lock);
  return column == COLUMN_MESSAGE ? "Loading…" : "";
}

ViewportUpdate viewport_update(Viewport *view) {
  pthread_mutex_lock(&view->lock);
  ViewportUpdate update = { .status = view->status, .detail = view->detail, .sources = view->sources, .repaint = view->repaint };
  view->detail = nullptr;
  view->sources = nullptr;
  view->repaint = false;
  pthread_mutex_unlock(&view->lock);
  return update;
}
