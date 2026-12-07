#include "log_style.h"

#include <ctype.h>
#include <string.h>

static constexpr uint32_t level_colors[] = { 0xff939e, 0xf3c680, 0x9addea, 0xb9aafa, 0x9ba9b9 };
static constexpr uint32_t JSON_KEY = 0x9ad5ee;
static constexpr uint32_t JSON_STRING = 0xb9dfa5;
static constexpr uint32_t JSON_VALUE = 0xe9b882;
static constexpr uint32_t JSON_PUNCTUATION = 0x9ba9b9;

static void theme_color(RColorRole role, uint32_t rgb) {
  Rtheme_set_color(role, (float)((rgb >> 16) & 255) / 255, (float)((rgb >> 8) & 255) / 255, (float)(rgb & 255) / 255, 1);
}

static void token_color(RToken token, uint32_t rgb) {
  Rtheme_set_token_color(token, (float)((rgb >> 16) & 255) / 255, (float)((rgb >> 8) & 255) / 255, (float)(rgb & 255) / 255, 1);
}

void log_style_apply(void) {
  Rtheme_apply(R_THEME_DARK);
  Rtheme_set_accent(0.35f, 0.79f, 0.77f);
  theme_color(R_COLOR_WINDOW, 0x111820);
  theme_color(R_COLOR_PANEL, 0x19232e);
  theme_color(R_COLOR_INPUT, 0x111923);
  theme_color(R_COLOR_CONTROL, 0x222f3e);
  theme_color(R_COLOR_CONTROL_HOVERED, 0x2a3c4c);
  theme_color(R_COLOR_CONTROL_BORDER, 0x344656);
  theme_color(R_COLOR_BORDER, 0x344656);
  theme_color(R_COLOR_HEADER, 0x233141);
  theme_color(R_COLOR_SEPARATOR, 0x354557);
  theme_color(R_COLOR_POPUP, 0x19232e);
  theme_color(R_COLOR_POPUP_BORDER, 0x344656);
  theme_color(R_COLOR_ROW_HOVERED, 0x1e2b39);
  theme_color(R_COLOR_SELECTION, 0x234a52);
  theme_color(R_COLOR_TEXT, 0xdbe5ef);
  theme_color(R_COLOR_TEXT_PLACEHOLDER, 0x95a6b8);
  token_color(R_TOKEN_ATTRIBUTE, JSON_KEY);
  token_color(R_TOKEN_STRING, JSON_STRING);
  token_color(R_TOKEN_NUMBER, JSON_VALUE);
  token_color(R_TOKEN_PUNCTUATION, JSON_PUNCTUATION);
}

void log_style_severity_text(Rid widget, LogLevel level) {
  uint32_t rgb = level_colors[level];
  Rwidget_set_color(widget, R_COLOR_TEXT, (float)((rgb >> 16) & 255) / 255, (float)((rgb >> 8) & 255) / 255, (float)(rgb & 255) / 255, 1);
}

static int string_length(const char *text, int length) {
  for (int i = 1; i < length; i++) {
    if (text[i] == '"') return i + 1;
    if (text[i] == '\\' && i + 1 < length) i++;
  }
  return length;
}

static bool value_start(unsigned char byte) { return byte == '-' || isdigit(byte) || byte == 't' || byte == 'f' || byte == 'n'; }

int log_style_span(LogCellStyle style, bool message, const char *text, int length, uint32_t *rgb) {
  if (!style.available || !length) return 0;
  if (!message) {
    *rgb = level_colors[style.level];
    return length;
  }
  if (style.level == LOG_LEVEL_ERROR || style.level == LOG_LEVEL_WARN) *rgb = level_colors[style.level];
  if (!style.json) return length;

  if (*text == '"') {
    int end = string_length(text, length);
    int next = end;
    while (next < length && isspace((unsigned char)text[next])) next++;
    *rgb = next < length && text[next] == ':' ? JSON_KEY : JSON_STRING;
    return end;
  }

  if (value_start((unsigned char)*text)) {
    int end = 1;
    while (end < length && strchr("0123456789.+-eEtruefalsn", text[end])) end++;
    *rgb = JSON_VALUE;
    return end;
  }

  int end = 1;
  while (end < length && text[end] != '"' && !value_start((unsigned char)text[end])) end++;
  *rgb = JSON_PUNCTUATION;
  return end;
}
