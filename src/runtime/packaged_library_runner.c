#include "module.h"
#include "runtime.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern const char aben_epa[];
extern const char aben_eso[];
extern const unsigned long long aben_eln;

typedef struct {
    unsigned long long source_length;
    unsigned int path_length;
    unsigned int flags;
    unsigned long long xor_key;
} AbenSourceHeader;

enum {
    ABEN_SOURCE_FLAG_XOR = 1u
};

static Program g_program;
static bool g_program_loaded = false;
static bool g_program_failed = false;
static char *g_decoded_path = NULL;
static char *g_decoded_source = NULL;
static char *g_diagnostic_path = NULL;

static unsigned char decode_embedded_byte(unsigned char value, unsigned long long key, size_t index) {
    unsigned char key_byte = (unsigned char)((key >> ((index & 7u) * 8u)) & 0xFFu);
    unsigned char twist = (unsigned char)(((index * 17u) + 31u) & 0xFFu);
    return (unsigned char)(value ^ key_byte ^ twist);
}

static char *duplicate_cstring(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length + 1);
    return copy;
}

static char *decode_embedded_text(const char *encoded, size_t length, unsigned long long key) {
    char *decoded = (char *)malloc(length + 1);
    if (decoded == NULL) {
        return NULL;
    }
    for (size_t index = 0; index < length; ++index) {
        decoded[index] = (char)decode_embedded_byte((unsigned char)encoded[index], key, index);
    }
    decoded[length] = '\0';
    return decoded;
}

static char *read_line_at(const char *path, size_t target_line, const char *fallback_source) {
    FILE *file = fopen(path, "rb");
    if (file == NULL && fallback_source == NULL) {
        return NULL;
    }

    if (file != NULL) {
        size_t line = 1;
        size_t capacity = 256;
        size_t length = 0;
        char *buffer = (char *)malloc(capacity);
        if (buffer == NULL) {
            fclose(file);
            return NULL;
        }
        int ch;
        while ((ch = fgetc(file)) != EOF) {
            if (line == target_line) {
                if (ch == '\r') {
                    continue;
                }
                if (ch == '\n') {
                    break;
                }
                if (length + 1 >= capacity) {
                    size_t next_capacity = capacity * 2;
                    char *next = (char *)realloc(buffer, next_capacity);
                    if (next == NULL) {
                        free(buffer);
                        fclose(file);
                        return NULL;
                    }
                    buffer = next;
                    capacity = next_capacity;
                }
                buffer[length++] = (char)ch;
            } else if (ch == '\n') {
                line += 1;
                if (line > target_line) {
                    break;
                }
            }
        }
        fclose(file);
        if (line != target_line) {
            free(buffer);
            return NULL;
        }
        buffer[length] = '\0';
        return buffer;
    }

    {
        size_t current_line = 1;
        const char *cursor = fallback_source;
        while (*cursor != '\0' && current_line < target_line) {
            if (*cursor == '\n') {
                current_line += 1;
            }
            cursor += 1;
        }
        if (current_line != target_line) {
            return NULL;
        }
        const char *start = cursor;
        while (*cursor != '\0' && *cursor != '\n' && *cursor != '\r') {
            cursor += 1;
        }
        size_t length = (size_t)(cursor - start);
        char *line = (char *)malloc(length + 1);
        if (line == NULL) {
            return NULL;
        }
        memcpy(line, start, length);
        line[length] = '\0';
        return line;
    }
}

static const char *diagnostic_hint(const char *message) {
    if (message == NULL) {
        return NULL;
    }
    if (strstr(message, "expected ';'") != NULL) {
        return "Hint: finish the statement with ';'.";
    }
    if (strstr(message, "unknown task") != NULL || strstr(message, "unknown name") != NULL) {
        return "Hint: check spelling, imports, and whether the task/name is declared before use.";
    }
    if (strstr(message, "expected parameter name") != NULL) {
        return "Hint: parameter names cannot use reserved words like from, bind, extern, task, if, or loop.";
    }
    if (strstr(message, "failed to read module file") != NULL) {
        return "Hint: import paths are resolved relative to the current .abj file. Check the path spelling and whether the file exists from that folder.";
    }
    if (strstr(message, "shared task return type mismatch") != NULL) {
        return "Hint: the returned value from the shared task must match the declared ABI type exactly.";
    }
    return NULL;
}

static const char *diagnostic_detail(const char *message) {
    if (message == NULL) {
        return NULL;
    }
    if (strstr(message, "failed to read module file") != NULL) {
        return "Detail: the packaged DLL runtime could not open one of the imported source files from the resolved location.";
    }
    if (strstr(message, "shared task return type mismatch") != NULL) {
        return "Detail: the DLL export returned a runtime value kind that does not match the declared shared ABI surface.";
    }
    return NULL;
}

static void print_diagnostic(const char *path, const char *embedded_source, const Diagnostic *diagnostic) {
    fprintf(stderr, "%s:%zu:%zu: error: %s\n", path, diagnostic->line, diagnostic->column, diagnostic->message);
    char *line = read_line_at(path, diagnostic->line, embedded_source);
    if (line != NULL) {
        fprintf(stderr, "  %s\n", line);
        fprintf(stderr, "  ");
        for (size_t index = 1; index < diagnostic->column; ++index) {
            fputc(line[index - 1] == '\t' ? '\t' : ' ', stderr);
        }
        fprintf(stderr, "^\n");
        free(line);
    }
    {
        const char *detail = diagnostic_detail(diagnostic->message);
        const char *hint = diagnostic_hint(diagnostic->message);
        if (detail != NULL) {
            fprintf(stderr, "%s\n", detail);
        }
        if (hint != NULL) {
            fprintf(stderr, "%s\n", hint);
        }
    }
}

static bool ensure_program_loaded(void) {
    if (g_program_loaded) {
        return true;
    }
    if (g_program_failed) {
        return false;
    }

    Diagnostic diagnostic;
    const AbenSourceHeader *embedded_header = ((const AbenSourceHeader *)aben_epa) - 1;
    unsigned long long source_length = embedded_header->source_length;
    unsigned int path_length = embedded_header->path_length;
    unsigned long long path_key = embedded_header->xor_key;
    unsigned long long source_key = embedded_header->xor_key ^ 0xC3D2E1F0A5968778ULL;

    if ((embedded_header->flags & ABEN_SOURCE_FLAG_XOR) != 0) {
        g_decoded_path = decode_embedded_text(aben_epa, path_length, path_key);
        g_decoded_source = decode_embedded_text(aben_eso, (size_t)source_length, source_key);
    } else {
        g_decoded_path = duplicate_cstring(aben_epa);
        g_decoded_source = (char *)malloc((size_t)source_length + 1);
        if (g_decoded_source != NULL) {
            memcpy(g_decoded_source, aben_eso, (size_t)source_length);
            g_decoded_source[(size_t)source_length] = '\0';
        }
    }

    if (g_decoded_path == NULL || g_decoded_source == NULL) {
        fprintf(stderr, "failed to decode packaged Aben DLL payload\n");
        g_program_failed = true;
        return false;
    }

    if (!load_program_with_embedded_entry(g_decoded_path,
                                          g_decoded_source,
                                          (size_t)source_length,
                                          &g_program,
                                          &diagnostic,
                                          &g_diagnostic_path)) {
        print_diagnostic(g_diagnostic_path != NULL ? g_diagnostic_path : g_decoded_path,
                         g_decoded_source,
                         &diagnostic);
        g_program_failed = true;
        return false;
    }

    g_program_loaded = true;
    return true;
}

static int64_t call_export_index(size_t export_index,
                                 int64_t arg0,
                                 int64_t arg1,
                                 int64_t arg2,
                                 int64_t arg3,
                                 int64_t arg4,
                                 int64_t arg5) {
    if (!ensure_program_loaded()) {
        return 0;
    }

    int64_t arguments[6];
    Diagnostic diagnostic;
    int64_t result = 0;
    arguments[0] = arg0;
    arguments[1] = arg1;
    arguments[2] = arg2;
    arguments[3] = arg3;
    arguments[4] = arg4;
    arguments[5] = arg5;

    if (!interpret_exported_task(&g_program, export_index, arguments, 6, &result, &diagnostic)) {
        print_diagnostic(g_diagnostic_path != NULL ? g_diagnostic_path : (g_decoded_path != NULL ? g_decoded_path : "<embedded>"),
                         g_decoded_source,
                         &diagnostic);
        return 0;
    }
    return result;
}

void aben_dll_free_text(int64_t address) {
    if (address != 0) {
        free((void *)(intptr_t)address);
    }
}

#define ABEN_DLL_EXPORT_WRAPPER(INDEX)                                              \
    int64_t aben_dll_export_##INDEX(int64_t arg0,                                   \
                                    int64_t arg1,                                   \
                                    int64_t arg2,                                   \
                                    int64_t arg3,                                   \
                                    int64_t arg4,                                   \
                                    int64_t arg5) {                                 \
        return call_export_index(INDEX, arg0, arg1, arg2, arg3, arg4, arg5);       \
    }

ABEN_DLL_EXPORT_WRAPPER(0)
ABEN_DLL_EXPORT_WRAPPER(1)
ABEN_DLL_EXPORT_WRAPPER(2)
ABEN_DLL_EXPORT_WRAPPER(3)
ABEN_DLL_EXPORT_WRAPPER(4)
ABEN_DLL_EXPORT_WRAPPER(5)
ABEN_DLL_EXPORT_WRAPPER(6)
ABEN_DLL_EXPORT_WRAPPER(7)
ABEN_DLL_EXPORT_WRAPPER(8)
ABEN_DLL_EXPORT_WRAPPER(9)
ABEN_DLL_EXPORT_WRAPPER(10)
ABEN_DLL_EXPORT_WRAPPER(11)
ABEN_DLL_EXPORT_WRAPPER(12)
ABEN_DLL_EXPORT_WRAPPER(13)
ABEN_DLL_EXPORT_WRAPPER(14)
ABEN_DLL_EXPORT_WRAPPER(15)
ABEN_DLL_EXPORT_WRAPPER(16)
ABEN_DLL_EXPORT_WRAPPER(17)
ABEN_DLL_EXPORT_WRAPPER(18)
ABEN_DLL_EXPORT_WRAPPER(19)
ABEN_DLL_EXPORT_WRAPPER(20)
ABEN_DLL_EXPORT_WRAPPER(21)
ABEN_DLL_EXPORT_WRAPPER(22)
ABEN_DLL_EXPORT_WRAPPER(23)
ABEN_DLL_EXPORT_WRAPPER(24)
ABEN_DLL_EXPORT_WRAPPER(25)
ABEN_DLL_EXPORT_WRAPPER(26)
ABEN_DLL_EXPORT_WRAPPER(27)
ABEN_DLL_EXPORT_WRAPPER(28)
ABEN_DLL_EXPORT_WRAPPER(29)
ABEN_DLL_EXPORT_WRAPPER(30)
ABEN_DLL_EXPORT_WRAPPER(31)
