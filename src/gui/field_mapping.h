#pragma once

#include <stddef.h>

constexpr size_t FIELD_PATH_SIZE = 128;
constexpr size_t FIELD_MAPPING_COUNT = 4;

typedef struct {
  char paths[FIELD_MAPPING_COUNT][FIELD_PATH_SIZE];
} FieldMapping;

void field_mapping_load(FieldMapping *mapping);
bool field_mapping_save(const FieldMapping *mapping);
