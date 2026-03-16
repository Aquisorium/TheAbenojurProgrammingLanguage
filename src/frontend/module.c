#include "module.h"

#include "lexer.h"
#include "parser.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <stdio.h>
#endif

typedef struct {
    char **items;
    size_t count;
    size_t capacity;
} PathList;

typedef struct {
    PathList loaded;
    PathList stack;
    Diagnostic *diagnostic;
    char **diagnostic_path;
    const char *embedded_entry_path;
    const char *embedded_entry_source;
    size_t embedded_entry_length;
} ModuleLoader;

static bool ensure_paths(PathList *list, size_t needed) {
    if (list->capacity >= needed) {
        return true;
    }
    size_t next = list->capacity == 0 ? 8 : list->capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    char **items = (char **)realloc(list->items, next * sizeof(char *));
    if (items == NULL) {
        return false;
    }
    list->items = items;
    list->capacity = next;
    return true;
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

static void free_paths(PathList *list) {
    for (size_t index = 0; index < list->count; ++index) {
        free(list->items[index]);
    }
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static bool push_path(PathList *list, char *path) {
    if (!ensure_paths(list, list->count + 1)) {
        return false;
    }
    list->items[list->count++] = path;
    return true;
}

static bool path_list_contains(const PathList *list, const char *path) {
    for (size_t index = 0; index < list->count; ++index) {
        if (strcmp(list->items[index], path) == 0) {
            return true;
        }
    }
    return false;
}

static char *read_file(const char *path, size_t *length) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return NULL;
    }
    long size = ftell(file);
    if (size < 0) {
        fclose(file);
        return NULL;
    }
    rewind(file);
    char *buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    size_t read = fread(buffer, 1, (size_t)size, file);
    fclose(file);
    if (read != (size_t)size) {
        free(buffer);
        return NULL;
    }
    buffer[size] = '\0';
    *length = (size_t)size;
    return buffer;
}

static char *canonicalize_path(const char *path) {
#ifdef _WIN32
    char *resolved = _fullpath(NULL, path, 0);
    if (resolved == NULL) {
        return NULL;
    }
    return resolved;
#else
    return duplicate_cstring(path);
#endif
}

static char *join_import_path(const char *base_file, const char *relative_path) {
    const char *slash = strrchr(base_file, '\\');
    const char *alt = strrchr(base_file, '/');
    const char *separator = slash != NULL && (alt == NULL || slash > alt) ? slash : alt;
    size_t dir_length = separator != NULL ? (size_t)(separator - base_file + 1) : 0;
    size_t import_length = strlen(relative_path);
    char *combined = (char *)malloc(dir_length + import_length + 1);
    if (combined == NULL) {
        return NULL;
    }
    if (dir_length > 0) {
        memcpy(combined, base_file, dir_length);
    }
    memcpy(combined + dir_length, relative_path, import_length + 1);
    return combined;
}

static bool path_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file != NULL) {
        fclose(file);
        return true;
    }
#ifdef _WIN32
    return _access(path, 0) == 0;
#else
    return false;
#endif
}

static bool path_is_explicit_relative_file(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    return path[0] == '.';
}

static bool path_is_absolute_file(const char *path) {
    if (path == NULL || path[0] == '\0') {
        return false;
    }
    if (path[0] == '\\' || path[0] == '/') {
        return true;
    }
    return strlen(path) > 2 && path[1] == ':';
}

static char *directory_of_path(const char *path) {
    char *copy = duplicate_cstring(path);
    if (copy == NULL) {
        return NULL;
    }
    char *slash = strrchr(copy, '\\');
    char *alt = strrchr(copy, '/');
    char *separator = slash != NULL && (alt == NULL || slash > alt) ? slash : alt;
    if (separator == NULL) {
        copy[0] = '\0';
        return copy;
    }
    *separator = '\0';
    return copy;
}

static bool pop_parent_directory(char *path) {
    char *slash = strrchr(path, '\\');
    char *alt = strrchr(path, '/');
    char *separator = slash != NULL && (alt == NULL || slash > alt) ? slash : alt;
    if (separator == NULL) {
        return false;
    }
    if (separator == path + 2 && path[1] == ':') {
        separator[1] = '\0';
        return false;
    }
    *separator = '\0';
    return true;
}

static char *join_path_parts(const char *left, const char *right) {
    size_t left_length = strlen(left);
    size_t right_length = strlen(right);
    bool needs_separator = left_length > 0 && left[left_length - 1] != '\\' && left[left_length - 1] != '/';
    char *joined = (char *)malloc(left_length + right_length + (needs_separator ? 2 : 1));
    if (joined == NULL) {
        return NULL;
    }
    memcpy(joined, left, left_length);
    size_t offset = left_length;
    if (needs_separator) {
        joined[offset++] = '\\';
    }
    memcpy(joined + offset, right, right_length + 1);
    return joined;
}

static char *resolve_package_import_path(const char *owner_path, const char *import_path) {
    char *directory = directory_of_path(owner_path);
    if (directory == NULL) {
        return NULL;
    }

    char *resolved = NULL;
    for (;;) {
        char *deps = join_path_parts(directory, ".programdeps");
        char *candidate = deps != NULL ? join_path_parts(deps, import_path) : NULL;
        free(deps);
        if (candidate != NULL && path_exists(candidate)) {
            resolved = canonicalize_path(candidate);
            free(candidate);
            break;
        }
        free(candidate);
        if (!pop_parent_directory(directory)) {
            break;
        }
    }

    free(directory);
    return resolved;
}

static bool resolve_stmt_file_paths(const char *owner_path, Stmt *stmt, Diagnostic *diagnostic) {
    if (stmt == NULL) {
        return true;
    }

    char **target_path = NULL;
    if (stmt->kind == STMT_EXTERN_LIBRARY) {
        target_path = &stmt->as.extern_library.path;
    } else if (stmt->kind == STMT_EXTERN_TASK && stmt->as.extern_task.library_path != NULL) {
        target_path = &stmt->as.extern_task.library_path;
    }

    if (target_path == NULL || *target_path == NULL || !path_is_explicit_relative_file(*target_path)) {
        return true;
    }

    char *joined = join_import_path(owner_path, *target_path);
    if (joined == NULL) {
        diagnostic->message = "failed to build relative dll path";
        diagnostic->line = stmt->token.line;
        diagnostic->column = stmt->token.column;
        return false;
    }

    char *resolved = canonicalize_path(joined);
    free(joined);
    if (resolved == NULL) {
        diagnostic->message = "failed to resolve relative dll path";
        diagnostic->line = stmt->token.line;
        diagnostic->column = stmt->token.column;
        return false;
    }

    free(*target_path);
    *target_path = resolved;
    return true;
}

static bool set_loader_error(ModuleLoader *loader, const char *path, Diagnostic diagnostic) {
    *loader->diagnostic = diagnostic;
    free(*loader->diagnostic_path);
    *loader->diagnostic_path = duplicate_cstring(path);
    return false;
}

static bool load_module_file(ModuleLoader *loader, const char *path, Program *program);

static bool handle_import(ModuleLoader *loader, const char *owner_path, const char *import_path, Program *program) {
    char *resolved = NULL;
    if (path_is_explicit_relative_file(import_path)) {
        char *joined = join_import_path(owner_path, import_path);
        if (joined == NULL) {
            loader->diagnostic->message = "failed to build import path";
            loader->diagnostic->line = 1;
            loader->diagnostic->column = 1;
            return false;
        }
        resolved = canonicalize_path(joined);
        free(joined);
        if (resolved == NULL) {
            loader->diagnostic->message = "failed to resolve import path";
            loader->diagnostic->line = 1;
            loader->diagnostic->column = 1;
            return false;
        }
    } else if (path_is_absolute_file(import_path)) {
        resolved = canonicalize_path(import_path);
    } else {
        resolved = resolve_package_import_path(owner_path, import_path);
        if (resolved == NULL) {
            char *joined = join_import_path(owner_path, import_path);
            if (joined != NULL && path_exists(joined)) {
                resolved = canonicalize_path(joined);
            }
            free(joined);
        }
        if (resolved == NULL && path_exists(import_path)) {
            resolved = canonicalize_path(import_path);
        }
        if (resolved == NULL) {
            loader->diagnostic->message = "package import alias was not found";
            loader->diagnostic->line = 1;
            loader->diagnostic->column = 1;
            return false;
        }
    }
    bool ok = load_module_file(loader, resolved, program);
    free(resolved);
    return ok;
}

static bool load_module_file(ModuleLoader *loader, const char *path, Program *program) {
    if (path_list_contains(&loader->stack, path)) {
        loader->diagnostic->message = "import cycle detected";
        loader->diagnostic->line = 1;
        loader->diagnostic->column = 1;
        free(*loader->diagnostic_path);
        *loader->diagnostic_path = duplicate_cstring(path);
        return false;
    }
    if (path_list_contains(&loader->loaded, path)) {
        return true;
    }

    size_t length = 0;
    char *buffer = NULL;
    bool keep_buffer_alive = false;
    if (loader->embedded_entry_path != NULL &&
        loader->embedded_entry_source != NULL &&
        strcmp(path, loader->embedded_entry_path) == 0) {
        buffer = (char *)loader->embedded_entry_source;
        length = loader->embedded_entry_length;
        keep_buffer_alive = true;
    } else {
        buffer = read_file(path, &length);
        if (buffer == NULL) {
            loader->diagnostic->message = "failed to read module file";
            loader->diagnostic->line = 1;
            loader->diagnostic->column = 1;
            free(*loader->diagnostic_path);
            *loader->diagnostic_path = duplicate_cstring(path);
            return false;
        }
    }

    SourceView source;
    source.path = path;
    source.source = buffer;
    source.length = length;

    Diagnostic local_diagnostic;
    TokenList tokens;
    if (!lex_source(&source, &tokens, &local_diagnostic)) {
        if (!keep_buffer_alive) {
            free(buffer);
        }
        return set_loader_error(loader, path, local_diagnostic);
    }

    Program parsed;
    if (!parse_program(&tokens, &parsed, &local_diagnostic)) {
        free_token_list(&tokens);
        if (!keep_buffer_alive) {
            free(buffer);
        }
        return set_loader_error(loader, path, local_diagnostic);
    }

    char *loaded_copy = duplicate_cstring(path);
    char *stack_copy = duplicate_cstring(path);
    if (loaded_copy == NULL || stack_copy == NULL || !push_path(&loader->loaded, loaded_copy) || !push_path(&loader->stack, stack_copy)) {
        free(loaded_copy);
        free(stack_copy);
        loader->diagnostic->message = "failed to track module paths";
        loader->diagnostic->line = 1;
        loader->diagnostic->column = 1;
        free_program(&parsed);
        free_token_list(&tokens);
        if (!keep_buffer_alive) {
            free(buffer);
        }
        return false;
    }

    bool ok = true;
    for (size_t index = 0; index < parsed.statements.count; ++index) {
        Stmt *stmt = parsed.statements.items[index];
        if (stmt->kind == STMT_IMPORT) {
            ok = handle_import(loader, path, stmt->as.import_stmt.path, program);
        } else {
            ok = resolve_stmt_file_paths(path, stmt, loader->diagnostic);
            if (!ok) {
                break;
            }
            ok = stmt_list_push(&program->statements, stmt);
            if (ok) {
                parsed.statements.items[index] = NULL;
            } else {
                loader->diagnostic->message = "failed to append imported statements";
                loader->diagnostic->line = 1;
                loader->diagnostic->column = 1;
            }
        }
        if (!ok) {
            break;
        }
    }

    loader->stack.count -= 1;
    free(loader->stack.items[loader->stack.count]);
    loader->stack.items[loader->stack.count] = NULL;

    free_program(&parsed);
    free_token_list(&tokens);
    /* Keep module source text alive because tokens and AST nodes still point into it. */
    if (!keep_buffer_alive) {
        ABEN_UNUSED(buffer);
    }
    return ok;
}

bool load_program_with_imports(const char *entry_path, Program *program, Diagnostic *diagnostic, char **diagnostic_path) {
    ModuleLoader loader;
    char *resolved_entry = NULL;

    memset(program, 0, sizeof(*program));
    memset(diagnostic, 0, sizeof(*diagnostic));
    *diagnostic_path = NULL;
    memset(&loader, 0, sizeof(loader));
    loader.diagnostic = diagnostic;
    loader.diagnostic_path = diagnostic_path;

    resolved_entry = canonicalize_path(entry_path);
    if (resolved_entry == NULL) {
        diagnostic->message = "failed to resolve entry file path";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    bool ok = load_module_file(&loader, resolved_entry, program);
    if (!ok && *diagnostic_path == NULL) {
        *diagnostic_path = duplicate_cstring(resolved_entry);
    }

    free(resolved_entry);
    free_paths(&loader.loaded);
    free_paths(&loader.stack);
    if (!ok) {
        free_program(program);
    }
    return ok;
}

bool load_program_with_embedded_entry(const char *entry_path,
                                      const char *entry_source,
                                      size_t entry_length,
                                      Program *program,
                                      Diagnostic *diagnostic,
                                      char **diagnostic_path) {
    ModuleLoader loader;
    char *resolved_entry = NULL;

    memset(program, 0, sizeof(*program));
    memset(diagnostic, 0, sizeof(*diagnostic));
    *diagnostic_path = NULL;
    memset(&loader, 0, sizeof(loader));
    loader.diagnostic = diagnostic;
    loader.diagnostic_path = diagnostic_path;
    loader.embedded_entry_path = NULL;
    loader.embedded_entry_source = entry_source;
    loader.embedded_entry_length = entry_length;

    resolved_entry = canonicalize_path(entry_path);
    if (resolved_entry == NULL) {
        diagnostic->message = "failed to resolve entry file path";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    loader.embedded_entry_path = resolved_entry;

    bool ok = load_module_file(&loader, resolved_entry, program);
    if (!ok && *diagnostic_path == NULL) {
        *diagnostic_path = duplicate_cstring(resolved_entry);
    }

    free(resolved_entry);
    free_paths(&loader.loaded);
    free_paths(&loader.stack);
    if (!ok) {
        free_program(program);
    }
    return ok;
}
