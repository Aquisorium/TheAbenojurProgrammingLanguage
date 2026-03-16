#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "lexer.h"
#include "parser.h"
#include "runtime.h"
#include "compiler.h"
#include "module.h"
#include "safety.h"
#include "project_config.h"
#include "package_manager.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#include <io.h>
#endif

static void print_help(void) {
    printf("Abenojur Lang CLI\n\n");
    printf("Usage:\n");
    printf("  aben help\n");
    printf("  aben doctor\n");
    printf("  aben version\n");
    printf("  aben get <package> [version]\n");
    printf("  aben check <file.abj>\n");
    printf("  aben check\n");
    printf("  aben run <file.abj> [program args...]\n");
    printf("  aben run [program args...]\n");
    printf("  aben ast <file.abj>\n");
    printf("  aben build <file.abj> [output.exe]\n");
    printf("  aben build [output.exe]\n");
    printf("  aben dll <file.abj> [output.dll]\n");
    printf("  aben obj <file.abj> [output.obj]\n\n");
    printf("Examples:\n");
    printf("  aben run .\\examples\\showcase.abj\n");
    printf("  aben run .\\examples\\showcase.abj red blue\n");
    printf("  aben get harborweb\n");
    printf("  aben build\n");
    printf("  aben build .\\examples\\harbor\\server.abj .\\build\\harbor_server.exe\n");
    printf("  aben dll .\\tests\\cases\\dll\\sample_lib.abj .\\tests\\cases\\dll\\sample_lib.dll\n");
    printf("\nConfig:\n");
    printf("  If abenconfig.aben exists, run/build/check/dll/obj can use it as the default entry and dependency source.\n");
    printf("  Installed project dependencies live in .programdeps\\<alias> and can be imported like import \"harbor/harbor.abj\";\n");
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

static int run_doctor(void) {
    int failures = 0;
    const char *toolchain = "build\\toolchain_paths.txt";
    const char *runtime_dir = "build\\runtime";
    const char *prelude = "standabenoj\\prelude.abj";
    const char *harbor = "standabenoj\\harbor.abj";

    printf("Abenojur Doctor\n\n");

    printf("[%s] %s\n", path_exists(toolchain) ? "ok" : "missing", toolchain);
    failures += path_exists(toolchain) ? 0 : 1;

    printf("[%s] %s\n", path_exists(runtime_dir) ? "ok" : "missing", runtime_dir);
    failures += path_exists(runtime_dir) ? 0 : 1;

    printf("[%s] %s\n", path_exists(prelude) ? "ok" : "missing", prelude);
    failures += path_exists(prelude) ? 0 : 1;

    printf("[%s] %s\n", path_exists(harbor) ? "ok" : "missing", harbor);
    failures += path_exists(harbor) ? 0 : 1;

    if (failures == 0) {
        printf("\nEnvironment looks ready.\n");
        return 0;
    }

    printf("\nEnvironment is incomplete. Run .\\build.ps1 and verify the repository layout.\n");
    return 1;
}

static void print_warning(const char *message) {
    fprintf(stderr, "warning: %s\n", message);
}

static char *read_line_at(const char *path, size_t target_line) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return NULL;
    }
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

static const char *diagnostic_hint(const char *message) {
    if (message == NULL) {
        return NULL;
    }
    if (strstr(message, "expected ';'") != NULL) {
        return "Hint: finish the statement with ';'.";
    }
    if (strstr(message, "unknown task") != NULL || strstr(message, "unknown name") != NULL) {
        return "Hint: check the spelling, imports, and whether the task/name is declared before use.";
    }
    if (strstr(message, "type mismatch") != NULL) {
        return "Hint: the value you passed does not match what this operation expects.";
    }
    if (strstr(message, "expected parameter name") != NULL) {
        return "Hint: parameter names cannot use reserved words like from, bind, extern, task, if, or loop.";
    }
    if (strstr(message, "wrong number") != NULL) {
        return "Hint: compare the call arguments with the task or builtin declaration.";
    }
    if (strstr(message, "launch needs a direct task call") != NULL) {
        return "Hint: use launch with a direct task call, for example 'hold job = launch worker(1, 2);'.";
    }
    if (strstr(message, "task handle") != NULL) {
        return "Hint: store the result of launch in a variable and pass that handle into task_done/task_wait/await_*.";
    }
    if (strstr(message, "ffi") != NULL) {
        return "Hint: for extern ffi calls, check dll name, symbol name, parameter count, ffi types, and whether cstring arguments are text or valid pointers.";
    }
    if (strstr(message, "unsafe operation requires") != NULL) {
        return "Hint: wrap low-level memory, FFI, WinAPI, and direct extern calls inside unsafe { ... }.";
    }
    if (strstr(message, "use after free") != NULL) {
        return "Hint: once memory_free(name) runs, that name cannot be read, shown, returned, or reused.";
    }
    if (strstr(message, "double free") != NULL) {
        return "Hint: each owned allocation must be released exactly once.";
    }
    if (strstr(message, "locked variable cannot be changed") != NULL) {
        return "Hint: values declared with 'hold locked name = ...;' are immutable. Read them, but do not use change on that name or its fields.";
    }
    if (strstr(message, "locked variable cannot be consumed or transferred") != NULL) {
        return "Hint: locked values cannot be moved, freed, or passed into owner-consuming calls. Use a normal hold if the value must change ownership.";
    }
    if (strstr(message, "launch cannot capture owned memory") != NULL) {
        return "Hint: pass plain numbers/text/yes-no values into launch, or restructure the code so owned pointers stay in the original task.";
    }
    if (strstr(message, "launch cannot start an owner-returning task") != NULL) {
        return "Hint: in safe code, launch only tasks that return number/text/yes-no/nothing without transferring ownership.";
    }
    if (strstr(message, "allocated memory must be freed") != NULL ||
        strstr(message, "owned memory cannot escape") != NULL ||
        strstr(message, "owned memory cannot be overwritten") != NULL ||
        strstr(message, "owned memory cannot be copied") != NULL) {
        return "Hint: free owned pointers before leaving scope, returning, or assigning a new allocation into the same name.";
    }
    if (strstr(message, "owned memory cannot be passed by reference") != NULL ||
        strstr(message, "owned memory cannot be stored inside arrays") != NULL ||
        strstr(message, "owned memory cannot be stored inside records") != NULL) {
        return "Hint: in safe code, owned resources cannot be aliased into other containers or tasks unless the call explicitly consumes them.";
    }
    if (strstr(message, "imports must be resolved") != NULL) {
        return "Hint: build/run the entry file, not an intermediate imported file.";
    }
    if (strstr(message, "failed to read module file") != NULL) {
        return "Hint: import paths are resolved relative to the current .abj file. Check the path spelling and whether the file exists from that folder.";
    }
    if (strstr(message, "package import alias was not found") != NULL) {
        return "Hint: install the package with 'aben get <package>' or check whether .programdeps\\<alias> exists in the project.";
    }
    if (strstr(message, "failed to read abenconfig.aben") != NULL ||
        strstr(message, "abenconfig.aben is missing") != NULL ||
        strstr(message, "expected a single-quoted value") != NULL ||
        strstr(message, "invalid dependency entry") != NULL ||
        strstr(message, "type must be 'exe' or 'dlllib'") != NULL) {
        return "Hint: keep abenconfig.aben in the tag-based format with <compilemainfile>, optional <binname>/<type>, and dependency lines like 'harborweb && v=1-0-0'.";
    }
    if (strstr(message, "package not found in registry") != NULL) {
        return "Hint: check the package name in repolist.json or run aben get with a valid package like 'aben get harborweb'.";
    }
    if (strstr(message, "package version not found in registry") != NULL) {
        return "Hint: use a version that exists in repolist.json, or omit the version to install the latest one.";
    }
    if (strstr(message, "registry is unavailable") != NULL) {
        return "Hint: make sure the local packagemanagement mirror exists or that the GitHub registry URL is reachable.";
    }
    if (strstr(message, "failed to download package archive") != NULL ||
        strstr(message, "failed to extract package archive") != NULL ||
        strstr(message, "installed package is missing its declared entry file") != NULL) {
        return "Hint: the package mirror or archive may be incomplete. Re-run aben get, and verify packagemanagement\\AbenojurLang-PackageRepo\\packages.";
    }
    if (strstr(message, "failed to resolve import path") != NULL) {
        return "Hint: the import path could not be expanded to a real file path. Check for invalid relative segments and Windows path issues.";
    }
    if (strstr(message, "import cycle detected") != NULL) {
        return "Hint: A imports B and B imports A, directly or indirectly. Move shared code into a third module and import that instead.";
    }
    if (strstr(message, "lld-link failed while linking the standalone executable") != NULL ||
        strstr(message, "lld-link failed while linking the packaged dll") != NULL) {
        return "Hint: close the generated .exe/.dll if it is still running, then rerun the build. If that is not the issue, rebuild the toolchain with build.ps1.";
    }
    if (strstr(message, "failed to create build directory") != NULL) {
        return "Hint: make sure the project folder is writable and no process is locking the build directory.";
    }
    if (strstr(message, "missing build\\toolchain_paths.txt") != NULL ||
        strstr(message, "incomplete build toolchain configuration") != NULL) {
        return "Hint: run .\\build.ps1 before using aben build, dll, or obj.";
    }
    if (strstr(message, "shared task return type mismatch") != NULL) {
        return "Hint: the returned value from the shared task must match the declared ABI type exactly, for example number/bool/cstring.";
    }
    if (strstr(message, "shared task received too few arguments") != NULL) {
        return "Hint: the caller passed fewer arguments than the exported shared task expects.";
    }
    if (strstr(message, "failed to decode packaged") != NULL) {
        return "Hint: the generated binary payload could not be loaded back into the packaged runtime. Rebuild the binary and avoid modifying the executable after build.";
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
    if (strstr(message, "double free") != NULL) {
        return "Detail: one owner was released more than once.";
    }
    if (strstr(message, "locked variable cannot be changed") != NULL) {
        return "Detail: this binding was declared with 'hold locked', so writes to the variable itself and to fields under it are rejected.";
    }
    if (strstr(message, "locked variable cannot be consumed or transferred") != NULL) {
        return "Detail: this binding is immutable and ownership-stable, so consuming operations like free/owner transfer are rejected.";
    }
    if (strstr(message, "owned memory cannot be passed through a safe task call unless the parameter is declared as owner") != NULL) {
        return "Detail: this task call would create an unsafe alias. Mark the parameter as owner to consume it, or borrow to read it without ownership transfer.";
    }
    if (strstr(message, "owned memory cannot escape a task in the safe subset") != NULL) {
        return "Detail: the task is returning or leaking an owned resource without an explicit ownership contract.";
    }
    if (strstr(message, "unsafe operation requires unsafe { ... }") != NULL) {
        return "Detail: this operation touches low-level memory, FFI, WinAPI, or direct native server APIs that are outside the safe subset.";
    }
    if (strstr(message, "task finished with a different result type") != NULL) {
        return "Detail: the launched task returned a different kind of value than the await_* helper you used.";
    }
    if (strstr(message, "failed to read module file") != NULL) {
        return "Detail: the compiler could not open the imported file from the resolved location.";
    }
    if (strstr(message, "package import alias was not found") != NULL) {
        return "Detail: the import started with a package alias, but no installed dependency directory matched that alias under .programdeps.";
    }
    if (strstr(message, "registry is unavailable") != NULL) {
        return "Detail: the package manager could not find a local registry mirror and also could not download the remote package index.";
    }
    if (strstr(message, "package version not found in registry") != NULL) {
        return "Detail: the package exists, but the requested version string was not listed in the registry.";
    }
    if (strstr(message, "lld-link failed while linking") != NULL) {
        return "Detail: the native link step failed after the Aben object was emitted. This is usually an output lock, missing runtime lib, or Windows toolchain issue.";
    }
    return NULL;
}

static void print_diagnostic(const char *path, const Diagnostic *diagnostic) {
    fprintf(stderr, "%s:%zu:%zu: error: %s\n", path, diagnostic->line, diagnostic->column, diagnostic->message);
    char *line = read_line_at(path, diagnostic->line);
    if (line != NULL) {
        fprintf(stderr, "  %s\n", line);
        fprintf(stderr, "  ");
        for (size_t index = 1; index < diagnostic->column; ++index) {
            fputc(line[index - 1] == '\t' ? '\t' : ' ', stderr);
        }
        fprintf(stderr, "^\n");
        free(line);
    }
    const char *hint = diagnostic_hint(diagnostic->message);
    const char *detail = diagnostic_detail(diagnostic->message);
    if (detail != NULL) {
        fprintf(stderr, "%s\n", detail);
    }
    if (hint != NULL) {
        fprintf(stderr, "%s\n", hint);
    }
}

static char *derive_output_path(const char *input_path) {
    size_t length = strlen(input_path);
    const char *dot = strrchr(input_path, '.');
    size_t stem_length = dot != NULL ? (size_t)(dot - input_path) : length;

    char *output_path = (char *)malloc(stem_length + 5);
    if (output_path == NULL) {
        return NULL;
    }

    memcpy(output_path, input_path, stem_length);
    memcpy(output_path + stem_length, ".exe", 5);
    return output_path;
}

static char *derive_output_path_with_ext(const char *input_path, const char *extension) {
    size_t length = strlen(input_path);
    const char *dot = strrchr(input_path, '.');
    size_t stem_length = dot != NULL ? (size_t)(dot - input_path) : length;
    size_t ext_length = strlen(extension);

    char *output_path = (char *)malloc(stem_length + ext_length + 1);
    if (output_path == NULL) {
        return NULL;
    }

    memcpy(output_path, input_path, stem_length);
    memcpy(output_path + stem_length, extension, ext_length + 1);
    return output_path;
}

static bool looks_like_abj_path(const char *path) {
    if (path == NULL) {
        return false;
    }
    size_t length = strlen(path);
    return length >= 4 && _stricmp(path + length - 4, ".abj") == 0;
}

static bool looks_like_output_path(const char *path, const char *extension) {
    if (path == NULL) {
        return false;
    }
    size_t length = strlen(path);
    size_t ext_length = strlen(extension);
    return length >= ext_length && _stricmp(path + length - ext_length, extension) == 0;
}

static char *derive_config_named_output(const AbenProjectConfig *config, const char *extension) {
    const char *name = config != NULL && config->bin_name != NULL ? config->bin_name : "aben_program";
    if (strchr(name, '\\') != NULL || strchr(name, '/') != NULL || strchr(name, ':') != NULL) {
        size_t length = strlen(name);
        size_t ext_length = strlen(extension);
        if (length >= ext_length && _stricmp(name + length - ext_length, extension) == 0) {
            return _strdup(name);
        }
        char *output = (char *)malloc(length + ext_length + 1);
        if (output == NULL) {
            return NULL;
        }
        memcpy(output, name, length);
        memcpy(output + length, extension, ext_length + 1);
        return output;
    }

    size_t name_length = strlen(name);
    size_t ext_length = strlen(extension);
    char *output = (char *)malloc(strlen("build\\") + name_length + ext_length + 1);
    if (output == NULL) {
        return NULL;
    }
    memcpy(output, "build\\", strlen("build\\"));
    memcpy(output + strlen("build\\"), name, name_length);
    memcpy(output + strlen("build\\") + name_length, extension, ext_length + 1);
    return output;
}

static void print_simple_error_with_help(const char *message) {
    fprintf(stderr, "error: %s\n", message);
    const char *detail = diagnostic_detail(message);
    const char *hint = diagnostic_hint(message);
    if (detail != NULL) {
        fprintf(stderr, "%s\n", detail);
    }
    if (hint != NULL) {
        fprintf(stderr, "%s\n", hint);
    }
}

static char *derive_run_output_path(const char *input_path) {
    const char *base = input_path;
    const char *last_slash = strrchr(input_path, '\\');
    const char *last_forward = strrchr(input_path, '/');
    size_t stem_length = 0;
    char stem[512];

    if (last_slash != NULL && last_slash + 1 > base) {
        base = last_slash + 1;
    }
    if (last_forward != NULL && last_forward + 1 > base) {
        base = last_forward + 1;
    }

    const char *dot = strrchr(base, '.');
    stem_length = dot != NULL ? (size_t)(dot - base) : strlen(base);
    if (stem_length >= sizeof(stem)) {
        stem_length = sizeof(stem) - 1;
    }
    memcpy(stem, base, stem_length);
    stem[stem_length] = '\0';

    for (size_t index = 0; index < stem_length; ++index) {
        if (stem[index] == '.' || stem[index] == ' ' || stem[index] == ':' ||
            stem[index] == '\\' || stem[index] == '/') {
            stem[index] = '_';
        }
    }

    {
        char path[768];
        if (snprintf(path, sizeof(path), "build\\aben_run_%s.exe", stem) < 0) {
            return NULL;
        }
        return _strdup(path);
    }
}

static bool append_command_piece(char *command, size_t size, const char *piece) {
    size_t used = strlen(command);
    size_t needed = strlen(piece);
    if (used + needed + 1 >= size) {
        return false;
    }
    memcpy(command + used, piece, needed + 1);
    return true;
}

static bool append_quoted_command_arg(char *command, size_t size, const char *argument) {
    const char *safe = argument != NULL ? argument : "";
    if (!append_command_piece(command, size, "\"")) {
        return false;
    }
    for (const char *cursor = safe; *cursor != '\0'; ++cursor) {
        char chunk[3];
        if (*cursor == '"') {
            chunk[0] = '\\';
            chunk[1] = '"';
            chunk[2] = '\0';
        } else {
            chunk[0] = *cursor;
            chunk[1] = '\0';
        }
        if (!append_command_piece(command, size, chunk)) {
            return false;
        }
    }
    return append_command_piece(command, size, "\"");
}

static int execute_native_program(const char *exe_path, int program_argc, char **program_argv) {
    char command[8192];
    command[0] = '\0';

    if (!append_command_piece(command, sizeof(command), "cmd /c \"") ||
        !append_quoted_command_arg(command, sizeof(command), exe_path)) {
        fprintf(stderr, "failed to create native run command\n");
        return 1;
    }

    for (int index = 1; index < program_argc; ++index) {
        if (!append_command_piece(command, sizeof(command), " ") ||
            !append_quoted_command_arg(command, sizeof(command), program_argv[index])) {
            fprintf(stderr, "failed to append program argument to native run command\n");
            return 1;
        }
    }

    if (!append_command_piece(command, sizeof(command), "\"")) {
        fprintf(stderr, "failed to finalize native run command\n");
        return 1;
    }

    return system(command);
}

static char *read_entire_file(const char *path, size_t *out_length) {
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
    *out_length = (size_t)size;
    return buffer;
}

static bool program_has_zero_arg_start(const Program *program) {
    if (program == NULL) {
        return false;
    }
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt != NULL &&
            stmt->kind == STMT_TASK &&
            stmt->as.task.name.length == 5 &&
            strncmp(stmt->as.task.name.start, "start", 5) == 0 &&
            stmt->as.task.parameter_count == 0) {
            return true;
        }
    }
    return false;
}

static int run_command(const char *command,
                       const char *path,
                       const char *output_path,
                       int program_argc,
                       char **program_argv) {
    Diagnostic diagnostic;
    char *diagnostic_path = NULL;
    Program program;
    if (!load_program_with_imports(path, &program, &diagnostic, &diagnostic_path)) {
        print_diagnostic(diagnostic_path != NULL ? diagnostic_path : path, &diagnostic);
        free(diagnostic_path);
        return 1;
    }

    int exit_code = 0;
    if (!check_program_safety(&program, &diagnostic)) {
        print_diagnostic(diagnostic_path != NULL ? diagnostic_path : path, &diagnostic);
        free_program(&program);
        free(diagnostic_path);
        return 1;
    }
    if ((strcmp(command, "run") == 0 || strcmp(command, "build") == 0) &&
        !program_has_zero_arg_start(&program)) {
        print_warning("no zero-argument 'start' task was found; this command will load the file but nothing user-facing may execute");
    }
    if (strcmp(command, "check") == 0) {
        printf("check passed: %s\n", path);
    } else if (strcmp(command, "ast") == 0) {
        print_program_ast(&program);
    } else if (strcmp(command, "run") == 0) {
        SourceView source;
        char *run_output_path = derive_run_output_path(path);
        if (run_output_path == NULL) {
            fprintf(stderr, "failed to derive temporary run output path\n");
            free_program(&program);
            free(diagnostic_path);
            return 1;
        }
        source.path = path;
        source.source = read_entire_file(path, &source.length);
        if (source.source == NULL) {
            fprintf(stderr, "failed to read source file for native run metadata\n");
            free(run_output_path);
            free_program(&program);
            free(diagnostic_path);
            return 1;
        }
        if (!compile_source_to_exe(&source, &program, run_output_path, &diagnostic)) {
            print_diagnostic(diagnostic_path != NULL ? diagnostic_path : path, &diagnostic);
            exit_code = 1;
        } else {
            exit_code = execute_native_program(run_output_path, program_argc, program_argv);
        }
        free((void *)source.source);
        free(run_output_path);
    } else if (strcmp(command, "build") == 0 || strcmp(command, "obj") == 0 || strcmp(command, "dll") == 0) {
        SourceView source;
        source.path = path;
        source.source = read_entire_file(path, &source.length);
        if (source.source == NULL) {
            fprintf(stderr, "failed to read source file for native compilation metadata\n");
            free_program(&program);
            free(diagnostic_path);
            return 1;
        }
        bool compiled = strcmp(command, "obj") == 0
                            ? compile_source_to_obj(&source, &program, output_path, &diagnostic)
                            : strcmp(command, "dll") == 0
                                  ? compile_source_to_dll(&source, &program, output_path, &diagnostic)
                                  : compile_source_to_exe(&source, &program, output_path, &diagnostic);
        free((void *)source.source);
        if (!compiled) {
            print_diagnostic(diagnostic_path != NULL ? diagnostic_path : path, &diagnostic);
            exit_code = 1;
        } else {
            printf("built %s\n", output_path);
        }
    } else {
        fprintf(stderr, "unknown command '%s'\n", command);
        exit_code = 1;
    }

    free_program(&program);
    free(diagnostic_path);
    return exit_code;
}

int main(int argc, char **argv) {
    if (argc == 1) {
        print_help();
        return 0;
    }

    if (argc == 2 &&
        (strcmp(argv[1], "help") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0)) {
        print_help();
        return 0;
    }

    if (argc == 2 && strcmp(argv[1], "doctor") == 0) {
        return run_doctor();
    }

    if (argc == 2 &&
        (strcmp(argv[1], "version") == 0 || strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0)) {
        printf("Abenojur Lang CLI 1.0-preview\n");
        return 0;
    }

    const char *command = argv[1];
    char *project_root = NULL;
    char *tool_repo_root = NULL;
    char *config_error = NULL;
    AbenProjectConfig config;
    memset(&config, 0, sizeof(config));

    if (!aben_get_current_directory(&project_root)) {
        fprintf(stderr, "failed to resolve current project directory\n");
        return 1;
    }
    aben_find_repo_root_from_tool(argv[0], &tool_repo_root);

    if (strcmp(command, "get") == 0) {
        if (argc < 3 || argc > 4) {
            fprintf(stderr, "usage: aben get <package> [version]\n");
            fprintf(stderr, "try: aben help\n");
            free(project_root);
            free(tool_repo_root);
            return 1;
        }
        bool used_latest = false;
        char *resolved_version = NULL;
        char *warning_message = NULL;
        char *package_error = NULL;
        const char *requested_version = argc == 4 ? argv[3] : NULL;
        bool ok = aben_install_package(project_root,
                                       tool_repo_root,
                                       argv[2],
                                       requested_version,
                                       requested_version == NULL,
                                       &used_latest,
                                       &resolved_version,
                                       &package_error,
                                       &warning_message);
        if (!ok) {
            print_simple_error_with_help(package_error != NULL ? package_error : "failed to install package");
            free(package_error);
            free(warning_message);
            free(resolved_version);
            free(project_root);
            free(tool_repo_root);
            return 1;
        }
        if (warning_message != NULL) {
            print_warning(warning_message);
        }
        printf("installed %s %s\n", argv[2], resolved_version != NULL ? resolved_version : "(unknown)");
        if (used_latest && resolved_version != NULL) {
            printf("resolved latest -> %s\n", resolved_version);
        }
        free(package_error);
        free(warning_message);
        free(resolved_version);
        free(project_root);
        free(tool_repo_root);
        return 0;
    }

    if (!aben_load_project_config(project_root, &config, &config_error)) {
        print_simple_error_with_help(config_error != NULL ? config_error : "failed to load abenconfig.aben");
        free(config_error);
        aben_free_project_config(&config);
        free(project_root);
        free(tool_repo_root);
        return 1;
    }
    free(config_error);

    const char *input_path = NULL;
    const char *effective_command = command;
    const char *explicit_output_path = NULL;
    char *derived_output = NULL;
    const char *output_path = NULL;
    int program_argc = 0;
    char **program_argv = NULL;
    char **synthetic_argv = NULL;
    if (strcmp(command, "run") == 0) {
        if (argc >= 3 && looks_like_abj_path(argv[2])) {
            input_path = argv[2];
            program_argc = argc - 2;
            synthetic_argv = (char **)calloc((size_t)program_argc, sizeof(char *));
            if (synthetic_argv == NULL) {
                fprintf(stderr, "failed to prepare program arguments\n");
                goto cleanup_fail;
            }
            synthetic_argv[0] = (char *)input_path;
            for (int index = 3; index < argc; ++index) {
                synthetic_argv[index - 2] = argv[index];
            }
            program_argv = synthetic_argv;
        } else if (config.exists) {
            if (config.type == ABEN_CONFIG_TYPE_DLLLIB) {
                print_simple_error_with_help("type must be 'exe' when using aben run without an explicit file");
                goto cleanup_fail;
            }
            input_path = config.compile_main_file;
            program_argc = argc - 1;
            synthetic_argv = (char **)calloc((size_t)program_argc, sizeof(char *));
            if (synthetic_argv == NULL) {
                fprintf(stderr, "failed to prepare program arguments\n");
                goto cleanup_fail;
            }
            synthetic_argv[0] = (char *)input_path;
            for (int index = 2; index < argc; ++index) {
                synthetic_argv[index - 1] = argv[index];
            }
            program_argv = synthetic_argv;
        } else {
            fprintf(stderr, "usage: aben run <file.abj> [program args...]\n");
            fprintf(stderr, "try: aben help\n");
            goto cleanup_fail;
        }
    } else if (strcmp(command, "build") == 0 || strcmp(command, "dll") == 0 || strcmp(command, "obj") == 0 ||
               strcmp(command, "check") == 0 || strcmp(command, "ast") == 0) {
        if (argc >= 3 && looks_like_abj_path(argv[2])) {
            input_path = argv[2];
            if ((strcmp(command, "build") == 0 || strcmp(command, "dll") == 0 || strcmp(command, "obj") == 0) && argc >= 4) {
                explicit_output_path = argv[3];
            } else if (argc > 3) {
                fprintf(stderr, "too many arguments for %s\n", command);
                fprintf(stderr, "try: aben help\n");
                goto cleanup_fail;
            }
        } else if (config.exists) {
            input_path = config.compile_main_file;
            if (strcmp(command, "build") == 0 && config.type == ABEN_CONFIG_TYPE_DLLLIB) {
                effective_command = "dll";
            }
            if ((strcmp(effective_command, "build") == 0 || strcmp(effective_command, "dll") == 0 || strcmp(effective_command, "obj") == 0) && argc >= 3) {
                explicit_output_path = argv[2];
            } else if (argc > 2) {
                fprintf(stderr, "too many arguments for %s\n", command);
                fprintf(stderr, "try: aben help\n");
                goto cleanup_fail;
            }
        } else {
            fprintf(stderr, "usage: aben <check|ast|build|dll|obj> <file.abj> [output]\n");
            fprintf(stderr, "try: aben help\n");
            goto cleanup_fail;
        }
    } else {
        fprintf(stderr, "unknown command '%s'\n", command);
        fprintf(stderr, "try: aben help\n");
        goto cleanup_fail;
    }

    if (config.exists) {
        char *deps_error = NULL;
        char *deps_warning = NULL;
        if (!aben_ensure_config_dependencies(project_root, tool_repo_root, &config, &deps_error, &deps_warning)) {
            print_simple_error_with_help(deps_error != NULL ? deps_error : "failed to install project dependencies");
            free(deps_error);
            free(deps_warning);
            goto cleanup_fail;
        }
        if (deps_warning != NULL) {
            print_warning(deps_warning);
        }
        free(deps_error);
        free(deps_warning);
    }

    if (strcmp(effective_command, "build") == 0) {
        if (explicit_output_path != NULL) {
            if (!looks_like_output_path(explicit_output_path, ".exe")) {
                fprintf(stderr, "build expects an .exe output path\n");
                goto cleanup_fail;
            }
            output_path = explicit_output_path;
        } else if (config.exists && config.bin_name != NULL) {
            derived_output = derive_config_named_output(&config, ".exe");
            output_path = derived_output;
        } else {
            derived_output = derive_output_path(input_path);
            output_path = derived_output;
        }
    } else if (strcmp(effective_command, "dll") == 0) {
        if (explicit_output_path != NULL) {
            if (!looks_like_output_path(explicit_output_path, ".dll")) {
                fprintf(stderr, "dll expects a .dll output path\n");
                goto cleanup_fail;
            }
            output_path = explicit_output_path;
        } else if (config.exists && config.bin_name != NULL) {
            derived_output = derive_config_named_output(&config, ".dll");
            output_path = derived_output;
        } else {
            derived_output = derive_output_path_with_ext(input_path, ".dll");
            output_path = derived_output;
        }
    } else if (strcmp(effective_command, "obj") == 0) {
        if (explicit_output_path != NULL) {
            if (!looks_like_output_path(explicit_output_path, ".obj")) {
                fprintf(stderr, "obj expects an .obj output path\n");
                goto cleanup_fail;
            }
            output_path = explicit_output_path;
        } else if (config.exists && config.bin_name != NULL) {
            derived_output = derive_config_named_output(&config, ".obj");
            output_path = derived_output;
        } else {
            derived_output = derive_output_path_with_ext(input_path, ".obj");
            output_path = derived_output;
        }
    }

    if ((strcmp(effective_command, "build") == 0 || strcmp(effective_command, "dll") == 0 || strcmp(effective_command, "obj") == 0) &&
        output_path == NULL) {
        fprintf(stderr, "failed to derive output path\n");
        goto cleanup_fail;
    }

    {
        int exit_code = run_command(effective_command, input_path, output_path, program_argc, program_argv);
        free(synthetic_argv);
        free(derived_output);
        aben_free_project_config(&config);
        free(project_root);
        free(tool_repo_root);
        return exit_code;
    }

cleanup_fail:
    free(synthetic_argv);
    free(derived_output);
    aben_free_project_config(&config);
    free(project_root);
    free(tool_repo_root);
    return 1;
}
