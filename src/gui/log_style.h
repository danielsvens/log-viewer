#pragma once

#include <Raven.h>
#include "log_viewer/core/log_level.h"

#include <stdint.h>

typedef struct {
  LogLevel level;
  bool json, available;
} LogCellStyle;

void log_style_apply(void);
void log_style_level_control(Rid widget, LogLevel level);
int log_style_span(LogCellStyle style, bool message, const char *text, int length, uint32_t *rgb);
