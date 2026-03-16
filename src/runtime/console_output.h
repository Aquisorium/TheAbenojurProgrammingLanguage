#ifndef ABENOJUR_CONSOLE_OUTPUT_H
#define ABENOJUR_CONSOLE_OUTPUT_H

#include <stdbool.h>
#include <stdint.h>

void aben_console_show_text(const char *text, bool newline);
void aben_console_show_number(int64_t value, bool newline);
void aben_console_show_bool(int64_t value, bool newline);
void aben_console_show_nothing(bool newline);

#endif
