#ifndef ABENOJUR_ABEN_H
#define ABENOJUR_ABEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ABEN_UNUSED(x) (void)(x)

typedef struct {
    const char *path;
    const char *source;
    size_t length;
} SourceView;

typedef struct {
    const char *message;
    size_t line;
    size_t column;
} Diagnostic;

#endif
