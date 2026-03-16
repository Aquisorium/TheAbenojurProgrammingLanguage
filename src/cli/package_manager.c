#include "package_manager.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#endif

typedef struct {
    char *name;
    char *import_alias;
    char *version;
    char *archive;
    char *entry;
} PackageResolution;

static char *duplicate_text(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length + 1);
    return copy;
}

static bool path_exists(const char *path) {
#ifdef _WIN32
    return _access(path, 0) == 0;
#else
    FILE *file = fopen(path, "rb");
    if (file != NULL) {
        fclose(file);
        return true;
    }
    return false;
#endif
}

static bool directory_exists(const char *path) {
#ifdef _WIN32
    DWORD attrs = GetFileAttributesA(path);
    return attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
#else
    return false;
#endif
}

static bool ensure_directory(const char *path) {
    if (directory_exists(path)) {
        return true;
    }
#ifdef _WIN32
    return _mkdir(path) == 0 || errno == EEXIST;
#else
    return false;
#endif
}

static char *join2(const char *left, const char *right) {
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

static char *join3(const char *a, const char *b, const char *c) {
    char *ab = join2(a, b);
    if (ab == NULL) {
        return NULL;
    }
    char *abc = join2(ab, c);
    free(ab);
    return abc;
}

static bool ensure_directory_chain(const char *path) {
    char *copy = duplicate_text(path);
    if (copy == NULL) {
        return false;
    }
    for (char *cursor = copy; *cursor != '\0'; ++cursor) {
        if (*cursor == '\\' || *cursor == '/') {
            char saved = *cursor;
            *cursor = '\0';
            if (copy[0] != '\0' && !(strlen(copy) == 2 && copy[1] == ':') && !ensure_directory(copy)) {
                free(copy);
                return false;
            }
            *cursor = saved;
        }
    }
    bool ok = ensure_directory(copy);
    free(copy);
    return ok;
}

bool aben_get_current_directory(char **out_path) {
#ifdef _WIN32
    char buffer[MAX_PATH];
    if (_getcwd(buffer, (int)sizeof(buffer)) == NULL) {
        *out_path = NULL;
        return false;
    }
    *out_path = duplicate_text(buffer);
    return *out_path != NULL;
#else
    *out_path = NULL;
    return false;
#endif
}

bool aben_find_repo_root_from_tool(const char *argv0, char **out_repo_root) {
    *out_repo_root = NULL;
#ifdef _WIN32
    char buffer[MAX_PATH];
    DWORD length = GetModuleFileNameA(NULL, buffer, (DWORD)sizeof(buffer));
    if (length == 0 || length >= sizeof(buffer)) {
        if (argv0 == NULL) {
            return false;
        }
        char *fallback = duplicate_text(argv0);
        if (fallback == NULL) {
            return false;
        }
        char *last = strrchr(fallback, '\\');
        if (last == NULL) {
            last = strrchr(fallback, '/');
        }
        if (last == NULL) {
            free(fallback);
            return false;
        }
        *last = '\0';
        last = strrchr(fallback, '\\');
        if (last == NULL) {
            last = strrchr(fallback, '/');
        }
        if (last == NULL) {
            free(fallback);
            return false;
        }
        *last = '\0';
        *out_repo_root = fallback;
        return true;
    }
    buffer[length] = '\0';
    char *path = duplicate_text(buffer);
    if (path == NULL) {
        return false;
    }
    char *last = strrchr(path, '\\');
    if (last == NULL) {
        last = strrchr(path, '/');
    }
    if (last == NULL) {
        free(path);
        return false;
    }
    *last = '\0';
    last = strrchr(path, '\\');
    if (last == NULL) {
        last = strrchr(path, '/');
    }
    if (last == NULL) {
        free(path);
        return false;
    }
    *last = '\0';
    *out_repo_root = path;
    return true;
#else
    (void)argv0;
    return false;
#endif
}

static void free_resolution(PackageResolution *resolution) {
    free(resolution->name);
    free(resolution->import_alias);
    free(resolution->version);
    free(resolution->archive);
    free(resolution->entry);
    memset(resolution, 0, sizeof(*resolution));
}

static bool set_error_message(char **error_message, const char *message) {
    free(*error_message);
    *error_message = duplicate_text(message);
    return *error_message != NULL;
}

static bool run_powershell_capture(const char *command, char **output, int *exit_code) {
    char full_command[8192];
    if (snprintf(full_command,
                 sizeof(full_command),
                 "powershell -NoProfile -ExecutionPolicy Bypass -Command \"%s\"",
                 command) < 0) {
        return false;
    }
    FILE *pipe = _popen(full_command, "r");
    if (pipe == NULL) {
        return false;
    }
    size_t capacity = 1024;
    size_t length = 0;
    char *buffer = (char *)malloc(capacity);
    if (buffer == NULL) {
        _pclose(pipe);
        return false;
    }
    buffer[0] = '\0';
    char chunk[256];
    while (fgets(chunk, sizeof(chunk), pipe) != NULL) {
        size_t chunk_length = strlen(chunk);
        if (length + chunk_length + 1 > capacity) {
            size_t next = capacity * 2;
            while (next < length + chunk_length + 1) {
                next *= 2;
            }
            char *next_buffer = (char *)realloc(buffer, next);
            if (next_buffer == NULL) {
                free(buffer);
                _pclose(pipe);
                return false;
            }
            buffer = next_buffer;
            capacity = next;
        }
        memcpy(buffer + length, chunk, chunk_length);
        length += chunk_length;
        buffer[length] = '\0';
    }
    *exit_code = _pclose(pipe);
    *output = buffer;
    return true;
}

static bool run_powershell_status(const char *command) {
    char full_command[8192];
    if (snprintf(full_command,
                 sizeof(full_command),
                 "powershell -NoProfile -ExecutionPolicy Bypass -Command \"%s\"",
                 command) < 0) {
        return false;
    }
    return system(full_command) == 0;
}

static void trim_line(char *line) {
    size_t length = strlen(line);
    while (length > 0 && (line[length - 1] == '\r' || line[length - 1] == '\n' || line[length - 1] == ' ' || line[length - 1] == '\t')) {
        line[--length] = '\0';
    }
    char *start = line;
    while (*start == ' ' || *start == '\t') {
        start += 1;
    }
    if (start != line) {
        memmove(line, start, strlen(start) + 1);
    }
}

static char *json_string_from_metadata(const char *text, const char *key) {
    char needle[128];
    if (snprintf(needle, sizeof(needle), "\"%s\":\"", key) < 0) {
        return NULL;
    }
    const char *start = strstr(text, needle);
    if (start == NULL) {
        return NULL;
    }
    start += strlen(needle);
    const char *end = strchr(start, '"');
    if (end == NULL) {
        return NULL;
    }
    size_t length = (size_t)(end - start);
    char *value = (char *)malloc(length + 1);
    if (value == NULL) {
        return NULL;
    }
    memcpy(value, start, length);
    value[length] = '\0';
    return value;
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

static bool write_text_file(const char *path, const char *text) {
    FILE *file = fopen(path, "wb");
    if (file == NULL) {
        return false;
    }
    size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, file) == length;
    fclose(file);
    return ok;
}

static bool powershell_download(const char *url, const char *output_path) {
    char command[4096];
    if (snprintf(command,
                 sizeof(command),
                 "$ProgressPreference='SilentlyContinue'; Invoke-WebRequest -Uri '%s' -OutFile '%s'",
                 url,
                 output_path) < 0) {
        return false;
    }
    return run_powershell_status(command);
}

static bool powershell_extract_zip(const char *zip_path, const char *destination) {
    char command[4096];
    if (snprintf(command,
                 sizeof(command),
                 "$ProgressPreference='SilentlyContinue'; Expand-Archive -LiteralPath '%s' -DestinationPath '%s' -Force",
                 zip_path,
                 destination) < 0) {
        return false;
    }
    return run_powershell_status(command);
}

static bool powershell_copy(const char *source, const char *destination) {
    char command[4096];
    if (snprintf(command,
                 sizeof(command),
                 "$ProgressPreference='SilentlyContinue'; Copy-Item -LiteralPath '%s' -Destination '%s' -Force",
                 source,
                 destination) < 0) {
        return false;
    }
    return run_powershell_status(command);
}

static bool powershell_remove_tree(const char *path) {
    char command[4096];
    if (snprintf(command,
                 sizeof(command),
                 "$ProgressPreference='SilentlyContinue'; if (Test-Path -LiteralPath '%s') { Remove-Item -LiteralPath '%s' -Recurse -Force }",
                 path,
                 path) < 0) {
        return false;
    }
    return run_powershell_status(command);
}

static bool resolve_package_from_registry(const char *registry_path,
                                          const char *package_name,
                                          const char *requested_version,
                                          bool use_latest,
                                          PackageResolution *resolution,
                                          char **error_message) {
    char command[8192];
    const char *version = requested_version != NULL ? requested_version : "";
    if (snprintf(command,
                 sizeof(command),
                 "$data = Get-Content -LiteralPath '%s' -Raw | ConvertFrom-Json; "
                 "$items = @($data.packages | Where-Object { $_.name -eq '%s' }); "
                 "if ($items.Count -eq 0) { exit 3 }; "
                 "$sorted = $items | Sort-Object @{ Expression = { [int](($_.version -split '-')[0]) } ; Descending = $true },"
                 "@{ Expression = { [int](($_.version -split '-')[1]) } ; Descending = $true },"
                 "@{ Expression = { [int](($_.version -split '-')[2]) } ; Descending = $true }; "
                 "if ('%s' -eq 'yes') { $pkg = $sorted | Select-Object -First 1 } "
                 "else { $pkg = $items | Where-Object { $_.version -eq '%s' } | Select-Object -First 1 }; "
                 "if ($null -eq $pkg) { exit 4 }; "
                 "Write-Output ('name=' + $pkg.name); "
                 "Write-Output ('importAlias=' + $pkg.importAlias); "
                 "Write-Output ('version=' + $pkg.version); "
                 "Write-Output ('archive=' + $pkg.archive); "
                 "Write-Output ('entry=' + $pkg.entry);",
                 registry_path,
                 package_name,
                 use_latest ? "yes" : "no",
                 version) < 0) {
        return set_error_message(error_message, "failed to build registry resolution command");
    }

    char *output = NULL;
    int exit_code = 0;
    if (!run_powershell_capture(command, &output, &exit_code)) {
        return set_error_message(error_message, "failed to query registry metadata");
    }
    if (exit_code == 3) {
        free(output);
        return set_error_message(error_message, "package not found in registry");
    }
    if (exit_code == 4) {
        free(output);
        return set_error_message(error_message, "package version not found in registry");
    }
    if (exit_code != 0) {
        free(output);
        return set_error_message(error_message, "registry is malformed or could not be parsed");
    }

    memset(resolution, 0, sizeof(*resolution));
    char *context = NULL;
    for (char *line = strtok_s(output, "\n", &context); line != NULL; line = strtok_s(NULL, "\n", &context)) {
        trim_line(line);
        if (strncmp(line, "name=", 5) == 0) {
            resolution->name = duplicate_text(line + 5);
        } else if (strncmp(line, "importAlias=", 12) == 0) {
            resolution->import_alias = duplicate_text(line + 12);
        } else if (strncmp(line, "version=", 8) == 0) {
            resolution->version = duplicate_text(line + 8);
        } else if (strncmp(line, "archive=", 8) == 0) {
            resolution->archive = duplicate_text(line + 8);
        } else if (strncmp(line, "entry=", 6) == 0) {
            resolution->entry = duplicate_text(line + 6);
        }
    }
    free(output);

    if (resolution->name == NULL || resolution->import_alias == NULL || resolution->version == NULL ||
        resolution->archive == NULL || resolution->entry == NULL) {
        free_resolution(resolution);
        return set_error_message(error_message, "registry entry is missing required fields");
    }
    return true;
}

static char *build_registry_remote_url(void) {
    return duplicate_text("https://raw.githubusercontent.com/Aquisorium/AbenojurLang-PackageRepo/main/repolist.json");
}

static char *build_archive_remote_url(const char *archive_name) {
    const char *prefix = "https://raw.githubusercontent.com/Aquisorium/AbenojurLang-PackageRepo/main/packages/";
    size_t prefix_length = strlen(prefix);
    size_t archive_length = strlen(archive_name);
    char *url = (char *)malloc(prefix_length + archive_length + 1);
    if (url == NULL) {
        return NULL;
    }
    memcpy(url, prefix, prefix_length);
    memcpy(url + prefix_length, archive_name, archive_length + 1);
    return url;
}

static bool find_registry_file(const char *project_root, const char *tool_repo_root, char **out_registry_path) {
    *out_registry_path = NULL;
    char *project_registry = join3(project_root, "packagemanagement", "AbenojurLang-PackageRepo");
    if (project_registry != NULL) {
        char *candidate = join2(project_registry, "repolist.json");
        free(project_registry);
        if (candidate != NULL && path_exists(candidate)) {
            *out_registry_path = candidate;
            return true;
        }
        free(candidate);
    }

    if (tool_repo_root != NULL) {
        char *tool_registry_dir = join3(tool_repo_root, "packagemanagement", "AbenojurLang-PackageRepo");
        if (tool_registry_dir != NULL) {
            char *candidate = join2(tool_registry_dir, "repolist.json");
            free(tool_registry_dir);
            if (candidate != NULL && path_exists(candidate)) {
                *out_registry_path = candidate;
                return true;
            }
            free(candidate);
        }
    }
    return false;
}

static char *find_local_archive(const char *project_root, const char *tool_repo_root, const char *archive_name) {
    char *dir = join3(project_root, "packagemanagement", "AbenojurLang-PackageRepo");
    if (dir != NULL) {
        char *packages = join2(dir, "packages");
        free(dir);
        if (packages != NULL) {
            char *archive = join2(packages, archive_name);
            free(packages);
            if (archive != NULL && path_exists(archive)) {
                return archive;
            }
            free(archive);
        }
    }

    if (tool_repo_root != NULL) {
        dir = join3(tool_repo_root, "packagemanagement", "AbenojurLang-PackageRepo");
        if (dir != NULL) {
            char *packages = join2(dir, "packages");
            free(dir);
            if (packages != NULL) {
                char *archive = join2(packages, archive_name);
                free(packages);
                if (archive != NULL && path_exists(archive)) {
                    return archive;
                }
                free(archive);
            }
        }
    }
    return NULL;
}

static bool ensure_package_root(const char *project_root, char **out_programdeps) {
    char *programdeps = join2(project_root, ".programdeps");
    if (programdeps == NULL) {
        return false;
    }
    if (!ensure_directory_chain(programdeps)) {
        free(programdeps);
        return false;
    }
    *out_programdeps = programdeps;
    return true;
}

static bool write_package_metadata(const char *alias_dir, const PackageResolution *resolution) {
    char *metadata_path = join2(alias_dir, ".abenpkg.json");
    if (metadata_path == NULL) {
        return false;
    }
    char json[1024];
    bool ok = snprintf(json,
                       sizeof(json),
                       "{\"name\":\"%s\",\"version\":\"%s\",\"importAlias\":\"%s\",\"archive\":\"%s\",\"entry\":\"%s\"}",
                       resolution->name,
                       resolution->version,
                       resolution->import_alias,
                       resolution->archive,
                       resolution->entry) >= 0 &&
              write_text_file(metadata_path, json);
    free(metadata_path);
    return ok;
}

static char *read_installed_version(const char *alias_dir) {
    char *metadata_path = join2(alias_dir, ".abenpkg.json");
    if (metadata_path == NULL) {
        return NULL;
    }
    char *text = read_file_text(metadata_path);
    free(metadata_path);
    if (text == NULL) {
        return NULL;
    }
    char *version = json_string_from_metadata(text, "version");
    free(text);
    return version;
}

bool aben_install_package(const char *project_root,
                          const char *tool_repo_root,
                          const char *package_name,
                          const char *requested_version,
                          bool use_latest,
                          bool *used_latest_resolution,
                          char **resolved_version,
                          char **error_message,
                          char **warning_message) {
    *used_latest_resolution = false;
    *resolved_version = NULL;
    free(*warning_message);
    *warning_message = NULL;

    char *registry_path = NULL;
    char *download_registry_path = NULL;
    if (!find_registry_file(project_root, tool_repo_root, &registry_path)) {
        char *cache_dir = join3(project_root, "build", "pkgcache");
        if (cache_dir == NULL || !ensure_directory_chain(cache_dir)) {
            free(cache_dir);
            return set_error_message(error_message, "failed to prepare package cache directory");
        }
        download_registry_path = join2(cache_dir, "repolist.json");
        free(cache_dir);
        char *registry_url = build_registry_remote_url();
        if (download_registry_path == NULL || registry_url == NULL || !powershell_download(registry_url, download_registry_path)) {
            free(registry_url);
            free(download_registry_path);
            return set_error_message(error_message, "registry is unavailable");
        }
        free(registry_url);
        registry_path = download_registry_path;
    }

    PackageResolution resolution;
    memset(&resolution, 0, sizeof(resolution));
    if (!resolve_package_from_registry(registry_path, package_name, requested_version, use_latest, &resolution, error_message)) {
        free(download_registry_path);
        return false;
    }
    free(download_registry_path);

    if (use_latest) {
        *used_latest_resolution = true;
    }

    char *programdeps = NULL;
    if (!ensure_package_root(project_root, &programdeps)) {
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to prepare .programdeps directory");
    }

    char *alias_dir = join2(programdeps, resolution.import_alias);
    free(programdeps);
    if (alias_dir == NULL) {
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to prepare package install path");
    }

    char *installed_version = read_installed_version(alias_dir);
    if (installed_version != NULL && strcmp(installed_version, resolution.version) == 0) {
        char *programdeps_root = join2(project_root, ".programdeps");
        char *entry_path = programdeps_root != NULL ? join2(programdeps_root, resolution.entry) : NULL;
        free(programdeps_root);
        bool installed_ok = entry_path != NULL && path_exists(entry_path);
        free(entry_path);
        if (installed_ok) {
            *resolved_version = duplicate_text(resolution.version);
            free(installed_version);
            free(alias_dir);
            free_resolution(&resolution);
            return *resolved_version != NULL;
        }
    }
    if (installed_version != NULL && use_latest) {
        *warning_message = duplicate_text("warning: dependency already existed locally with a fixed version; latest was only used for initial resolution");
    }
    free(installed_version);

    if (!powershell_remove_tree(alias_dir)) {
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to prepare package install directory");
    }

    char *cache_dir = join3(project_root, "build", "pkgcache");
    if (cache_dir == NULL || !ensure_directory_chain(cache_dir)) {
        free(cache_dir);
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to prepare package cache directory");
    }
    char *zip_path = join2(cache_dir, resolution.archive);
    free(cache_dir);
    if (zip_path == NULL) {
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to prepare package archive path");
    }

    char *local_archive = find_local_archive(project_root, tool_repo_root, resolution.archive);
    bool archive_ok = false;
    if (local_archive != NULL) {
        archive_ok = powershell_copy(local_archive, zip_path);
        free(local_archive);
    } else {
        char *archive_url = build_archive_remote_url(resolution.archive);
        archive_ok = archive_url != NULL && powershell_download(archive_url, zip_path);
        free(archive_url);
    }
    if (!archive_ok) {
        free(zip_path);
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to download package archive");
    }

    char *programdeps_root = join2(project_root, ".programdeps");
    if (programdeps_root == NULL || !powershell_extract_zip(zip_path, programdeps_root)) {
        free(programdeps_root);
        free(zip_path);
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to extract package archive");
    }
    free(zip_path);

    char *expected_entry = join2(programdeps_root, resolution.entry);
    free(programdeps_root);
    if (expected_entry == NULL || !path_exists(expected_entry)) {
        free(expected_entry);
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "installed package is missing its declared entry file");
    }
    free(expected_entry);

    if (!write_package_metadata(alias_dir, &resolution)) {
        free(alias_dir);
        free_resolution(&resolution);
        return set_error_message(error_message, "failed to write package metadata");
    }

    *resolved_version = duplicate_text(resolution.version);
    free(alias_dir);
    free_resolution(&resolution);
    return *resolved_version != NULL;
}

bool aben_ensure_config_dependencies(const char *project_root,
                                     const char *tool_repo_root,
                                     const AbenProjectConfig *config,
                                     char **error_message,
                                     char **warning_message) {
    free(*warning_message);
    *warning_message = NULL;
    if (config == NULL) {
        return true;
    }
    for (size_t index = 0; index < config->deps.count; ++index) {
        bool used_latest = false;
        char *resolved_version = NULL;
        char *local_warning = NULL;
        if (!aben_install_package(project_root,
                                  tool_repo_root,
                                  config->deps.items[index].name,
                                  config->deps.items[index].version,
                                  config->deps.items[index].use_latest,
                                  &used_latest,
                                  &resolved_version,
                                  error_message,
                                  &local_warning)) {
            free(local_warning);
            free(resolved_version);
            return false;
        }
        free(resolved_version);
        if (local_warning != NULL && *warning_message == NULL) {
            *warning_message = local_warning;
        } else {
            free(local_warning);
        }
    }
    return true;
}
