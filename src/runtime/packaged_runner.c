#include "module.h"
#include "runtime.h"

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

static unsigned char decode_embedded_byte(unsigned char value, unsigned long long key, size_t index) {
    unsigned char key_byte = (unsigned char)((key >> ((index & 7u) * 8u)) & 0xFFu);
    unsigned char twist = (unsigned char)(((index * 17u) + 31u) & 0xFFu);
    return (unsigned char)(value ^ key_byte ^ twist);
}

static void secure_zero_free(char *buffer, size_t length) {
    if (buffer == NULL) {
        return;
    }
    volatile unsigned char *cursor = (volatile unsigned char *)buffer;
    for (size_t index = 0; index < length; ++index) {
        cursor[index] = 0;
    }
    free(buffer);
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
    if (strstr(message, "unsafe operation requires unsafe { ... }") != NULL) {
        return "Hint: wrap low-level memory, FFI, WinAPI, and direct extern calls inside unsafe { ... }.";
    }
    if (strstr(message, "use after free") != NULL) {
        return "Hint: once memory_free(name) runs, that name cannot be read, shown, returned, or reused.";
    }
    if (strstr(message, "double free") != NULL) {
        return "Hint: each owned allocation must be released exactly once.";
    }
    return NULL;
}

static const char *diagnostic_detail(const char *message) {
    if (message == NULL) {
        return NULL;
    }
    if (strstr(message, "use after free") != NULL) {
        return "Detail: the same owned value was used after a consuming free or owner transfer.";
    }
    if (strstr(message, "unsafe operation requires unsafe { ... }") != NULL) {
        return "Detail: this operation touches low-level memory, FFI, WinAPI, or direct native server APIs that are outside the safe subset.";
    }
    if (strstr(message, "failed to read module file") != NULL) {
        return "Detail: the packaged runtime could not open one of the imported source files from the resolved location.";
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

int main(int argc, char **argv) {
    Program program;
    Diagnostic diagnostic;
    char *diagnostic_path = NULL;
    char *decoded_path = NULL;
    char *decoded_source = NULL;
    const AbenSourceHeader *embedded_header = ((const AbenSourceHeader *)aben_epa) - 1;
    unsigned long long source_length = embedded_header->source_length;
    unsigned int path_length = embedded_header->path_length;
    unsigned long long path_key = embedded_header->xor_key;
    unsigned long long source_key = embedded_header->xor_key ^ 0xC3D2E1F0A5968778ULL;

    if ((embedded_header->flags & ABEN_SOURCE_FLAG_XOR) != 0) {
        decoded_path = decode_embedded_text(aben_epa, path_length, path_key);
        decoded_source = decode_embedded_text(aben_eso, (size_t)source_length, source_key);
    } else {
        decoded_path = _strdup(aben_epa);
        decoded_source = (char *)malloc((size_t)source_length + 1);
        if (decoded_source != NULL) {
            memcpy(decoded_source, aben_eso, (size_t)source_length);
            decoded_source[source_length] = '\0';
        }
    }

    if (decoded_path == NULL || decoded_source == NULL) {
        fprintf(stderr, "failed to decode packaged Aben payload\n");
        free(decoded_path);
        secure_zero_free(decoded_source, (size_t)source_length);
        return 1;
    }

    if (!load_program_with_embedded_entry(decoded_path,
                                          decoded_source,
                                          (size_t)source_length,
                                          &program,
                                          &diagnostic,
                                          &diagnostic_path)) {
        print_diagnostic(diagnostic_path != NULL ? diagnostic_path : decoded_path,
                         decoded_source,
                         &diagnostic);
        free(diagnostic_path);
        free(decoded_path);
        secure_zero_free(decoded_source, (size_t)source_length);
        return 1;
    }

    int exit_code = 0;
    runtime_set_process_args((int64_t)argc, argv);
    if (!interpret_program(&program, &diagnostic)) {
        print_diagnostic(diagnostic_path != NULL ? diagnostic_path : decoded_path,
                         decoded_source,
                         &diagnostic);
        exit_code = 1;
    }
    runtime_set_process_args(0, NULL);

    free_program(&program);
    free(diagnostic_path);
    free(decoded_path);
    secure_zero_free(decoded_source, (size_t)source_length);
    return exit_code;
}
