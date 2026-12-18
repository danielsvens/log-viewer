#pragma once

#include <stdbool.h>
#include <stddef.h>

enum { FIELD_PATH_SIZE = 128, FIELD_MAPPING_COUNT = 4 };

typedef struct {
  char paths[FIELD_MAPPING_COUNT][FIELD_PATH_SIZE];
} FieldMapping;

void field_mapping_load(FieldMapping *mapping);
bool field_mapping_save(const FieldMapping *mapping);
