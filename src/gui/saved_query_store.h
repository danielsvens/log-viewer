#pragma once

#include "log_viewer/core/query.h"

constexpr size_t SAVED_QUERY_NAME_CAPACITY = 61;

typedef struct {
  uint64_t id, revision;
  char name[SAVED_QUERY_NAME_CAPACITY], expression[QUERY_CAPACITY];
} SavedQuery;

typedef struct {
  SavedQuery *items;
  size_t count;
} SavedQueryStore;

void saved_query_store_load(SavedQueryStore *store);
void saved_query_store_destroy(SavedQueryStore *store);

typedef enum { SAVED_QUERY_ERROR, SAVED_QUERY_SAVED, SAVED_QUERY_CONFLICT } SavedQuerySaveResult;

/* A conflict reloads the store. Start a new edit from that snapshot before retrying. */
SavedQuerySaveResult saved_query_store_save(SavedQueryStore *store, uint64_t id, const char *name, const char *expression, char *error, size_t error_size);
