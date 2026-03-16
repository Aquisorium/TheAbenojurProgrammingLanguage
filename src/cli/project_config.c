#include "project_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef enum {
    CONFIG_TAG_NONE,
    CONFIG_TAG_MAIN,
    CONFIG_TAG_BINNAME,
    CONFIG_TAG_TYPE,
    CONFIG_TAG_DEPS
} ConfigTag;

static char *duplicate_text(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length + 1);
    return copy;
}

static void trim_in_place(char *text) {
    if (text == NULL) {
        return;
    }
    size_t length = strlen(text);
    size_t start = 0;
    while (start < length && isspace((unsigned char)text[start])) {
        start += 1;
    }
    size_t end = length;
    while (end > start && isspace((unsigned char)text[end - 1])) {
        end -= 1;
    }
    if (start > 0) {
        memmove(text, text + start, end - start);
    }
    text[end - start] = '\0';
}

static bool ensure_dep_capacity(AbenConfigDependencyList *list, size_t needed) {
    if (list->capacity >= needed) {
        return true;
    }
    size_t next = list->capacity == 0 ? 4 : list->capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    AbenConfigDependency *items = (AbenConfigDependency *)realloc(list->items, next * sizeof(AbenConfigDependency));
    if (items == NULL) {
        return false;
    }
    list->items = items;
    list->capacity = next;
    return true;
}

static bool push_dependency(AbenProjectConfig *config, AbenConfigDependency dep) {
    if (!ensure_dep_capacity(&config->deps, config->deps.count + 1)) {
        return false;
    }
    config->deps.items[config->deps.count++] = dep;
    return true;
}

static char *join_config_path(const char *project_root) {
    size_t root_length = strlen(project_root);
    const char *suffix = "\\abenconfig.aben";
    size_t suffix_length = strlen(suffix);
    char *path = (char *)malloc(root_length + suffix_length + 1);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, project_root, root_length);
    memcpy(path + root_length, suffix, suffix_length + 1);
    return path;
}

static bool file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file != NULL) {
        fclose(file);
        return true;
    }
    return false;
}

static char *read_file_text(const char *path) {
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
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return NULL;
    }
    char *buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return NULL;
    }
    if (size > 0 && fread(buffer, 1, (size_t)size, file) != (size_t)size) {
        free(buffer);
        fclose(file);
        return NULL;
    }
    fclose(file);
    buffer[size] = '\0';
    return buffer;
}

static bool parse_quoted_value(const char *line, char **out_value) {
    size_t length = strlen(line);
    if (length < 2 || line[0] != '\'' || line[length - 1] != '\'') {
        return false;
    }
    char *value = (char *)malloc(length - 1);
    if (value == NULL) {
        return false;
    }
    memcpy(value, line + 1, length - 2);
    value[length - 2] = '\0';
    *out_value = value;
    return true;
}

static bool set_errorf(char **error_message, const char *message, size_t line_number) {
    char buffer[512];
    if (snprintf(buffer, sizeof(buffer), "%s at abenconfig.aben line %zu", message, line_number) < 0) {
        return false;
    }
    free(*error_message);
    *error_message = duplicate_text(buffer);
    return *error_message != NULL;
}

static bool parse_dep_line(AbenProjectConfig *config, const char *line, size_t line_number, char **error_message) {
    char *working = duplicate_text(line);
    if (working == NULL) {
        *error_message = duplicate_text("failed to allocate dependency line");
        return false;
    }
    trim_in_place(working);
    if (working[0] == '\0') {
        free(working);
        return true;
    }

    AbenConfigDependency dep;
    memset(&dep, 0, sizeof(dep));

    char *separator = strstr(working, "&&");
    if (separator == NULL) {
        dep.name = duplicate_text(working);
        dep.use_latest = true;
    } else {
        *separator = '\0';
        char *rhs = separator + 2;
        trim_in_place(working);
        trim_in_place(rhs);
        dep.name = duplicate_text(working);
        if (dep.name != NULL) {
            if (_stricmp(rhs, "latest") == 0) {
                dep.use_latest = true;
            } else if (_strnicmp(rhs, "v=", 2) == 0) {
                dep.version = duplicate_text(rhs + 2);
                dep.use_latest = false;
            } else {
                free(dep.name);
                free(working);
                return set_errorf(error_message, "invalid dependency entry, expected 'name', 'name && latest', or 'name && v=1-0-0'", line_number);
            }
        }
    }

    free(working);
    if (dep.name == NULL || (!dep.use_latest && dep.version == NULL)) {
        free(dep.name);
        free(dep.version);
        *error_message = duplicate_text("failed to allocate dependency config");
        return false;
    }
    trim_in_place(dep.name);
    if (dep.name[0] == '\0') {
        free(dep.name);
        free(dep.version);
        return set_errorf(error_message, "dependency name cannot be blank", line_number);
    }
    if (dep.version != NULL) {
        trim_in_place(dep.version);
        if (dep.version[0] == '\0') {
            free(dep.name);
            free(dep.version);
            return set_errorf(error_message, "dependency version cannot be blank", line_number);
        }
    }
    if (!push_dependency(config, dep)) {
        free(dep.name);
        free(dep.version);
        *error_message = duplicate_text("failed to store dependency entry");
        return false;
    }
    return true;
}

bool aben_load_project_config(const char *project_root, AbenProjectConfig *config, char **error_message) {
    memset(config, 0, sizeof(*config));
    config->type = ABEN_CONFIG_TYPE_EXE;
    *error_message = NULL;

    char *path = join_config_path(project_root);
    if (path == NULL) {
        *error_message = duplicate_text("failed to build abenconfig.aben path");
        return false;
    }
    config->config_path = path;
    if (!file_exists(path)) {
        return true;
    }

    char *text = read_file_text(path);
    if (text == NULL) {
        *error_message = duplicate_text("failed to read abenconfig.aben");
        return false;
    }

    config->exists = true;
    ConfigTag active = CONFIG_TAG_NONE;
    size_t line_number = 0;
    char *cursor = text;
    while (*cursor != '\0') {
        char *line_start = cursor;
        while (*cursor != '\0' && *cursor != '\n') {
            cursor += 1;
        }
        char saved = *cursor;
        *cursor = '\0';
        line_number += 1;

        size_t raw_length = strlen(line_start);
        if (raw_length > 0 && line_start[raw_length - 1] == '\r') {
            line_start[raw_length - 1] = '\0';
        }
        trim_in_place(line_start);

        if (line_start[0] != '\0') {
            if (strcmp(line_start, "<compilemainfile>") == 0) {
                active = CONFIG_TAG_MAIN;
            } else if (strcmp(line_start, "<binname>") == 0) {
                active = CONFIG_TAG_BINNAME;
            } else if (strcmp(line_start, "<type>") == 0) {
                active = CONFIG_TAG_TYPE;
            } else if (strcmp(line_start, "<deps>") == 0) {
                active = CONFIG_TAG_DEPS;
            } else if (active == CONFIG_TAG_DEPS) {
                if (!parse_dep_line(config, line_start, line_number, error_message)) {
                    free(text);
                    return false;
                }
            } else {
                char *value = NULL;
                if (!parse_quoted_value(line_start, &value)) {
                    set_errorf(error_message, "expected a single-quoted value or a known tag", line_number);
                    free(text);
                    return false;
                }
                bool ok = true;
                if (active == CONFIG_TAG_MAIN) {
                    free(config->compile_main_file);
                    config->compile_main_file = duplicate_text(value);
                    ok = config->compile_main_file != NULL;
                } else if (active == CONFIG_TAG_BINNAME) {
                    free(config->bin_name);
                    config->bin_name = duplicate_text(value);
                    ok = config->bin_name != NULL;
                } else if (active == CONFIG_TAG_TYPE) {
                    if (_stricmp(value, "exe") == 0) {
                        config->type = ABEN_CONFIG_TYPE_EXE;
                    } else if (_stricmp(value, "dlllib") == 0) {
                        config->type = ABEN_CONFIG_TYPE_DLLLIB;
                    } else {
                        ok = set_errorf(error_message, "type must be 'exe' or 'dlllib'", line_number);
                    }
                } else {
                    ok = set_errorf(error_message, "value found before any config tag", line_number);
                }
                free(value);
                if (!ok) {
                    if (*error_message == NULL) {
                        *error_message = duplicate_text("failed to store config value");
                    }
                    free(text);
                    return false;
                }
            }
        }

        if (saved == '\0') {
            break;
        }
        *cursor = saved;
        cursor += 1;
    }

    free(text);
    if (config->compile_main_file == NULL) {
        *error_message = duplicate_text("abenconfig.aben is missing <compilemainfile>");
        return false;
    }
    return true;
}

void aben_free_project_config(AbenProjectConfig *config) {
    if (config == NULL) {
        return;
    }
    free(config->config_path);
    free(config->compile_main_file);
    free(config->bin_name);
    for (size_t index = 0; index < config->deps.count; ++index) {
        free(config->deps.items[index].name);
        free(config->deps.items[index].version);
    }
    free(config->deps.items);
    memset(config, 0, sizeof(*config));
}
