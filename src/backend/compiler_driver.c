#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "compiler_internal.h"
#include "coff_writer.h"
#include "pe_identity.h"

#include <direct.h>
#include <io.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

__declspec(dllimport) unsigned long __stdcall GetModuleFileNameA(void *module, char *buffer, unsigned long size);

static bool ensure_build_dir(Diagnostic *diagnostic) {
    errno = 0;
    if (_mkdir("build") != 0 && errno != EEXIST) {
        diagnostic->message = "failed to create build directory";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    return true;
}

static char *duplicate_text(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length + 1);
    return copy;
}

static char *find_toolchain_config_path(void) {
    if (_access("build\\toolchain_paths.txt", 0) == 0) {
        return duplicate_text("build\\toolchain_paths.txt");
    }

    char exe_path[1024];
    unsigned long length = GetModuleFileNameA(NULL, exe_path, (unsigned long)sizeof(exe_path));
    if (length == 0 || length >= sizeof(exe_path)) {
        return NULL;
    }
    exe_path[length] = '\0';
    char *last = strrchr(exe_path, '\\');
    if (last == NULL) {
        last = strrchr(exe_path, '/');
    }
    if (last == NULL) {
        return NULL;
    }
    *last = '\0';
    last = strrchr(exe_path, '\\');
    if (last == NULL) {
        last = strrchr(exe_path, '/');
    }
    if (last == NULL) {
        return NULL;
    }
    *last = '\0';

    size_t root_length = strlen(exe_path);
    const char *suffix = "\\build\\toolchain_paths.txt";
    size_t suffix_length = strlen(suffix);
    char *path = (char *)malloc(root_length + suffix_length + 1);
    if (path == NULL) {
        return NULL;
    }
    memcpy(path, exe_path, root_length);
    memcpy(path + root_length, suffix, suffix_length + 1);
    return path;
}

typedef struct {
    char lld_link[1024];
    char runtime_lib[1024];
    char runtime_dll_lib[1024];
    char msvc_lib[1024];
    char ucrt_lib[1024];
    char um_lib[1024];
} BuildToolchain;

static bool read_toolchain_line(FILE *file, char *buffer, size_t size) {
    if (fgets(buffer, (int)size, file) == NULL) {
        return false;
    }
    size_t length = strlen(buffer);
    while (length > 0 && (buffer[length - 1] == '\n' || buffer[length - 1] == '\r')) {
        buffer[--length] = '\0';
    }
    return true;
}

static bool load_toolchain(BuildToolchain *toolchain, Diagnostic *diagnostic) {
    FILE *file = NULL;
    char line[1200];
    char *toolchain_path = NULL;

    memset(toolchain, 0, sizeof(*toolchain));
    toolchain_path = find_toolchain_config_path();
    file = toolchain_path != NULL ? fopen(toolchain_path, "rb") : NULL;
    if (file == NULL) {
        diagnostic->message = "missing build\\toolchain_paths.txt; run build.ps1 first";
        diagnostic->line = 1;
        diagnostic->column = 1;
        free(toolchain_path);
        return false;
    }

    while (read_toolchain_line(file, line, sizeof(line))) {
        char *equals = strchr(line, '=');
        const char *key;
        const char *value;
        if (equals == NULL) {
            continue;
        }
        *equals = '\0';
        key = line;
        value = equals + 1;

        if (strcmp(key, "LLD_LINK") == 0) {
            snprintf(toolchain->lld_link, sizeof(toolchain->lld_link), "%s", value);
        } else if (strcmp(key, "RUNTIME_LIB") == 0) {
            snprintf(toolchain->runtime_lib, sizeof(toolchain->runtime_lib), "%s", value);
        } else if (strcmp(key, "RUNTIME_DLL_LIB") == 0) {
            snprintf(toolchain->runtime_dll_lib, sizeof(toolchain->runtime_dll_lib), "%s", value);
        } else if (strcmp(key, "MSVC_LIB") == 0) {
            snprintf(toolchain->msvc_lib, sizeof(toolchain->msvc_lib), "%s", value);
        } else if (strcmp(key, "UCRT_LIB") == 0) {
            snprintf(toolchain->ucrt_lib, sizeof(toolchain->ucrt_lib), "%s", value);
        } else if (strcmp(key, "UM_LIB") == 0) {
            snprintf(toolchain->um_lib, sizeof(toolchain->um_lib), "%s", value);
        }
    }

    fclose(file);
    free(toolchain_path);

    if (toolchain->lld_link[0] == '\0' ||
        toolchain->runtime_lib[0] == '\0' ||
        toolchain->runtime_dll_lib[0] == '\0' ||
        toolchain->msvc_lib[0] == '\0' ||
        toolchain->ucrt_lib[0] == '\0' ||
        toolchain->um_lib[0] == '\0') {
        diagnostic->message = "incomplete build toolchain configuration; rerun build.ps1";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    return true;
}

static void free_functions(FunctionInfo *functions, size_t function_count) {
    if (functions == NULL) {
        return;
    }
    for (size_t index = 0; index < function_count; ++index) {
        free(functions[index].parameter_types);
    }
    free(functions);
}

static bool prepare_native_build(Program *program,
                                 FunctionInfo **out_functions,
                                 size_t *out_function_count,
                                 Diagnostic *diagnostic) {
    if (!infer_program_types(program, out_functions, out_function_count, diagnostic)) {
        return false;
    }

    optimize_program_constants(program);

    if (!assign_data_labels(program, diagnostic)) {
        free_functions(*out_functions, *out_function_count);
        *out_functions = NULL;
        *out_function_count = 0;
        return false;
    }

    return true;
}

bool compile_source_to_obj(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic) {
    FunctionInfo *functions = NULL;
    size_t function_count = 0;
    bool ok = false;

    memset(diagnostic, 0, sizeof(*diagnostic));
    if (!ensure_build_dir(diagnostic)) {
        return false;
    }

    if (!prepare_native_build(program, &functions, &function_count, diagnostic)) {
        return false;
    }

    ok = emit_coff_object(source, program, functions, function_count, output_path, diagnostic);
    free_functions(functions, function_count);
    return ok;
}

bool compile_source_to_exe(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic) {
    char obj_path[1024];
    char command[4096];
    const char *base = output_path;
    const char *last_slash = strrchr(output_path, '\\');
    const char *last_forward = strrchr(output_path, '/');
    char stem[900];
    FunctionInfo *functions = NULL;
    size_t function_count = 0;
    bool ok = false;
    BuildToolchain toolchain;

    memset(diagnostic, 0, sizeof(*diagnostic));

    if (!ensure_build_dir(diagnostic)) {
        return false;
    }

    if (last_slash != NULL && last_slash + 1 > base) {
        base = last_slash + 1;
    }
    if (last_forward != NULL && last_forward + 1 > base) {
        base = last_forward + 1;
    }
    if (snprintf(stem, sizeof(stem), "%s", base) < 0) {
        diagnostic->message = "failed to derive generated build stem";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    for (char *cursor = stem; *cursor != '\0'; ++cursor) {
        if (*cursor == '.' || *cursor == ' ' || *cursor == ':') {
            *cursor = '_';
        }
    }

    if (snprintf(obj_path, sizeof(obj_path), "build\\aben_%s.obj", stem) < 0) {
        diagnostic->message = "failed to derive generated build paths";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    if (!load_toolchain(&toolchain, diagnostic)) {
        return false;
    }

    if (!prepare_native_build(program, &functions, &function_count, diagnostic)) {
        return false;
    }

    if (!emit_coff_object(source, program, functions, function_count, obj_path, diagnostic)) {
        goto cleanup;
    }

    if (snprintf(command,
                 sizeof(command),
                 "cmd /c \"\"%s\" /nologo /out:\"%s\" /subsystem:console /machine:x64 /libpath:\"%s\" /libpath:\"%s\" /libpath:\"%s\" \"%s\" \"%s\" kernel32.lib user32.lib shell32.lib bcrypt.lib winhttp.lib httpapi.lib ws2_32.lib libcmt.lib libvcruntime.lib libucrt.lib oldnames.lib\"",
                 toolchain.lld_link,
                 output_path,
                 toolchain.msvc_lib,
                 toolchain.ucrt_lib,
                 toolchain.um_lib,
                 obj_path,
                 toolchain.runtime_lib) < 0) {
        diagnostic->message = "failed to create compiler command";
        diagnostic->line = 1;
        diagnostic->column = 1;
        goto cleanup;
    }
    if (system(command) != 0) {
        diagnostic->message = "lld-link failed while linking the standalone executable; the output file may be locked, running, or the toolchain may be incomplete";
        diagnostic->line = 1;
        diagnostic->column = 1;
        goto cleanup;
    }

    if (!append_aben_exe_identity(source, program, functions, function_count, output_path, diagnostic)) {
        goto cleanup;
    }

    ok = true;

cleanup:
    free_functions(functions, function_count);
    return ok;
}

static bool append_command_fragment(char *command, size_t command_size, const char *fragment) {
    size_t used = strlen(command);
    size_t needed = strlen(fragment);
    if (used + needed + 1 >= command_size) {
        return false;
    }
    memcpy(command + used, fragment, needed + 1);
    return true;
}

static bool collect_shared_exports(Program *program,
                                   Token *names,
                                   size_t max_exports,
                                   size_t *out_count,
                                   Diagnostic *diagnostic) {
    size_t count = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_TASK || !stmt->as.task.is_shared) {
            continue;
        }
        if (stmt->as.task.parameter_count > 6) {
            diagnostic->message = "shared task exports support up to 6 parameters";
            diagnostic->line = stmt->token.line;
            diagnostic->column = stmt->token.column;
            return false;
        }
        if (count >= max_exports) {
            diagnostic->message = "dll build supports up to 32 shared task exports";
            diagnostic->line = stmt->token.line;
            diagnostic->column = stmt->token.column;
            return false;
        }
        for (size_t inner = 0; inner < count; ++inner) {
            if (names[inner].length == stmt->as.task.name.length &&
                strncmp(names[inner].start, stmt->as.task.name.start, names[inner].length) == 0) {
                diagnostic->message = "duplicate shared task export name";
                diagnostic->line = stmt->token.line;
                diagnostic->column = stmt->token.column;
                return false;
            }
        }
        names[count++] = stmt->as.task.name;
    }
    *out_count = count;
    return true;
}

bool compile_source_to_dll(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic) {
    char obj_path[1024];
    char import_lib_path[1024];
    char command[8192];
    const char *base = output_path;
    const char *last_slash = strrchr(output_path, '\\');
    const char *last_forward = strrchr(output_path, '/');
    char stem[900];
    bool ok = false;
    BuildToolchain toolchain;
    Token export_names[32];
    size_t export_count = 0;

    memset(diagnostic, 0, sizeof(*diagnostic));
    if (!ensure_build_dir(diagnostic)) {
        return false;
    }

    if (last_slash != NULL && last_slash + 1 > base) {
        base = last_slash + 1;
    }
    if (last_forward != NULL && last_forward + 1 > base) {
        base = last_forward + 1;
    }
    if (snprintf(stem, sizeof(stem), "%s", base) < 0) {
        diagnostic->message = "failed to derive generated dll stem";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    for (char *cursor = stem; *cursor != '\0'; ++cursor) {
        if (*cursor == '.' || *cursor == ' ' || *cursor == ':') {
            *cursor = '_';
        }
    }

    if (snprintf(obj_path, sizeof(obj_path), "build\\aben_%s.obj", stem) < 0 ||
        snprintf(import_lib_path, sizeof(import_lib_path), "build\\%s_import.lib", stem) < 0) {
        diagnostic->message = "failed to derive generated dll paths";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    if (!load_toolchain(&toolchain, diagnostic)) {
        return false;
    }
    if (!collect_shared_exports(program, export_names, 32, &export_count, diagnostic)) {
        return false;
    }
    if (export_count == 0) {
        diagnostic->message = "dll build needs at least one 'share task' export";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    if (!emit_coff_object(source, program, NULL, 0, obj_path, diagnostic)) {
        return false;
    }

    if (snprintf(command,
                 sizeof(command),
                 "cmd /c \"\"%s\" /nologo /dll /out:\"%s\" /implib:\"%s\" /machine:x64 /libpath:\"%s\" /libpath:\"%s\" /libpath:\"%s\" \"%s\" \"%s\" kernel32.lib user32.lib shell32.lib bcrypt.lib winhttp.lib httpapi.lib ws2_32.lib libcmt.lib libvcruntime.lib libucrt.lib oldnames.lib",
                 toolchain.lld_link,
                 output_path,
                 import_lib_path,
                 toolchain.msvc_lib,
                 toolchain.ucrt_lib,
                 toolchain.um_lib,
                 obj_path,
                 toolchain.runtime_dll_lib) < 0) {
        diagnostic->message = "failed to create dll compiler command";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    for (size_t index = 0; index < export_count; ++index) {
        char fragment[256];
        if (snprintf(fragment,
                     sizeof(fragment),
                     " /export:%.*s=aben_dll_export_%zu",
                     (int)export_names[index].length,
                     export_names[index].start,
                     index) < 0 ||
            !append_command_fragment(command, sizeof(command), fragment)) {
            diagnostic->message = "failed to append dll export command";
            diagnostic->line = export_names[index].line;
            diagnostic->column = export_names[index].column;
            return false;
        }
    }

    if (!append_command_fragment(command, sizeof(command), " /export:aben_free_text=aben_dll_free_text\"")) {
        diagnostic->message = "failed to append dll free-text export";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    if (system(command) != 0) {
        diagnostic->message = "lld-link failed while linking the packaged dll; the output file may be locked, running, or the toolchain may be incomplete";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    ok = true;
    return ok;
}
