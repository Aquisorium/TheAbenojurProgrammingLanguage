#ifndef ABENOJUR_PROJECT_CONFIG_H
#define ABENOJUR_PROJECT_CONFIG_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    ABEN_CONFIG_TYPE_EXE,
    ABEN_CONFIG_TYPE_DLLLIB
} AbenConfigType;

typedef struct {
    char *name;
    char *version;
    bool use_latest;
} AbenConfigDependency;

typedef struct {
    AbenConfigDependency *items;
    size_t count;
    size_t capacity;
} AbenConfigDependencyList;

typedef struct {
    bool exists;
    char *config_path;
    char *compile_main_file;
    char *bin_name;
    AbenConfigType type;
    AbenConfigDependencyList deps;
} AbenProjectConfig;

bool aben_load_project_config(const char *project_root, AbenProjectConfig *config, char **error_message);
void aben_free_project_config(AbenProjectConfig *config);

#endif
