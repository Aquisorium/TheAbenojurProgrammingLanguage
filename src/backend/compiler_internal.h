#ifndef ABENOJUR_COMPILER_INTERNAL_H
#define ABENOJUR_COMPILER_INTERNAL_H

#include "compiler.h"

typedef enum {
    NATIVE_TYPE_UNKNOWN = -1,
    NATIVE_TYPE_NUMBER = 0,
    NATIVE_TYPE_BOOL = 1,
    NATIVE_TYPE_STRING = 2,
    NATIVE_TYPE_NOTHING = 3,
    NATIVE_TYPE_ARRAY_NUMBER = 4,
    NATIVE_TYPE_ARRAY_BOOL = 5,
    NATIVE_TYPE_RECORD = 6
} NativeType;

typedef struct {
    Token name;
    Token *parameters;
    FfiType *ffi_parameter_types;
    size_t parameter_count;
    Stmt *body;
    const char *extern_library;
    const char *extern_symbol;
    FfiType extern_return_type;
    NativeType *parameter_types;
    NativeType return_type;
    bool saw_return;
    bool reachable;
} FunctionInfo;

bool infer_program_types(Program *program, FunctionInfo **out_functions, size_t *out_count, Diagnostic *diagnostic);
bool assign_data_labels(Program *program, Diagnostic *diagnostic);
bool emit_assembly(const SourceView *source,
                   Program *program,
                   FunctionInfo *functions,
                   size_t function_count,
                   const char *asm_path,
                   Diagnostic *diagnostic);
void optimize_program_constants(Program *program);

#endif
