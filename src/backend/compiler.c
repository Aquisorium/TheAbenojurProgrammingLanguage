#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "compiler_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    Token name;
    const char *path;
} LibraryInfo;

typedef struct RecordInfo {
    Token name;
    Token *fields;
    size_t field_count;
    NativeType *field_types;
} RecordInfo;

typedef struct {
    Token name;
    NativeType type;
    int record_index;
    int depth;
} LocalType;

typedef struct {
    LocalType *items;
    size_t count;
    size_t capacity;
} LocalTypeList;

typedef struct {
    Program *program;
    FunctionInfo *functions;
    size_t function_count;
    struct RecordInfo *records;
    size_t record_count;
    Diagnostic *diagnostic;
    bool changed;
    FunctionInfo *current_function;
    LocalTypeList locals;
    int depth;
} InferState;

typedef struct {
    Token name;
    NativeType type;
    int record_index;
    int slot;
    int depth;
} LocalSlot;

typedef struct {
    FILE *file;
    Program *program;
    Diagnostic *diagnostic;
    FunctionInfo *functions;
    size_t function_count;
    struct RecordInfo *records;
    size_t record_count;
    FunctionInfo *function;
    LocalSlot *locals;
    size_t local_count;
    size_t local_capacity;
    int depth;
    int slot_count;
    int temp_base_slot;
    int temp_capacity;
    int temp_top;
    int label_counter;
    char end_label[64];
    int break_labels[32];
    int continue_labels[32];
    int loop_kinds[32];
    int loop_depth;
} CodegenState;

static void set_error(Diagnostic *diagnostic, Token token, const char *message) {
    diagnostic->message = message;
    diagnostic->line = token.line;
    diagnostic->column = token.column;
}

static bool token_equals_cstr(Token token, const char *text) {
    size_t length = strlen(text);
    return token.length == length && strncmp(token.start, text, length) == 0;
}

static bool token_equals(Token left, Token right) {
    return left.length == right.length && strncmp(left.start, right.start, left.length) == 0;
}

static int find_record_index(RecordInfo *records, size_t record_count, Token name) {
    for (size_t index = 0; index < record_count; ++index) {
        if (token_equals(records[index].name, name)) {
            return (int)index;
        }
    }
    return -1;
}

static int find_record_field(RecordInfo *record, Token field_name) {
    if (record == NULL) {
        return -1;
    }
    for (size_t index = 0; index < record->field_count; ++index) {
        if (token_equals(record->fields[index], field_name)) {
            return (int)index;
        }
    }
    return -1;
}

static bool lookup_choice_value(Program *program, Token choice_name, Token variant_name, int64_t *out_value) {
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_CHOICE || !token_equals(stmt->as.choice_stmt.name, choice_name)) {
            continue;
        }
        for (size_t variant = 0; variant < stmt->as.choice_stmt.variant_count; ++variant) {
            if (token_equals(stmt->as.choice_stmt.variants[variant].name, variant_name)) {
                *out_value = stmt->as.choice_stmt.variants[variant].value;
                return true;
            }
        }
        return false;
    }
    return false;
}

static bool gather_record_info(Program *program, RecordInfo **out_records, size_t *out_count, Diagnostic *diagnostic) {
    size_t count = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        if (program->statements.items[index]->kind == STMT_RECORD) {
            count += 1;
        }
    }
    RecordInfo *records = count > 0 ? (RecordInfo *)calloc(count, sizeof(RecordInfo)) : NULL;
    if (count > 0 && records == NULL) {
        diagnostic->message = "failed to allocate record table";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    size_t record_index = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_RECORD) {
            continue;
        }
        records[record_index].name = stmt->as.record_stmt.name;
        records[record_index].fields = stmt->as.record_stmt.fields;
        records[record_index].field_count = stmt->as.record_stmt.field_count;
        if (stmt->as.record_stmt.field_count > 0) {
            records[record_index].field_types = (NativeType *)malloc(stmt->as.record_stmt.field_count * sizeof(NativeType));
            if (records[record_index].field_types == NULL) {
                for (size_t inner = 0; inner < record_index; ++inner) {
                    free(records[inner].field_types);
                }
                free(records);
                diagnostic->message = "failed to allocate record fields";
                diagnostic->line = 1;
                diagnostic->column = 1;
                return false;
            }
            for (size_t field = 0; field < stmt->as.record_stmt.field_count; ++field) {
                records[record_index].field_types[field] = NATIVE_TYPE_UNKNOWN;
            }
        }
        record_index += 1;
    }
    *out_records = records;
    *out_count = count;
    return true;
}

static void free_record_info(RecordInfo *records, size_t record_count) {
    for (size_t index = 0; index < record_count; ++index) {
        free(records[index].field_types);
    }
    free(records);
}

static uint64_t fnv1a64_bytes(const char *text, size_t length) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t index = 0; index < length; ++index) {
        hash ^= (unsigned char)text[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static NativeType native_type_from_ffi(FfiType type) {
    switch (type) {
        case FFI_TYPE_CSTRING:
            return NATIVE_TYPE_STRING;
        case FFI_TYPE_BOOL:
            return NATIVE_TYPE_BOOL;
        case FFI_TYPE_VOID:
            return NATIVE_TYPE_NOTHING;
        case FFI_TYPE_NUMBER:
        case FFI_TYPE_PTR:
        default:
            return NATIVE_TYPE_NUMBER;
    }
}

static bool ffi_argument_accepts(FfiType ffi_type, NativeType argument_type) {
    if (argument_type == NATIVE_TYPE_UNKNOWN) {
        return true;
    }

    switch (ffi_type) {
        case FFI_TYPE_CSTRING:
            return argument_type == NATIVE_TYPE_STRING || argument_type == NATIVE_TYPE_NUMBER;
        case FFI_TYPE_BOOL:
            return argument_type == NATIVE_TYPE_BOOL || argument_type == NATIVE_TYPE_NUMBER;
        case FFI_TYPE_VOID:
            return argument_type == NATIVE_TYPE_NOTHING;
        case FFI_TYPE_PTR:
        case FFI_TYPE_NUMBER:
        default:
            return argument_type == NATIVE_TYPE_NUMBER;
    }
}

static bool classify_native_builtin(Token name,
                                    const char **symbol,
                                    NativeType *return_type,
                                    NativeType parameter_types[7],
                                    size_t *parameter_count) {
    if (token_equals_cstr(name, "args_count")) {
        *symbol = "aben_args_count";
        *return_type = NATIVE_TYPE_NUMBER;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "arg_at")) {
        *symbol = "aben_arg_at";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "task_done")) {
        *symbol = "aben_async_done";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "task_wait")) {
        *symbol = "aben_async_wait";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "task_error")) {
        *symbol = "aben_async_error";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "await_number")) {
        *symbol = "aben_async_await";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "await_bool")) {
        *symbol = "aben_async_await";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "await_text")) {
        *symbol = "aben_async_await";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "await_done")) {
        *symbol = "aben_async_await";
        *return_type = NATIVE_TYPE_NOTHING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_alloc")) {
        *symbol = "aben_memory_alloc";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_free")) {
        *symbol = "aben_memory_free";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_fill")) {
        *symbol = "aben_memory_fill";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "memory_copy")) {
        *symbol = "aben_memory_copy";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "memory_read8")) {
        *symbol = "aben_memory_read8";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_write8")) {
        *symbol = "aben_memory_write8";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "memory_read32")) {
        *symbol = "aben_memory_read32";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_write32")) {
        *symbol = "aben_memory_write32";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "memory_read64")) {
        *symbol = "aben_memory_read64";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_write64")) {
        *symbol = "aben_memory_write64";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_address")) {
        *symbol = "aben_text_address";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "memory_read_cstring")) {
        *symbol = "aben_memory_read_cstring";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "ffi_load_library")) {
        *symbol = "aben_ffi_load_library";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "ffi_free_library")) {
        *symbol = "aben_ffi_free_library";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "ffi_get_symbol")) {
        *symbol = "aben_ffi_get_symbol";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "ffi_last_error")) {
        *symbol = "aben_ffi_last_error";
        *return_type = NATIVE_TYPE_NUMBER;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "ffi_last_error_text")) {
        *symbol = "aben_ffi_last_error_text";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call0")) {
        *symbol = "aben_ffi_call0";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call1")) {
        *symbol = "aben_ffi_call1";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call2")) {
        *symbol = "aben_ffi_call2";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call3")) {
        *symbol = "aben_ffi_call3";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        parameter_types[3] = NATIVE_TYPE_NUMBER;
        *parameter_count = 4;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call4")) {
        *symbol = "aben_ffi_call4";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        parameter_types[3] = NATIVE_TYPE_NUMBER;
        parameter_types[4] = NATIVE_TYPE_NUMBER;
        *parameter_count = 5;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call5")) {
        *symbol = "aben_ffi_call5";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        parameter_types[3] = NATIVE_TYPE_NUMBER;
        parameter_types[4] = NATIVE_TYPE_NUMBER;
        parameter_types[5] = NATIVE_TYPE_NUMBER;
        *parameter_count = 6;
        return true;
    }
    if (token_equals_cstr(name, "ffi_call6")) {
        *symbol = "aben_ffi_call6";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        parameter_types[3] = NATIVE_TYPE_NUMBER;
        parameter_types[4] = NATIVE_TYPE_NUMBER;
        parameter_types[5] = NATIVE_TYPE_NUMBER;
        parameter_types[6] = NATIVE_TYPE_NUMBER;
        *parameter_count = 7;
        return true;
    }
    if (token_equals_cstr(name, "http_status")) {
        *symbol = "aben_http_status";
        *return_type = NATIVE_TYPE_NUMBER;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "crypto_random_number")) {
        *symbol = "aben_crypto_random_number";
        *return_type = NATIVE_TYPE_NUMBER;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "crypto_random_between")) {
        *symbol = "aben_crypto_random_between";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "crypto_random_hex")) {
        *symbol = "aben_crypto_random_hex";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "crypto_uuid_v4")) {
        *symbol = "aben_crypto_uuid_v4";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "crypto_sha1")) {
        *symbol = "aben_crypto_sha1";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "crypto_sha256")) {
        *symbol = "aben_crypto_sha256";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "crypto_sha512")) {
        *symbol = "aben_crypto_sha512";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "crypto_md5")) {
        *symbol = "aben_crypto_md5";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "input")) {
        *symbol = "aben_input";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "file_exists")) {
        *symbol = "aben_file_exists";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "delete_file")) {
        *symbol = "aben_delete_file";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "copy_file")) {
        *symbol = "aben_copy_file";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "move_file")) {
        *symbol = "aben_move_file";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "make_dir")) {
        *symbol = "aben_make_dir";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "dir_exists")) {
        *symbol = "aben_dir_exists";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "file_size")) {
        *symbol = "aben_file_size";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "current_dir")) {
        *symbol = "aben_current_dir";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "set_current_dir")) {
        *symbol = "aben_set_current_dir";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "read_text")) {
        *symbol = "aben_read_text";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "write_text")) {
        *symbol = "aben_write_text";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "append_text")) {
        *symbol = "aben_append_text";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_upper")) {
        *symbol = "aben_text_upper";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "text_lower")) {
        *symbol = "aben_text_lower";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "text_contains")) {
        *symbol = "aben_text_contains";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_starts_with")) {
        *symbol = "aben_text_starts_with";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_ends_with")) {
        *symbol = "aben_text_ends_with";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_find")) {
        *symbol = "aben_text_find";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_trim")) {
        *symbol = "aben_text_trim";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "text_before")) {
        *symbol = "aben_text_before";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_after")) {
        *symbol = "aben_text_after";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "text_replace")) {
        *symbol = "aben_text_replace";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        parameter_types[2] = NATIVE_TYPE_STRING;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "math_pow")) {
        *symbol = "aben_math_pow";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "math_sqrt_floor")) {
        *symbol = "aben_math_sqrt_floor";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "math_max")) {
        *symbol = "aben_math_max";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "math_min")) {
        *symbol = "aben_math_min";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "math_clamp")) {
        *symbol = "aben_math_clamp";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "http_get")) {
        *symbol = "aben_http_get";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "http_post")) {
        *symbol = "aben_http_post";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "http_clear_headers")) {
        *symbol = "aben_http_clear_headers";
        *return_type = NATIVE_TYPE_BOOL;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "http_add_header")) {
        *symbol = "aben_http_add_header";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "http_send")) {
        *symbol = "aben_http_send";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        parameter_types[2] = NATIVE_TYPE_STRING;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "http_response_headers")) {
        *symbol = "aben_http_response_headers";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "http_status_text")) {
        *symbol = "aben_http_status_text";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "http_last_header")) {
        *symbol = "aben_http_last_header";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "http_url_encode")) {
        *symbol = "aben_http_url_encode";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_reply_once")) {
        *symbol = "aben_webserver_reply_once";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "webserver_accept_once")) {
        *symbol = "aben_webserver_accept_once";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_reply_last")) {
        *symbol = "aben_webserver_reply_last";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_method")) {
        *symbol = "aben_webserver_last_method";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_path")) {
        *symbol = "aben_webserver_last_path";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_query")) {
        *symbol = "aben_webserver_last_query";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_body")) {
        *symbol = "aben_webserver_last_body";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_all_headers")) {
        *symbol = "aben_webserver_all_headers";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_header")) {
        *symbol = "aben_webserver_last_header";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_last_remote_address")) {
        *symbol = "aben_webserver_last_remote_address";
        *return_type = NATIVE_TYPE_STRING;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_set_status")) {
        *symbol = "aben_webserver_set_status";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_clear_headers")) {
        *symbol = "aben_webserver_clear_headers";
        *return_type = NATIVE_TYPE_BOOL;
        *parameter_count = 0;
        return true;
    }
    if (token_equals_cstr(name, "webserver_add_header")) {
        *symbol = "aben_webserver_add_header";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "webserver_set_status_text")) {
        *symbol = "aben_webserver_set_status_text";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_bind")) {
        *symbol = "aben_webserver_bind";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_receive")) {
        *symbol = "aben_webserver_receive";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_reply")) {
        *symbol = "aben_webserver_reply";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "webserver_close")) {
        *symbol = "aben_webserver_close";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "webserver_set_rate_limit")) {
        *symbol = "aben_webserver_set_rate_limit";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        parameter_types[1] = NATIVE_TYPE_NUMBER;
        parameter_types[2] = NATIVE_TYPE_NUMBER;
        *parameter_count = 3;
        return true;
    }
    if (token_equals_cstr(name, "webserver_clear_rate_limit")) {
        *symbol = "aben_webserver_clear_rate_limit";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "websocket_roundtrip")) {
        *symbol = "aben_websocket_roundtrip";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    if (token_equals_cstr(name, "winapi_sleep")) {
        *symbol = "aben_winapi_sleep";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_NUMBER;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "winapi_shell")) {
        *symbol = "aben_winapi_shell";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "unsafe_shell_capture")) {
        *symbol = "aben_unsafe_shell_capture";
        *return_type = NATIVE_TYPE_STRING;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "winapi_open")) {
        *symbol = "aben_winapi_open";
        *return_type = NATIVE_TYPE_BOOL;
        parameter_types[0] = NATIVE_TYPE_STRING;
        *parameter_count = 1;
        return true;
    }
    if (token_equals_cstr(name, "winapi_message")) {
        *symbol = "aben_winapi_message";
        *return_type = NATIVE_TYPE_NUMBER;
        parameter_types[0] = NATIVE_TYPE_STRING;
        parameter_types[1] = NATIVE_TYPE_STRING;
        *parameter_count = 2;
        return true;
    }
    return false;
}

static bool ensure_local_types(LocalTypeList *list, size_t needed) {
    if (list->capacity >= needed) {
        return true;
    }
    size_t next = list->capacity == 0 ? 16 : list->capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    LocalType *items = (LocalType *)realloc(list->items, next * sizeof(LocalType));
    if (items == NULL) {
        return false;
    }
    list->items = items;
    list->capacity = next;
    return true;
}

static void reset_expr_metadata(Expr *expr) {
    if (expr == NULL) {
        return;
    }

    expr->inferred_type = NATIVE_TYPE_UNKNOWN;
    expr->aux_index = -1;

    switch (expr->kind) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
            break;
        case EXPR_ASSIGN:
            reset_expr_metadata(expr->as.assign.value);
            break;
        case EXPR_UNARY:
            reset_expr_metadata(expr->as.unary.right);
            break;
        case EXPR_BINARY:
            reset_expr_metadata(expr->as.binary.left);
            reset_expr_metadata(expr->as.binary.right);
            break;
        case EXPR_GROUPING:
            reset_expr_metadata(expr->as.grouping.expression);
            break;
        case EXPR_CALL:
            reset_expr_metadata(expr->as.call.callee);
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                reset_expr_metadata(expr->as.call.arguments.items[index]);
            }
            break;
        case EXPR_LAUNCH:
            reset_expr_metadata(expr->as.launch.call);
            break;
        case EXPR_ARRAY:
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                reset_expr_metadata(expr->as.array.elements.items[index]);
            }
            break;
        case EXPR_INDEX:
            reset_expr_metadata(expr->as.index.target);
            reset_expr_metadata(expr->as.index.index);
            break;
        case EXPR_FIELD:
            reset_expr_metadata(expr->as.field.target);
            break;
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                reset_expr_metadata(expr->as.record_init.fields.items[index].value);
            }
            break;
    }
}

static void reset_stmt_metadata(Stmt *stmt) {
    if (stmt == NULL) {
        return;
    }

    switch (stmt->kind) {
        case STMT_EXPR:
            reset_expr_metadata(stmt->as.expr.expression);
            break;
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
            break;
        case STMT_EXTERN_TASK:
            break;
        case STMT_RECORD:
        case STMT_CHOICE:
            break;
        case STMT_HOLD:
            reset_expr_metadata(stmt->as.hold.initializer);
            break;
        case STMT_CHANGE:
            reset_expr_metadata(stmt->as.change.target);
            reset_expr_metadata(stmt->as.change.value);
            break;
        case STMT_SHOW:
            reset_expr_metadata(stmt->as.show.expression);
            break;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                reset_stmt_metadata(stmt->as.block.statements.items[index]);
            }
            break;
        case STMT_IF:
            reset_expr_metadata(stmt->as.if_stmt.condition);
            reset_stmt_metadata(stmt->as.if_stmt.then_branch);
            reset_stmt_metadata(stmt->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            reset_expr_metadata(stmt->as.while_stmt.condition);
            reset_stmt_metadata(stmt->as.while_stmt.body);
            break;
        case STMT_REPEAT:
            reset_expr_metadata(stmt->as.repeat_stmt.count);
            reset_stmt_metadata(stmt->as.repeat_stmt.body);
            break;
        case STMT_MEANWHILE:
            reset_expr_metadata(stmt->as.meanwhile_stmt.call);
            break;
        case STMT_TASK:
            reset_stmt_metadata(stmt->as.task.body);
            break;
        case STMT_GIVE:
            reset_expr_metadata(stmt->as.give.value);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
    }
}

static FunctionInfo *find_function(FunctionInfo *functions, size_t function_count, Token name) {
    for (size_t index = 0; index < function_count; ++index) {
        if (token_equals(functions[index].name, name)) {
            return &functions[index];
        }
    }
    return NULL;
}

static LocalType *find_local(LocalTypeList *locals, Token name) {
    for (size_t index = locals->count; index > 0; --index) {
        if (token_equals(locals->items[index - 1].name, name)) {
            return &locals->items[index - 1];
        }
    }
    return NULL;
}

static bool push_local_type(LocalTypeList *locals, Token name, NativeType type, int record_index, int depth) {
    if (!ensure_local_types(locals, locals->count + 1)) {
        return false;
    }
    locals->items[locals->count].name = name;
    locals->items[locals->count].type = type;
    locals->items[locals->count].record_index = record_index;
    locals->items[locals->count].depth = depth;
    locals->count += 1;
    return true;
}

static void pop_local_types(LocalTypeList *locals, int depth) {
    while (locals->count > 0 && locals->items[locals->count - 1].depth > depth) {
        locals->count -= 1;
    }
}

static bool unify_type(NativeType *slot, NativeType incoming, bool *changed) {
    if (incoming == NATIVE_TYPE_UNKNOWN) {
        return true;
    }
    if (*slot == NATIVE_TYPE_UNKNOWN) {
        *slot = incoming;
        *changed = true;
        return true;
    }
    return *slot == incoming;
}

static NativeType element_type_from_array(NativeType type) {
    if (type == NATIVE_TYPE_ARRAY_NUMBER) {
        return NATIVE_TYPE_NUMBER;
    }
    if (type == NATIVE_TYPE_ARRAY_BOOL) {
        return NATIVE_TYPE_BOOL;
    }
    return NATIVE_TYPE_UNKNOWN;
}

static NativeType array_type_from_element(NativeType type) {
    if (type == NATIVE_TYPE_NUMBER) {
        return NATIVE_TYPE_ARRAY_NUMBER;
    }
    if (type == NATIVE_TYPE_BOOL) {
        return NATIVE_TYPE_ARRAY_BOOL;
    }
    return NATIVE_TYPE_UNKNOWN;
}

static bool infer_expr(InferState *state, Expr *expr, NativeType expected, NativeType *out_type);
static bool infer_stmt(InferState *state, Stmt *stmt);
static void mark_reachable_stmt(FunctionInfo *functions, size_t function_count, Stmt *stmt);

static void mark_reachable_function(FunctionInfo *functions, size_t function_count, FunctionInfo *function) {
    if (function == NULL || function->reachable) {
        return;
    }
    function->reachable = true;
    mark_reachable_stmt(functions, function_count, function->body);
}

static void mark_reachable_expr(FunctionInfo *functions, size_t function_count, Expr *expr) {
    if (expr == NULL) {
        return;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
            return;
        case EXPR_ASSIGN:
            mark_reachable_expr(functions, function_count, expr->as.assign.value);
            return;
        case EXPR_UNARY:
            mark_reachable_expr(functions, function_count, expr->as.unary.right);
            return;
        case EXPR_BINARY:
            mark_reachable_expr(functions, function_count, expr->as.binary.left);
            mark_reachable_expr(functions, function_count, expr->as.binary.right);
            return;
        case EXPR_GROUPING:
            mark_reachable_expr(functions, function_count, expr->as.grouping.expression);
            return;
        case EXPR_CALL:
            mark_reachable_expr(functions, function_count, expr->as.call.callee);
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                mark_reachable_expr(functions, function_count, expr->as.call.arguments.items[index]);
            }
            if (expr->as.call.callee->kind == EXPR_VARIABLE &&
                !token_equals_cstr(expr->as.call.callee->as.variable.name, "size_of")) {
                mark_reachable_function(functions,
                                        function_count,
                                        find_function(functions, function_count, expr->as.call.callee->as.variable.name));
            }
            return;
        case EXPR_LAUNCH:
            mark_reachable_expr(functions, function_count, expr->as.launch.call);
            if (expr->as.launch.call != NULL &&
                expr->as.launch.call->kind == EXPR_CALL &&
                expr->as.launch.call->as.call.callee->kind == EXPR_VARIABLE) {
                mark_reachable_function(functions,
                                        function_count,
                                        find_function(functions,
                                                      function_count,
                                                      expr->as.launch.call->as.call.callee->as.variable.name));
            }
            return;
        case EXPR_ARRAY:
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                mark_reachable_expr(functions, function_count, expr->as.array.elements.items[index]);
            }
            return;
        case EXPR_INDEX:
            mark_reachable_expr(functions, function_count, expr->as.index.target);
            mark_reachable_expr(functions, function_count, expr->as.index.index);
            return;
        case EXPR_FIELD:
            mark_reachable_expr(functions, function_count, expr->as.field.target);
            return;
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                mark_reachable_expr(functions, function_count, expr->as.record_init.fields.items[index].value);
            }
            return;
    }
}

static void mark_reachable_stmt(FunctionInfo *functions, size_t function_count, Stmt *stmt) {
    if (stmt == NULL) {
        return;
    }

    switch (stmt->kind) {
        case STMT_EXPR:
            mark_reachable_expr(functions, function_count, stmt->as.expr.expression);
            return;
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
        case STMT_RECORD:
        case STMT_CHOICE:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return;
        case STMT_MEANWHILE:
            mark_reachable_expr(functions, function_count, stmt->as.meanwhile_stmt.call);
            return;
        case STMT_HOLD:
            mark_reachable_expr(functions, function_count, stmt->as.hold.initializer);
            return;
        case STMT_CHANGE:
            mark_reachable_expr(functions, function_count, stmt->as.change.target);
            mark_reachable_expr(functions, function_count, stmt->as.change.value);
            return;
        case STMT_SHOW:
            mark_reachable_expr(functions, function_count, stmt->as.show.expression);
            return;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                mark_reachable_stmt(functions, function_count, stmt->as.block.statements.items[index]);
            }
            return;
        case STMT_IF:
            mark_reachable_expr(functions, function_count, stmt->as.if_stmt.condition);
            mark_reachable_stmt(functions, function_count, stmt->as.if_stmt.then_branch);
            mark_reachable_stmt(functions, function_count, stmt->as.if_stmt.else_branch);
            return;
        case STMT_WHILE:
            mark_reachable_expr(functions, function_count, stmt->as.while_stmt.condition);
            mark_reachable_stmt(functions, function_count, stmt->as.while_stmt.body);
            return;
        case STMT_REPEAT:
            mark_reachable_expr(functions, function_count, stmt->as.repeat_stmt.count);
            mark_reachable_stmt(functions, function_count, stmt->as.repeat_stmt.body);
            return;
        case STMT_TASK:
            return;
        case STMT_GIVE:
            mark_reachable_expr(functions, function_count, stmt->as.give.value);
            return;
    }
}

static bool infer_variable_type(InferState *state, Token name, NativeType expected, NativeType *out_type) {
    LocalType *local = find_local(&state->locals, name);
    if (local == NULL) {
        set_error(state->diagnostic, name, "unknown name in native compiler");
        return false;
    }

    if (!unify_type(&local->type, expected, &state->changed)) {
        set_error(state->diagnostic, name, "type mismatch");
        return false;
    }

    *out_type = local->type;
    return true;
}

static bool infer_call(InferState *state, Expr *expr, NativeType expected, NativeType *out_type) {
    if (expr->as.call.callee->kind != EXPR_VARIABLE) {
        set_error(state->diagnostic, expr->token, "native calls need a task name");
        return false;
    }

    if (token_equals_cstr(expr->as.call.callee->as.variable.name, "size_of")) {
        if (expr->as.call.arguments.count != 1) {
            set_error(state->diagnostic, expr->token, "size_of needs one argument");
            return false;
        }
        NativeType argument_type = NATIVE_TYPE_UNKNOWN;
        if (!infer_expr(state, expr->as.call.arguments.items[0], NATIVE_TYPE_UNKNOWN, &argument_type)) {
            return false;
        }
        if (argument_type == NATIVE_TYPE_UNKNOWN) {
            *out_type = NATIVE_TYPE_NUMBER;
            return true;
        }
        if (argument_type != NATIVE_TYPE_STRING &&
            argument_type != NATIVE_TYPE_ARRAY_NUMBER &&
            argument_type != NATIVE_TYPE_ARRAY_BOOL &&
            argument_type != NATIVE_TYPE_RECORD) {
            set_error(state->diagnostic, expr->token, "native size_of supports text, arrays, and structures");
            return false;
        }
        *out_type = NATIVE_TYPE_NUMBER;
        return true;
    }
    if (token_equals_cstr(expr->as.call.callee->as.variable.name, "to_text")) {
        if (expr->as.call.arguments.count != 1) {
            set_error(state->diagnostic, expr->token, "to_text needs one argument");
            return false;
        }
        NativeType argument_type = NATIVE_TYPE_UNKNOWN;
        if (!infer_expr(state, expr->as.call.arguments.items[0], NATIVE_TYPE_UNKNOWN, &argument_type)) {
            return false;
        }
        if (argument_type == NATIVE_TYPE_UNKNOWN) {
            *out_type = NATIVE_TYPE_STRING;
            return true;
        }
        if (argument_type != NATIVE_TYPE_NUMBER &&
            argument_type != NATIVE_TYPE_BOOL &&
            argument_type != NATIVE_TYPE_STRING &&
            argument_type != NATIVE_TYPE_ARRAY_NUMBER &&
            argument_type != NATIVE_TYPE_ARRAY_BOOL) {
            set_error(state->diagnostic, expr->token, "native to_text supports numbers, yes/no, text, and native arrays");
            return false;
        }
        *out_type = NATIVE_TYPE_STRING;
        return true;
    }

    {
        const char *builtin_symbol = NULL;
        NativeType builtin_return = NATIVE_TYPE_UNKNOWN;
        NativeType builtin_parameters[7] = {NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN};
        size_t builtin_parameter_count = 0;
        if (classify_native_builtin(expr->as.call.callee->as.variable.name,
                                    &builtin_symbol,
                                    &builtin_return,
                                    builtin_parameters,
                                    &builtin_parameter_count)) {
            ABEN_UNUSED(builtin_symbol);
            if (expr->as.call.arguments.count != builtin_parameter_count) {
                set_error(state->diagnostic, expr->token, "wrong number of builtin arguments");
                return false;
            }
            for (size_t index = 0; index < builtin_parameter_count; ++index) {
                NativeType argument_type = NATIVE_TYPE_UNKNOWN;
                if (!infer_expr(state, expr->as.call.arguments.items[index], builtin_parameters[index], &argument_type)) {
                    return false;
                }
                if (argument_type != NATIVE_TYPE_UNKNOWN && argument_type != builtin_parameters[index]) {
                    set_error(state->diagnostic, expr->token, "builtin argument type mismatch");
                    return false;
                }
            }
            if (expected != NATIVE_TYPE_UNKNOWN && expected != builtin_return) {
                set_error(state->diagnostic, expr->token, "builtin return type mismatch");
                return false;
            }
            *out_type = builtin_return;
            return true;
        }
    }

    FunctionInfo *function = find_function(state->functions, state->function_count, expr->as.call.callee->as.variable.name);
    if (function == NULL) {
        set_error(state->diagnostic, expr->token, "unknown task");
        return false;
    }

    if (expr->as.call.arguments.count != function->parameter_count) {
        set_error(state->diagnostic, expr->token, "wrong number of task arguments");
        return false;
    }

    if (function->parameter_count > 6) {
        set_error(state->diagnostic, expr->token, "native backend currently supports up to 6 task arguments");
        return false;
    }

    for (size_t index = 0; index < function->parameter_count; ++index) {
        NativeType argument_type = NATIVE_TYPE_UNKNOWN;
        if (function->extern_library != NULL) {
            NativeType expected_type = function->parameter_types[index];
            if (function->ffi_parameter_types != NULL && function->ffi_parameter_types[index] == FFI_TYPE_CSTRING) {
                expected_type = NATIVE_TYPE_UNKNOWN;
            }
            if (!infer_expr(state, expr->as.call.arguments.items[index], expected_type, &argument_type)) {
                return false;
            }
            if (!ffi_argument_accepts(function->ffi_parameter_types[index], argument_type)) {
                set_error(state->diagnostic, expr->as.call.arguments.items[index]->token, "ffi argument type mismatch");
                return false;
            }
        } else {
            if (!infer_expr(state, expr->as.call.arguments.items[index], function->parameter_types[index], &argument_type)) {
                return false;
            }
            if (!unify_type(&function->parameter_types[index], argument_type, &state->changed)) {
                set_error(state->diagnostic, expr->token, "task argument type mismatch");
                return false;
            }
        }
    }

    if (function->extern_library != NULL) {
        if (expected != NATIVE_TYPE_UNKNOWN && expected != function->return_type) {
            set_error(state->diagnostic, expr->token, "ffi return type mismatch");
            return false;
        }
        *out_type = function->return_type;
        return true;
    }

    if (!unify_type(&function->return_type, expected, &state->changed)) {
        set_error(state->diagnostic, expr->token, "task return type mismatch");
        return false;
    }

    *out_type = function->return_type;
    return true;
}

static bool infer_launch(InferState *state, Expr *expr, NativeType expected, NativeType *out_type) {
    if (expr->as.launch.call == NULL ||
        expr->as.launch.call->kind != EXPR_CALL ||
        expr->as.launch.call->as.call.callee->kind != EXPR_VARIABLE) {
        set_error(state->diagnostic, expr->token, "launch needs a direct task call");
        return false;
    }
    if (expected != NATIVE_TYPE_UNKNOWN && expected != NATIVE_TYPE_NUMBER) {
        set_error(state->diagnostic, expr->token, "launch returns a task handle number");
        return false;
    }
    FunctionInfo *function = find_function(state->functions,
                                           state->function_count,
                                           expr->as.launch.call->as.call.callee->as.variable.name);
    if (function == NULL) {
        set_error(state->diagnostic, expr->token, "unknown task in launch");
        return false;
    }
    if (function->extern_library != NULL) {
        set_error(state->diagnostic, expr->token, "launch currently supports Aben tasks only");
        return false;
    }
    if (function->return_type == NATIVE_TYPE_RECORD ||
        function->return_type == NATIVE_TYPE_ARRAY_NUMBER ||
        function->return_type == NATIVE_TYPE_ARRAY_BOOL) {
        set_error(state->diagnostic, expr->token, "launch currently supports only number, yes/no, text, or nothing task returns");
        return false;
    }
    if (expr->as.launch.call->as.call.arguments.count != function->parameter_count) {
        set_error(state->diagnostic, expr->token, "wrong number of task arguments");
        return false;
    }
    if (function->parameter_count > 6) {
        set_error(state->diagnostic, expr->token, "native backend currently supports up to 6 task arguments");
        return false;
    }
    for (size_t index = 0; index < function->parameter_count; ++index) {
        NativeType argument_type = NATIVE_TYPE_UNKNOWN;
        if (!infer_expr(state,
                        expr->as.launch.call->as.call.arguments.items[index],
                        function->parameter_types[index],
                        &argument_type)) {
            return false;
        }
        if (!unify_type(&function->parameter_types[index], argument_type, &state->changed)) {
            set_error(state->diagnostic, expr->token, "task argument type mismatch");
            return false;
        }
    }
    *out_type = NATIVE_TYPE_NUMBER;
    return true;
}

static bool infer_expr(InferState *state, Expr *expr, NativeType expected, NativeType *out_type) {
    NativeType result = NATIVE_TYPE_UNKNOWN;

    switch (expr->kind) {
        case EXPR_LITERAL:
            switch (expr->as.literal.kind) {
                case LITERAL_NUMBER:
                    result = NATIVE_TYPE_NUMBER;
                    break;
                case LITERAL_STRING:
                    result = NATIVE_TYPE_STRING;
                    break;
                case LITERAL_BOOL:
                    result = NATIVE_TYPE_BOOL;
                    break;
                case LITERAL_NOTHING:
                    result = NATIVE_TYPE_NOTHING;
                    break;
            }
            break;
        case EXPR_VARIABLE:
            if (!infer_variable_type(state, expr->as.variable.name, expected, &result)) {
                return false;
            }
            if (result == NATIVE_TYPE_RECORD) {
                LocalType *local = find_local(&state->locals, expr->as.variable.name);
                expr->aux_index = local != NULL ? local->record_index : -1;
            }
            break;
        case EXPR_ASSIGN:
            set_error(state->diagnostic, expr->token, "assignment expressions are not available in native build");
            return false;
        case EXPR_FIELD: {
            if (expr->as.field.target->kind == EXPR_VARIABLE) {
                int64_t choice_value = 0;
                if (lookup_choice_value(state->program,
                                        expr->as.field.target->as.variable.name,
                                        expr->as.field.name,
                                        &choice_value)) {
                    expr->aux_index = (int)choice_value;
                    result = NATIVE_TYPE_NUMBER;
                    break;
                }
            }
            NativeType target_type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, expr->as.field.target, NATIVE_TYPE_RECORD, &target_type)) {
                return false;
            }
            if (target_type != NATIVE_TYPE_RECORD || expr->as.field.target->aux_index < 0 ||
                (size_t)expr->as.field.target->aux_index >= state->record_count) {
                set_error(state->diagnostic, expr->token, "field target must be a structure in native build");
                return false;
            }
            RecordInfo *record = &state->records[expr->as.field.target->aux_index];
            int field_index = find_record_field(record, expr->as.field.name);
            if (field_index < 0) {
                set_error(state->diagnostic, expr->token, "unknown structure field");
                return false;
            }
            expr->aux_index = field_index;
            result = record->field_types[field_index];
            if (result == NATIVE_TYPE_UNKNOWN) {
                result = expected;
                if (result == NATIVE_TYPE_RECORD || result == NATIVE_TYPE_ARRAY_NUMBER || result == NATIVE_TYPE_ARRAY_BOOL || result == NATIVE_TYPE_NOTHING) {
                    set_error(state->diagnostic, expr->token, "structure fields currently support number, yes/no, and text in native build");
                    return false;
                }
                if (result != NATIVE_TYPE_UNKNOWN) {
                    record->field_types[field_index] = result;
                    state->changed = true;
                }
            }
            break;
        }
        case EXPR_RECORD_INIT: {
            int record_index = find_record_index(state->records, state->record_count, expr->as.record_init.name);
            if (record_index < 0) {
                set_error(state->diagnostic, expr->token, "unknown structure in native build");
                return false;
            }
            RecordInfo *record = &state->records[record_index];
            bool *seen_fields = record->field_count > 0 ? (bool *)calloc(record->field_count, sizeof(bool)) : NULL;
            if (record->field_count > 0 && seen_fields == NULL) {
                state->diagnostic->message = "failed to allocate structure state";
                state->diagnostic->line = expr->token.line;
                state->diagnostic->column = expr->token.column;
                return false;
            }
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                FieldInit *field = &expr->as.record_init.fields.items[index];
                int field_index = find_record_field(record, field->name);
                if (field_index < 0) {
                    free(seen_fields);
                    set_error(state->diagnostic, field->name, "unknown field in structure initializer");
                    return false;
                }
                if (seen_fields[field_index]) {
                    free(seen_fields);
                    set_error(state->diagnostic, field->name, "duplicate field in structure initializer");
                    return false;
                }
                seen_fields[field_index] = true;
                NativeType field_type = record->field_types[field_index];
                if (!infer_expr(state, field->value, field_type, &field_type)) {
                    free(seen_fields);
                    return false;
                }
                if (field_type != NATIVE_TYPE_NUMBER && field_type != NATIVE_TYPE_BOOL && field_type != NATIVE_TYPE_STRING) {
                    free(seen_fields);
                    set_error(state->diagnostic, field->name, "structure fields currently support number, yes/no, and text in native build");
                    return false;
                }
                if (!unify_type(&record->field_types[field_index], field_type, &state->changed)) {
                    free(seen_fields);
                    set_error(state->diagnostic, field->name, "structure field type mismatch");
                    return false;
                }
            }
            for (size_t field = 0; field < record->field_count; ++field) {
                if (!seen_fields[field]) {
                    free(seen_fields);
                    set_error(state->diagnostic, expr->token, "native structure initializer must provide every field");
                    return false;
                }
                if (record->field_types[field] == NATIVE_TYPE_UNKNOWN) {
                    free(seen_fields);
                    set_error(state->diagnostic, expr->token, "could not infer structure field type");
                    return false;
                }
            }
            free(seen_fields);
            expr->aux_index = record_index;
            result = NATIVE_TYPE_RECORD;
            break;
        }
        case EXPR_GROUPING:
            if (!infer_expr(state, expr->as.grouping.expression, expected, &result)) {
                return false;
            }
            break;
        case EXPR_CALL:
            if (!infer_call(state, expr, expected, &result)) {
                return false;
            }
            break;
        case EXPR_LAUNCH:
            if (!infer_launch(state, expr, expected, &result)) {
                return false;
            }
            break;
        case EXPR_UNARY: {
            NativeType operand_type = expr->as.unary.op.type == TOKEN_BANG ? NATIVE_TYPE_BOOL : NATIVE_TYPE_NUMBER;
            if (!infer_expr(state, expr->as.unary.right, operand_type, &operand_type)) {
                return false;
            }
            result = expr->as.unary.op.type == TOKEN_BANG ? NATIVE_TYPE_BOOL : NATIVE_TYPE_NUMBER;
            break;
        }
        case EXPR_BINARY: {
            NativeType left_type = NATIVE_TYPE_UNKNOWN;
            NativeType right_type = NATIVE_TYPE_UNKNOWN;
            TokenType op = expr->as.binary.op.type;

            if (op == TOKEN_PLUS || op == TOKEN_MINUS || op == TOKEN_STAR || op == TOKEN_SLASH || op == TOKEN_PERCENT) {
                if (op == TOKEN_PLUS) {
                    NativeType left_expected = expected == NATIVE_TYPE_STRING ? NATIVE_TYPE_STRING : NATIVE_TYPE_UNKNOWN;
                    if (!infer_expr(state, expr->as.binary.left, left_expected, &left_type)) {
                        return false;
                    }
                    if (left_type == NATIVE_TYPE_STRING) {
                        if (!infer_expr(state, expr->as.binary.right, NATIVE_TYPE_STRING, &right_type)) {
                            return false;
                        }
                        result = NATIVE_TYPE_STRING;
                        break;
                    }
                    if (left_type == NATIVE_TYPE_UNKNOWN) {
                        if (!infer_expr(state, expr->as.binary.right, NATIVE_TYPE_UNKNOWN, &right_type)) {
                            return false;
                        }
                        if (right_type == NATIVE_TYPE_STRING || expected == NATIVE_TYPE_STRING) {
                            if (!infer_expr(state, expr->as.binary.left, NATIVE_TYPE_STRING, &left_type)) {
                                return false;
                            }
                            if (!infer_expr(state, expr->as.binary.right, NATIVE_TYPE_STRING, &right_type)) {
                                return false;
                            }
                            result = NATIVE_TYPE_STRING;
                            break;
                        }
                    }
                } else if (!infer_expr(state, expr->as.binary.left, NATIVE_TYPE_NUMBER, &left_type)) {
                    return false;
                }
                if (!infer_expr(state, expr->as.binary.right, NATIVE_TYPE_NUMBER, &right_type)) {
                    return false;
                }
                result = NATIVE_TYPE_NUMBER;
            } else if (op == TOKEN_GREATER || op == TOKEN_GREATER_EQUAL || op == TOKEN_LESS || op == TOKEN_LESS_EQUAL) {
                if (!infer_expr(state, expr->as.binary.left, NATIVE_TYPE_NUMBER, &left_type) ||
                    !infer_expr(state, expr->as.binary.right, NATIVE_TYPE_NUMBER, &right_type)) {
                    return false;
                }
                result = NATIVE_TYPE_BOOL;
            } else if (op == TOKEN_AND || op == TOKEN_OR) {
                if (!infer_expr(state, expr->as.binary.left, NATIVE_TYPE_BOOL, &left_type) ||
                    !infer_expr(state, expr->as.binary.right, NATIVE_TYPE_BOOL, &right_type)) {
                    return false;
                }
                result = NATIVE_TYPE_BOOL;
            } else if (op == TOKEN_EQUAL_EQUAL || op == TOKEN_BANG_EQUAL) {
                if (!infer_expr(state, expr->as.binary.left, NATIVE_TYPE_UNKNOWN, &left_type)) {
                    return false;
                }
                if (!infer_expr(state, expr->as.binary.right, left_type, &right_type)) {
                    return false;
                }
                if (left_type == NATIVE_TYPE_UNKNOWN && right_type != NATIVE_TYPE_UNKNOWN) {
                    if (!infer_expr(state, expr->as.binary.left, right_type, &left_type)) {
                        return false;
                    }
                    if (left_type == NATIVE_TYPE_UNKNOWN) {
                        left_type = right_type;
                    }
                }
                if (right_type == NATIVE_TYPE_UNKNOWN && left_type != NATIVE_TYPE_UNKNOWN) {
                    if (!infer_expr(state, expr->as.binary.right, left_type, &right_type)) {
                        return false;
                    }
                    if (right_type == NATIVE_TYPE_UNKNOWN) {
                        right_type = left_type;
                    }
                }
                if (left_type == NATIVE_TYPE_UNKNOWN || right_type == NATIVE_TYPE_UNKNOWN) {
                    result = NATIVE_TYPE_BOOL;
                    break;
                }
                if (left_type != right_type) {
                    set_error(state->diagnostic, expr->token, "cannot infer equality operand types");
                    return false;
                }
                result = NATIVE_TYPE_BOOL;
            } else {
                set_error(state->diagnostic, expr->token, "unsupported binary operator");
                return false;
            }
            break;
        }
        case EXPR_ARRAY: {
            if (expr->as.array.elements.count == 0) {
                set_error(state->diagnostic, expr->token, "native arrays cannot be empty");
                return false;
            }
            NativeType element_type = NATIVE_TYPE_UNKNOWN;
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                NativeType current = NATIVE_TYPE_UNKNOWN;
                if (!infer_expr(state, expr->as.array.elements.items[index], element_type, &current)) {
                    return false;
                }
                if (element_type == NATIVE_TYPE_UNKNOWN) {
                    element_type = current;
                }
                if (current != element_type || (element_type != NATIVE_TYPE_NUMBER && element_type != NATIVE_TYPE_BOOL)) {
                    set_error(state->diagnostic, expr->token, "native arrays currently support only constant numbers or yes/no values");
                    return false;
                }
            }
            result = array_type_from_element(element_type);
            break;
        }
        case EXPR_INDEX: {
            NativeType target_type = NATIVE_TYPE_UNKNOWN;
            NativeType index_type = NATIVE_TYPE_UNKNOWN;
            NativeType target_expected = NATIVE_TYPE_UNKNOWN;
            if (expected == NATIVE_TYPE_NUMBER) {
                target_expected = NATIVE_TYPE_ARRAY_NUMBER;
            } else if (expected == NATIVE_TYPE_BOOL) {
                target_expected = NATIVE_TYPE_ARRAY_BOOL;
            }
            if (!infer_expr(state, expr->as.index.target, target_expected, &target_type) ||
                !infer_expr(state, expr->as.index.index, NATIVE_TYPE_NUMBER, &index_type)) {
                return false;
            }
            result = element_type_from_array(target_type);
            if (result == NATIVE_TYPE_UNKNOWN) {
                if (target_type == NATIVE_TYPE_UNKNOWN) {
                    result = expected;
                    break;
                }
                set_error(state->diagnostic, expr->token, "indexing expects a native number or yes/no array");
                return false;
            }
            break;
        }
    }

    if (expected != NATIVE_TYPE_UNKNOWN && result != NATIVE_TYPE_UNKNOWN && expected != result) {
        set_error(state->diagnostic, expr->token, "type mismatch");
        return false;
    }
    if (result == NATIVE_TYPE_UNKNOWN) {
        result = expected;
    }
    expr->inferred_type = result;
    *out_type = result;
    return true;
}

static bool infer_stmt(InferState *state, Stmt *stmt) {
    switch (stmt->kind) {
        case STMT_EXPR: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            return infer_expr(state, stmt->as.expr.expression, NATIVE_TYPE_UNKNOWN, &type);
        }
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
            set_error(state->diagnostic, stmt->token, "imports must be resolved before native compilation");
            return false;
        case STMT_EXTERN_TASK:
            return true;
        case STMT_RECORD:
        case STMT_CHOICE:
            return true;
        case STMT_HOLD: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.hold.initializer, NATIVE_TYPE_UNKNOWN, &type)) {
                return false;
            }
            return push_local_type(&state->locals,
                                   stmt->as.hold.name,
                                   type,
                                   type == NATIVE_TYPE_RECORD ? stmt->as.hold.initializer->aux_index : -1,
                                   state->depth);
        }
        case STMT_CHANGE: {
            if (stmt->as.change.target->kind == EXPR_VARIABLE) {
                LocalType *local = find_local(&state->locals, stmt->as.change.target->as.variable.name);
                NativeType type = local != NULL ? local->type : NATIVE_TYPE_UNKNOWN;
                if (local == NULL) {
                    set_error(state->diagnostic, stmt->token, "cannot change an unknown name");
                    return false;
                }
                if (!infer_expr(state, stmt->as.change.value, type, &type)) {
                    return false;
                }
                if (!unify_type(&local->type, type, &state->changed)) {
                    set_error(state->diagnostic, stmt->token, "change type mismatch");
                    return false;
                }
                return true;
            }
            if (stmt->as.change.target->kind == EXPR_FIELD) {
                NativeType field_type = NATIVE_TYPE_UNKNOWN;
                if (!infer_expr(state, stmt->as.change.target, NATIVE_TYPE_UNKNOWN, &field_type)) {
                    return false;
                }
                if (stmt->as.change.target->as.field.target->kind == EXPR_VARIABLE) {
                    int64_t ignored_choice_value = 0;
                    if (lookup_choice_value(state->program,
                                            stmt->as.change.target->as.field.target->as.variable.name,
                                            stmt->as.change.target->as.field.name,
                                            &ignored_choice_value)) {
                        set_error(state->diagnostic, stmt->token, "cannot change a choice value");
                        return false;
                    }
                }
                if (stmt->as.change.target->as.field.target->aux_index < 0 ||
                    (size_t)stmt->as.change.target->as.field.target->aux_index >= state->record_count) {
                    set_error(state->diagnostic, stmt->token, "field target must be a structure in native build");
                    return false;
                }
                RecordInfo *record = &state->records[stmt->as.change.target->as.field.target->aux_index];
                int field_index = stmt->as.change.target->aux_index;
                if (field_index < 0 || (size_t)field_index >= record->field_count) {
                    set_error(state->diagnostic, stmt->token, "unknown structure field");
                    return false;
                }
                NativeType value_type = field_type;
                if (!infer_expr(state, stmt->as.change.value, value_type, &value_type)) {
                    return false;
                }
                if (value_type != NATIVE_TYPE_NUMBER && value_type != NATIVE_TYPE_BOOL && value_type != NATIVE_TYPE_STRING) {
                    set_error(state->diagnostic, stmt->token, "structure fields currently support number, yes/no, and text in native build");
                    return false;
                }
                if (!unify_type(&record->field_types[field_index], value_type, &state->changed)) {
                    set_error(state->diagnostic, stmt->token, "change type mismatch");
                    return false;
                }
                stmt->as.change.target->inferred_type = record->field_types[field_index];
                return true;
            }
            set_error(state->diagnostic, stmt->token, "native build only supports changing names or structure fields");
            return false;
        }
        case STMT_SHOW: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.show.expression, NATIVE_TYPE_UNKNOWN, &type)) {
                return false;
            }
            if (type == NATIVE_TYPE_ARRAY_NUMBER || type == NATIVE_TYPE_ARRAY_BOOL) {
                set_error(state->diagnostic, stmt->token, "show needs a native printable value");
                return false;
            }
            return true;
        }
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            state->depth += 1;
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                if (!infer_stmt(state, stmt->as.block.statements.items[index])) {
                    return false;
                }
            }
            state->depth -= 1;
            pop_local_types(&state->locals, state->depth);
            return true;
        case STMT_IF: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.if_stmt.condition, NATIVE_TYPE_BOOL, &type)) {
                return false;
            }
            if (!infer_stmt(state, stmt->as.if_stmt.then_branch)) {
                return false;
            }
            if (stmt->as.if_stmt.else_branch != NULL && !infer_stmt(state, stmt->as.if_stmt.else_branch)) {
                return false;
            }
            return true;
        }
        case STMT_WHILE: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.while_stmt.condition, NATIVE_TYPE_BOOL, &type)) {
                return false;
            }
            return infer_stmt(state, stmt->as.while_stmt.body);
        }
        case STMT_REPEAT: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.repeat_stmt.count, NATIVE_TYPE_NUMBER, &type)) {
                return false;
            }
            return infer_stmt(state, stmt->as.repeat_stmt.body);
        }
        case STMT_TASK:
            set_error(state->diagnostic, stmt->token, "nested task declarations are not supported in native build");
            return false;
        case STMT_GIVE: {
            NativeType type = NATIVE_TYPE_NOTHING;
            if (stmt->as.give.value != NULL && !infer_expr(state, stmt->as.give.value, state->current_function->return_type, &type)) {
                return false;
            }
            if (!unify_type(&state->current_function->return_type, type, &state->changed)) {
                set_error(state->diagnostic, stmt->token, "task return type mismatch");
                return false;
            }
            state->current_function->saw_return = true;
            return true;
        }
        case STMT_BREAK:
        case STMT_CONTINUE:
            return true;
        case STMT_MEANWHILE: {
            NativeType type = NATIVE_TYPE_UNKNOWN;
            if (!infer_expr(state, stmt->as.meanwhile_stmt.call, NATIVE_TYPE_UNKNOWN, &type)) {
                return false;
            }
            return true;
        }
    }

    return false;
}

static bool infer_function(FunctionInfo *function,
                           FunctionInfo *functions,
                           size_t function_count,
                           RecordInfo *records,
                           size_t record_count,
                           Program *program,
                           Diagnostic *diagnostic,
                           bool *changed) {
    InferState state;
    memset(&state, 0, sizeof(state));
    state.program = program;
    state.functions = functions;
    state.function_count = function_count;
    state.records = records;
    state.record_count = record_count;
    state.diagnostic = diagnostic;
    state.changed = false;
    state.current_function = function;

    if (function->extern_library != NULL) {
        *changed = false;
        return true;
    }

    for (size_t index = 0; index < function->parameter_count; ++index) {
        if (!push_local_type(&state.locals, function->parameters[index], function->parameter_types[index], -1, 0)) {
            diagnostic->message = "failed to create inference scope";
            diagnostic->line = 1;
            diagnostic->column = 1;
            free(state.locals.items);
            return false;
        }
    }

    state.depth = 1;
    if (!infer_stmt(&state, function->body)) {
        free(state.locals.items);
        return false;
    }

    if (!function->saw_return && function->return_type == NATIVE_TYPE_UNKNOWN) {
        function->return_type = NATIVE_TYPE_NOTHING;
        state.changed = true;
    }

    *changed = state.changed;
    free(state.locals.items);
    return true;
}

static const char *find_extern_library_path(Program *program, Token name) {
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind == STMT_EXTERN_LIBRARY && token_equals(stmt->as.extern_library.name, name)) {
            return stmt->as.extern_library.path;
        }
    }
    return NULL;
}

static bool gather_functions(Program *program, FunctionInfo **out_functions, size_t *out_count, Diagnostic *diagnostic) {
    size_t task_count = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        reset_stmt_metadata(stmt);
        if (stmt->kind == STMT_TASK || stmt->kind == STMT_EXTERN_TASK) {
            task_count += 1;
        } else if (stmt->kind != STMT_RECORD && stmt->kind != STMT_CHOICE && stmt->kind != STMT_EXTERN_LIBRARY) {
            set_error(diagnostic, stmt->token, "native build currently expects top-level task declarations only");
            return false;
        }
    }

    FunctionInfo *functions = (FunctionInfo *)calloc(task_count, sizeof(FunctionInfo));
    if (functions == NULL) {
        diagnostic->message = "failed to allocate function table";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    size_t function_index = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_TASK && stmt->kind != STMT_EXTERN_TASK) {
            continue;
        }
        if (stmt->kind == STMT_TASK) {
            functions[function_index].name = stmt->as.task.name;
            functions[function_index].parameters = stmt->as.task.parameters;
            functions[function_index].parameter_count = stmt->as.task.parameter_count;
            functions[function_index].body = stmt->as.task.body;
            functions[function_index].return_type = NATIVE_TYPE_UNKNOWN;
        } else {
            functions[function_index].name = stmt->as.extern_task.name;
            functions[function_index].parameters = stmt->as.extern_task.parameters;
            functions[function_index].ffi_parameter_types = stmt->as.extern_task.parameter_types;
            functions[function_index].parameter_count = stmt->as.extern_task.parameter_count;
            functions[function_index].body = NULL;
            functions[function_index].extern_library = stmt->as.extern_task.library_path != NULL
                                                           ? stmt->as.extern_task.library_path
                                                           : find_extern_library_path(program, stmt->as.extern_task.library_name);
            if (functions[function_index].extern_library == NULL) {
                set_error(diagnostic,
                          stmt->as.extern_task.library_name.length > 0 ? stmt->as.extern_task.library_name : stmt->token,
                          "unknown extern library");
                for (size_t free_index = 0; free_index < function_index; ++free_index) {
                    free(functions[free_index].parameter_types);
                }
                free(functions);
                return false;
            }
            functions[function_index].extern_symbol = stmt->as.extern_task.symbol_name;
            functions[function_index].extern_return_type = stmt->as.extern_task.return_type;
            functions[function_index].return_type = native_type_from_ffi(stmt->as.extern_task.return_type);
        }
        functions[function_index].parameter_types = (NativeType *)calloc(functions[function_index].parameter_count, sizeof(NativeType));
        if (functions[function_index].parameter_types == NULL && functions[function_index].parameter_count > 0) {
            free(functions);
            diagnostic->message = "failed to allocate function parameters";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        }
        for (size_t param = 0; param < functions[function_index].parameter_count; ++param) {
            functions[function_index].parameter_types[param] = stmt->kind == STMT_EXTERN_TASK
                                                                   ? native_type_from_ffi(stmt->as.extern_task.parameter_types[param])
                                                                   : NATIVE_TYPE_UNKNOWN;
        }
        function_index += 1;
    }

    for (size_t index = 0; index < task_count; ++index) {
        for (size_t inner = index + 1; inner < task_count; ++inner) {
            if (token_equals(functions[index].name, functions[inner].name)) {
                set_error(diagnostic, functions[inner].name, "duplicate task name");
                for (size_t free_index = 0; free_index < task_count; ++free_index) {
                    free(functions[free_index].parameter_types);
                }
                free(functions);
                return false;
            }
        }
    }

    *out_functions = functions;
    *out_count = task_count;
    return true;
}

bool infer_program_types(Program *program, FunctionInfo **out_functions, size_t *out_count, Diagnostic *diagnostic) {
    if (!gather_functions(program, out_functions, out_count, diagnostic)) {
        return false;
    }

    RecordInfo *records = NULL;
    size_t record_count = 0;
    if (!gather_record_info(program, &records, &record_count, diagnostic)) {
        return false;
    }

    FunctionInfo *start = NULL;
    for (size_t index = 0; index < *out_count; ++index) {
        if (token_equals_cstr((*out_functions)[index].name, "start")) {
            start = &(*out_functions)[index];
            break;
        }
    }
    if (start != NULL) {
        mark_reachable_function(*out_functions, *out_count, start);
    } else {
        for (size_t index = 0; index < *out_count; ++index) {
            (*out_functions)[index].reachable = true;
        }
    }

    for (size_t pass = 0; pass < 32; ++pass) {
        bool changed = false;
        for (size_t index = 0; index < *out_count; ++index) {
            if (!(*out_functions)[index].reachable) {
                continue;
            }
            bool function_changed = false;
            if (!infer_function(&(*out_functions)[index],
                                *out_functions,
                                *out_count,
                                records,
                                record_count,
                                program,
                                diagnostic,
                                &function_changed)) {
                free_record_info(records, record_count);
                return false;
            }
            changed = changed || function_changed;
        }
        if (!changed) {
            break;
        }
    }

    for (size_t index = 0; index < *out_count; ++index) {
        FunctionInfo *function = &(*out_functions)[index];
        if (!function->reachable) {
            continue;
        }
        for (size_t param = 0; param < function->parameter_count; ++param) {
            if (function->parameter_types[param] == NATIVE_TYPE_UNKNOWN) {
                set_error(diagnostic, function->parameters[param], "could not infer task parameter type for native build");
                free_record_info(records, record_count);
                return false;
            }
        }
        if (function->return_type == NATIVE_TYPE_UNKNOWN) {
            function->return_type = NATIVE_TYPE_NOTHING;
        }
    }

    for (size_t index = 0; index < *out_count; ++index) {
        if (!(*out_functions)[index].reachable) {
            continue;
        }
        bool ignored = false;
        if (!infer_function(&(*out_functions)[index],
                            *out_functions,
                            *out_count,
                            records,
                            record_count,
                            program,
                            diagnostic,
                            &ignored)) {
            free_record_info(records, record_count);
            return false;
        }
    }

    free_record_info(records, record_count);
    return true;
}

static bool write_asm_string(FILE *file, const char *text, size_t length) {
    if (fputs("\"", file) == EOF) {
        return false;
    }
    for (size_t index = 0; index < length; ++index) {
        unsigned char ch = (unsigned char)text[index];
        switch (ch) {
            case '\\':
                if (fputs("\\\\", file) == EOF) {
                    return false;
                }
                break;
            case '"':
                if (fputs("\\\"", file) == EOF) {
                    return false;
                }
                break;
            case '\n':
                if (fputs("\\n", file) == EOF) {
                    return false;
                }
                break;
            case '\r':
                if (fputs("\\r", file) == EOF) {
                    return false;
                }
                break;
            case '\t':
                if (fputs("\\t", file) == EOF) {
                    return false;
                }
                break;
            default:
                if (ch >= 32 && ch <= 126) {
                    if (fputc((int)ch, file) == EOF) {
                        return false;
                    }
                } else if (fprintf(file, "\\%03o", ch) < 0) {
                    return false;
                }
                break;
        }
    }
    return fputs("\"", file) != EOF;
}

static void assign_expr_labels(Expr *expr, int *next_label, Diagnostic *diagnostic, bool *ok) {
    if (!*ok || expr == NULL) {
        return;
    }

    if (expr->kind == EXPR_LITERAL && expr->as.literal.kind == LITERAL_STRING && expr->aux_index < 0) {
        expr->aux_index = (*next_label)++;
    }
    if (expr->kind == EXPR_ARRAY && expr->aux_index < 0) {
        expr->aux_index = (*next_label)++;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
            break;
        case EXPR_ASSIGN:
            assign_expr_labels(expr->as.assign.value, next_label, diagnostic, ok);
            break;
        case EXPR_UNARY:
            assign_expr_labels(expr->as.unary.right, next_label, diagnostic, ok);
            break;
        case EXPR_BINARY:
            assign_expr_labels(expr->as.binary.left, next_label, diagnostic, ok);
            assign_expr_labels(expr->as.binary.right, next_label, diagnostic, ok);
            break;
        case EXPR_GROUPING:
            assign_expr_labels(expr->as.grouping.expression, next_label, diagnostic, ok);
            break;
        case EXPR_CALL:
            assign_expr_labels(expr->as.call.callee, next_label, diagnostic, ok);
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                assign_expr_labels(expr->as.call.arguments.items[index], next_label, diagnostic, ok);
            }
            break;
        case EXPR_LAUNCH:
            assign_expr_labels(expr->as.launch.call, next_label, diagnostic, ok);
            break;
        case EXPR_ARRAY:
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                Expr *element = expr->as.array.elements.items[index];
                if (element->kind != EXPR_LITERAL ||
                    (element->as.literal.kind != LITERAL_NUMBER && element->as.literal.kind != LITERAL_BOOL)) {
                    set_error(diagnostic, element->token, "native arrays require constant number or yes/no elements");
                    *ok = false;
                    return;
                }
                assign_expr_labels(element, next_label, diagnostic, ok);
            }
            break;
        case EXPR_INDEX:
            assign_expr_labels(expr->as.index.target, next_label, diagnostic, ok);
            assign_expr_labels(expr->as.index.index, next_label, diagnostic, ok);
            break;
        case EXPR_FIELD:
            assign_expr_labels(expr->as.field.target, next_label, diagnostic, ok);
            break;
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                assign_expr_labels(expr->as.record_init.fields.items[index].value, next_label, diagnostic, ok);
            }
            break;
    }
}

static void assign_stmt_labels(Stmt *stmt, int *next_label, Diagnostic *diagnostic, bool *ok) {
    if (!*ok || stmt == NULL) {
        return;
    }
    switch (stmt->kind) {
        case STMT_EXPR:
            assign_expr_labels(stmt->as.expr.expression, next_label, diagnostic, ok);
            break;
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
            break;
        case STMT_RECORD:
        case STMT_CHOICE:
            break;
        case STMT_HOLD:
            assign_expr_labels(stmt->as.hold.initializer, next_label, diagnostic, ok);
            break;
        case STMT_CHANGE:
            assign_expr_labels(stmt->as.change.target, next_label, diagnostic, ok);
            assign_expr_labels(stmt->as.change.value, next_label, diagnostic, ok);
            break;
        case STMT_SHOW:
            assign_expr_labels(stmt->as.show.expression, next_label, diagnostic, ok);
            break;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                assign_stmt_labels(stmt->as.block.statements.items[index], next_label, diagnostic, ok);
            }
            break;
        case STMT_IF:
            assign_expr_labels(stmt->as.if_stmt.condition, next_label, diagnostic, ok);
            assign_stmt_labels(stmt->as.if_stmt.then_branch, next_label, diagnostic, ok);
            assign_stmt_labels(stmt->as.if_stmt.else_branch, next_label, diagnostic, ok);
            break;
        case STMT_WHILE:
            assign_expr_labels(stmt->as.while_stmt.condition, next_label, diagnostic, ok);
            assign_stmt_labels(stmt->as.while_stmt.body, next_label, diagnostic, ok);
            break;
        case STMT_REPEAT:
            assign_expr_labels(stmt->as.repeat_stmt.count, next_label, diagnostic, ok);
            assign_stmt_labels(stmt->as.repeat_stmt.body, next_label, diagnostic, ok);
            break;
        case STMT_MEANWHILE:
            assign_expr_labels(stmt->as.meanwhile_stmt.call, next_label, diagnostic, ok);
            break;
        case STMT_TASK:
            assign_stmt_labels(stmt->as.task.body, next_label, diagnostic, ok);
            break;
        case STMT_GIVE:
            assign_expr_labels(stmt->as.give.value, next_label, diagnostic, ok);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
    }
}

bool assign_data_labels(Program *program, Diagnostic *diagnostic) {
    int next_label = 0;
    bool ok = true;
    for (size_t index = 0; index < program->statements.count; ++index) {
        assign_stmt_labels(program->statements.items[index], &next_label, diagnostic, &ok);
        if (!ok) {
            return false;
        }
    }
    return true;
}

static bool emit_expr_data(FILE *file, Expr *expr);

static bool emit_stmt_data(FILE *file, Stmt *stmt) {
    if (stmt == NULL) {
        return true;
    }
    switch (stmt->kind) {
        case STMT_EXPR:
            return emit_expr_data(file, stmt->as.expr.expression);
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
            return true;
        case STMT_EXTERN_TASK:
            return true;
        case STMT_RECORD:
        case STMT_CHOICE:
            return true;
        case STMT_HOLD:
            return emit_expr_data(file, stmt->as.hold.initializer);
        case STMT_CHANGE:
            return emit_expr_data(file, stmt->as.change.value);
        case STMT_SHOW:
            return emit_expr_data(file, stmt->as.show.expression);
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                if (!emit_stmt_data(file, stmt->as.block.statements.items[index])) {
                    return false;
                }
            }
            return true;
        case STMT_IF:
            return emit_expr_data(file, stmt->as.if_stmt.condition) &&
                   emit_stmt_data(file, stmt->as.if_stmt.then_branch) &&
                   emit_stmt_data(file, stmt->as.if_stmt.else_branch);
        case STMT_WHILE:
            return emit_expr_data(file, stmt->as.while_stmt.condition) &&
                   emit_stmt_data(file, stmt->as.while_stmt.body);
        case STMT_REPEAT:
            return emit_expr_data(file, stmt->as.repeat_stmt.count) &&
                   emit_stmt_data(file, stmt->as.repeat_stmt.body);
        case STMT_MEANWHILE:
            return emit_expr_data(file, stmt->as.meanwhile_stmt.call);
        case STMT_TASK:
            return emit_stmt_data(file, stmt->as.task.body);
        case STMT_GIVE:
            return emit_expr_data(file, stmt->as.give.value);
        case STMT_BREAK:
        case STMT_CONTINUE:
            return true;
    }
    return true;
}

static bool emit_expr_data(FILE *file, Expr *expr) {
    if (expr == NULL) {
        return true;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
            if (expr->as.literal.kind == LITERAL_STRING) {
                return fprintf(file, "aben_str_%d:\n    .asciz ", expr->aux_index) >= 0 &&
                       write_asm_string(file, expr->as.literal.string, strlen(expr->as.literal.string)) &&
                       fputs("\n", file) != EOF;
            }
            return true;
        case EXPR_VARIABLE:
            return true;
        case EXPR_ASSIGN:
            return emit_expr_data(file, expr->as.assign.value);
        case EXPR_UNARY:
            return emit_expr_data(file, expr->as.unary.right);
        case EXPR_BINARY:
            return emit_expr_data(file, expr->as.binary.left) && emit_expr_data(file, expr->as.binary.right);
        case EXPR_GROUPING:
            return emit_expr_data(file, expr->as.grouping.expression);
        case EXPR_CALL:
            if (!emit_expr_data(file, expr->as.call.callee)) {
                return false;
            }
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                if (!emit_expr_data(file, expr->as.call.arguments.items[index])) {
                    return false;
                }
            }
            return true;
        case EXPR_LAUNCH:
            return emit_expr_data(file, expr->as.launch.call);
        case EXPR_ARRAY:
            if (fprintf(file, "aben_arr_%d:\n", expr->aux_index) < 0) {
                return false;
            }
            if (fprintf(file, "    .quad %zu\n", expr->as.array.elements.count) < 0) {
                return false;
            }
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                Expr *element = expr->as.array.elements.items[index];
                if (element->as.literal.kind == LITERAL_NUMBER) {
                    if (fprintf(file, "    .quad %lld\n", (long long)element->as.literal.number) < 0) {
                        return false;
                    }
                } else {
                    if (fprintf(file, "    .quad %d\n", element->as.literal.boolean ? 1 : 0) < 0) {
                        return false;
                    }
                }
            }
            return true;
        case EXPR_INDEX:
            return emit_expr_data(file, expr->as.index.target) && emit_expr_data(file, expr->as.index.index);
        case EXPR_FIELD:
            return emit_expr_data(file, expr->as.field.target);
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                if (!emit_expr_data(file, expr->as.record_init.fields.items[index].value)) {
                    return false;
                }
            }
            return true;
    }
    return true;
}

static int count_locals_stmt(Stmt *stmt, Diagnostic *diagnostic, bool *ok) {
    if (!*ok || stmt == NULL) {
        return 0;
    }
    switch (stmt->kind) {
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
            return 0;
        case STMT_RECORD:
        case STMT_CHOICE:
            return 0;
        case STMT_HOLD:
            return 1;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED: {
            int total = 0;
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                total += count_locals_stmt(stmt->as.block.statements.items[index], diagnostic, ok);
            }
            return total;
        }
        case STMT_IF:
            return count_locals_stmt(stmt->as.if_stmt.then_branch, diagnostic, ok) +
                   count_locals_stmt(stmt->as.if_stmt.else_branch, diagnostic, ok);
        case STMT_WHILE:
            return count_locals_stmt(stmt->as.while_stmt.body, diagnostic, ok);
        case STMT_REPEAT:
            return count_locals_stmt(stmt->as.repeat_stmt.body, diagnostic, ok);
        case STMT_MEANWHILE:
            return 0;
        case STMT_TASK:
            set_error(diagnostic, stmt->token, "nested tasks are not supported in native build");
            *ok = false;
            return 0;
        case STMT_EXPR:
        case STMT_CHANGE:
        case STMT_SHOW:
        case STMT_GIVE:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return 0;
    }
    return 0;
}

static bool ensure_local_slots(CodegenState *state, size_t needed) {
    if (state->local_capacity >= needed) {
        return true;
    }
    size_t next = state->local_capacity == 0 ? 16 : state->local_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    LocalSlot *locals = (LocalSlot *)realloc(state->locals, next * sizeof(LocalSlot));
    if (locals == NULL) {
        return false;
    }
    state->locals = locals;
    state->local_capacity = next;
    return true;
}

static LocalSlot *find_slot(CodegenState *state, Token name) {
    for (size_t index = state->local_count; index > 0; --index) {
        if (token_equals(state->locals[index - 1].name, name)) {
            return &state->locals[index - 1];
        }
    }
    return NULL;
}

static bool push_slot(CodegenState *state, Token name, NativeType type, int record_index) {
    if (!ensure_local_slots(state, state->local_count + 1)) {
        return false;
    }
    state->locals[state->local_count].name = name;
    state->locals[state->local_count].type = type;
    state->locals[state->local_count].record_index = record_index;
    state->locals[state->local_count].slot = state->slot_count;
    state->locals[state->local_count].depth = state->depth;
    state->local_count += 1;
    state->slot_count += 1;
    return true;
}

static void pop_slots(CodegenState *state, int depth) {
    while (state->local_count > 0 && state->locals[state->local_count - 1].depth > depth) {
        state->local_count -= 1;
    }
}

static int offset_from_slot(int slot) {
    return 8 * (slot + 1);
}

static int alloc_temp(CodegenState *state) {
    int slot = state->temp_base_slot + state->temp_top;
    state->temp_top += 1;
    return slot;
}

static void free_temp(CodegenState *state) {
    if (state->temp_top > 0) {
        state->temp_top -= 1;
    }
}

static FunctionInfo *find_codegen_function(CodegenState *state, Token name) {
    return find_function(state->functions, state->function_count, name);
}

static bool emit_expr(CodegenState *state, Expr *expr);
static bool emit_stmt(CodegenState *state, Stmt *stmt);

static bool emit_label(CodegenState *state, const char *prefix, int id) {
    return fprintf(state->file, "%s_%d:\n", prefix, id) >= 0;
}

static bool emit_async_launch(CodegenState *state, Expr *launch_expr) {
    static const char *registers[] = {"rcx", "rdx", "r8", "r9"};
    if (launch_expr == NULL ||
        launch_expr->kind != EXPR_LAUNCH ||
        launch_expr->as.launch.call == NULL ||
        launch_expr->as.launch.call->kind != EXPR_CALL ||
        launch_expr->as.launch.call->as.call.callee->kind != EXPR_VARIABLE) {
        set_error(state->diagnostic, launch_expr != NULL ? launch_expr->token : state->function->name, "launch needs a direct task call");
        return false;
    }

    Expr *call = launch_expr->as.launch.call;
    FunctionInfo *function = find_codegen_function(state, call->as.call.callee->as.variable.name);
    if (function == NULL) {
        set_error(state->diagnostic, call->token, "unknown task in launch");
        return false;
    }
    if (function->extern_library != NULL) {
        set_error(state->diagnostic, call->token, "launch currently supports Aben tasks only");
        return false;
    }
    if (call->as.call.arguments.count > 6) {
        set_error(state->diagnostic, call->token, "native backend currently supports up to 6 launch arguments");
        return false;
    }

    int temps[6] = {0, 0, 0, 0, 0, 0};
    for (size_t index = 0; index < call->as.call.arguments.count; ++index) {
        temps[index] = alloc_temp(state);
        if (!emit_expr(state, call->as.call.arguments.items[index]) ||
            fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(temps[index])) < 0) {
            return false;
        }
    }

    if (fprintf(state->file, "    lea rcx, [rip + aben_task_%.*s]\n",
                (int)function->name.length,
                function->name.start) < 0) {
        return false;
    }
    for (size_t index = 0; index < call->as.call.arguments.count; ++index) {
        size_t register_index = index + 1;
        if (register_index < 4) {
            if (fprintf(state->file, "    mov %s, QWORD PTR [rbp-%d]\n",
                        registers[register_index],
                        offset_from_slot(temps[index])) < 0) {
                return false;
            }
        } else if (fprintf(state->file,
                           "    mov rax, QWORD PTR [rbp-%d]\n"
                           "    mov QWORD PTR [rsp+%d], rax\n",
                           offset_from_slot(temps[index]),
                           32 + (int)((register_index - 4) * 8)) < 0) {
            return false;
        }
    }
    for (size_t index = 0; index < call->as.call.arguments.count; ++index) {
        free_temp(state);
    }
    return fprintf(state->file, "    call aben_async_launch%zu\n", call->as.call.arguments.count) >= 0;
}

static bool emit_expr(CodegenState *state, Expr *expr) {
    switch (expr->kind) {
        case EXPR_LITERAL:
            switch (expr->as.literal.kind) {
                case LITERAL_NUMBER:
                    return fprintf(state->file, "    mov rax, %lld\n", (long long)expr->as.literal.number) >= 0;
                case LITERAL_BOOL:
                    return fprintf(state->file, "    mov rax, %d\n", expr->as.literal.boolean ? 1 : 0) >= 0;
                case LITERAL_NOTHING:
                    return fputs("    xor rax, rax\n", state->file) != EOF;
                case LITERAL_STRING:
                    return fprintf(state->file, "    lea rax, [rip + aben_str_%d]\n", expr->aux_index) >= 0;
            }
            return false;
        case EXPR_VARIABLE: {
            LocalSlot *slot = find_slot(state, expr->as.variable.name);
            if (slot == NULL) {
                set_error(state->diagnostic, expr->token, "unknown local in code generator");
                return false;
            }
            return fprintf(state->file, "    mov rax, QWORD PTR [rbp-%d]\n", offset_from_slot(slot->slot)) >= 0;
        }
        case EXPR_ASSIGN:
            set_error(state->diagnostic, expr->token, "assignment expressions are not supported in native build");
            return false;
        case EXPR_GROUPING:
            return emit_expr(state, expr->as.grouping.expression);
        case EXPR_LAUNCH:
            return emit_async_launch(state, expr);
        case EXPR_ARRAY:
            return fprintf(state->file, "    lea rax, [rip + aben_arr_%d]\n", expr->aux_index) >= 0;
        case EXPR_INDEX: {
            if (!emit_expr(state, expr->as.index.target)) {
                return false;
            }
            int temp = alloc_temp(state);
            if (fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(temp)) < 0) {
                return false;
            }
            if (!emit_expr(state, expr->as.index.index)) {
                return false;
            }
            if (fprintf(state->file,
                        "    mov rcx, QWORD PTR [rbp-%d]\n"
                        "    mov rax, QWORD PTR [rcx + 8 + rax * 8]\n",
                        offset_from_slot(temp)) < 0) {
                return false;
            }
            free_temp(state);
            return true;
        }
        case EXPR_FIELD: {
            if (expr->as.field.target->kind == EXPR_VARIABLE) {
                int64_t choice_value = 0;
                if (lookup_choice_value(state->program,
                                        expr->as.field.target->as.variable.name,
                                        expr->as.field.name,
                                        &choice_value)) {
                    return fprintf(state->file, "    mov rax, %lld\n", (long long)choice_value) >= 0;
                }
            }
            if (!emit_expr(state, expr->as.field.target)) {
                return false;
            }
            return fprintf(state->file,
                           "    mov rax, QWORD PTR [rax + %d]\n",
                           expr->aux_index * 8) >= 0;
        }
        case EXPR_RECORD_INIT: {
            if (expr->aux_index < 0 || (size_t)expr->aux_index >= state->record_count) {
                set_error(state->diagnostic, expr->token, "unknown structure in native code generator");
                return false;
            }
            RecordInfo *record = &state->records[expr->aux_index];
            int result_slot = alloc_temp(state);
            if (fprintf(state->file,
                        "    mov rcx, %zu\n"
                        "    call aben_memory_alloc\n"
                        "    mov QWORD PTR [rbp-%d], rax\n",
                        record->field_count * 8,
                        offset_from_slot(result_slot)) < 0) {
                return false;
            }
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                FieldInit *field = &expr->as.record_init.fields.items[index];
                int field_index = find_record_field(record, field->name);
                if (field_index < 0) {
                    set_error(state->diagnostic, field->name, "unknown field in structure initializer");
                    free_temp(state);
                    return false;
                }
                if (!emit_expr(state, field->value)) {
                    free_temp(state);
                    return false;
                }
                if (fprintf(state->file,
                            "    mov rcx, QWORD PTR [rbp-%d]\n"
                            "    mov QWORD PTR [rcx + %d], rax\n",
                            offset_from_slot(result_slot),
                            field_index * 8) < 0) {
                    free_temp(state);
                    return false;
                }
            }
            bool ok = fprintf(state->file, "    mov rax, QWORD PTR [rbp-%d]\n", offset_from_slot(result_slot)) >= 0;
            free_temp(state);
            return ok;
        }
        case EXPR_UNARY:
            if (!emit_expr(state, expr->as.unary.right)) {
                return false;
            }
            if (expr->as.unary.op.type == TOKEN_MINUS) {
                return fputs("    neg rax\n", state->file) != EOF;
            }
            return fputs("    cmp rax, 0\n    sete al\n    movzx rax, al\n", state->file) != EOF;
        case EXPR_CALL: {
            static const char *registers[] = {"rcx", "rdx", "r8", "r9"};
            if (expr->as.call.callee->kind != EXPR_VARIABLE) {
                set_error(state->diagnostic, expr->token, "native calls need a task name");
                return false;
            }
            if (token_equals_cstr(expr->as.call.callee->as.variable.name, "size_of")) {
                if (expr->as.call.arguments.count != 1) {
                    set_error(state->diagnostic, expr->token, "size_of needs one argument");
                    return false;
                }
                if (!emit_expr(state, expr->as.call.arguments.items[0])) {
                    return false;
                }
                if (expr->as.call.arguments.items[0]->inferred_type == NATIVE_TYPE_STRING) {
                    return fputs("    mov rcx, rax\n    call strlen\n", state->file) != EOF;
                }
                if (expr->as.call.arguments.items[0]->inferred_type == NATIVE_TYPE_ARRAY_NUMBER ||
                    expr->as.call.arguments.items[0]->inferred_type == NATIVE_TYPE_ARRAY_BOOL) {
                    return fputs("    mov rax, QWORD PTR [rax]\n", state->file) != EOF;
                }
                if (expr->as.call.arguments.items[0]->inferred_type == NATIVE_TYPE_RECORD) {
                    if (expr->as.call.arguments.items[0]->aux_index < 0 ||
                        (size_t)expr->as.call.arguments.items[0]->aux_index >= state->record_count) {
                        set_error(state->diagnostic, expr->token, "unknown structure in native size_of");
                        return false;
                    }
                    return fprintf(state->file,
                                   "    mov rax, %zu\n",
                                   state->records[expr->as.call.arguments.items[0]->aux_index].field_count) >= 0;
                }
                set_error(state->diagnostic, expr->token, "native size_of supports text, arrays, and structures");
                return false;
            }
            if (token_equals_cstr(expr->as.call.callee->as.variable.name, "to_text")) {
                if (expr->as.call.arguments.count != 1) {
                    set_error(state->diagnostic, expr->token, "to_text needs one argument");
                    return false;
                }
                if (!emit_expr(state, expr->as.call.arguments.items[0])) {
                    return false;
                }
                switch (expr->as.call.arguments.items[0]->inferred_type) {
                    case NATIVE_TYPE_NUMBER:
                        return fputs("    mov rcx, rax\n    call aben_to_text_number\n", state->file) != EOF;
                    case NATIVE_TYPE_BOOL:
                        return fputs("    mov rcx, rax\n    call aben_to_text_bool\n", state->file) != EOF;
                    case NATIVE_TYPE_STRING:
                        return fputs("    mov rcx, rax\n    call aben_to_text_string\n", state->file) != EOF;
                    case NATIVE_TYPE_ARRAY_NUMBER:
                        return fputs("    mov rcx, rax\n    call aben_to_text_number_array\n", state->file) != EOF;
                    case NATIVE_TYPE_ARRAY_BOOL:
                        return fputs("    mov rcx, rax\n    call aben_to_text_bool_array\n", state->file) != EOF;
                    default:
                        set_error(state->diagnostic, expr->token, "native to_text supports numbers, yes/no, text, and native arrays");
                        return false;
                }
            }
            {
                const char *builtin_symbol = NULL;
                NativeType builtin_return = NATIVE_TYPE_UNKNOWN;
                NativeType builtin_parameters[7] = {NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN, NATIVE_TYPE_UNKNOWN};
                size_t builtin_parameter_count = 0;
                if (classify_native_builtin(expr->as.call.callee->as.variable.name,
                                            &builtin_symbol,
                                            &builtin_return,
                                            builtin_parameters,
                                            &builtin_parameter_count)) {
                    int temps[7] = {0, 0, 0, 0, 0, 0, 0};
                    for (size_t index = 0; index < builtin_parameter_count; ++index) {
                        temps[index] = alloc_temp(state);
                        if (!emit_expr(state, expr->as.call.arguments.items[index]) ||
                            fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(temps[index])) < 0) {
                            return false;
                        }
                    }
                    for (size_t index = 0; index < builtin_parameter_count; ++index) {
                        if (index < 4) {
                            if (fprintf(state->file, "    mov %s, QWORD PTR [rbp-%d]\n", registers[index], offset_from_slot(temps[index])) < 0) {
                                return false;
                            }
                        } else if (fprintf(state->file, "    mov rax, QWORD PTR [rbp-%d]\n    mov QWORD PTR [rsp+%d], rax\n",
                                           offset_from_slot(temps[index]),
                                           32 + (int)((index - 4) * 8)) < 0) {
                            return false;
                        }
                    }
                    for (size_t index = 0; index < builtin_parameter_count; ++index) {
                        free_temp(state);
                    }
                    ABEN_UNUSED(builtin_return);
                    return fprintf(state->file, "    call %s\n", builtin_symbol) >= 0;
                }
            }
            FunctionInfo *function = find_codegen_function(state, expr->as.call.callee->as.variable.name);
            if (function == NULL) {
                set_error(state->diagnostic, expr->token, "unknown task in code generator");
                return false;
            }
            int temps[7] = {0, 0, 0, 0, 0, 0, 0};
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                temps[index] = alloc_temp(state);
                if (!emit_expr(state, expr->as.call.arguments.items[index]) ||
                    fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(temps[index])) < 0) {
                    return false;
                }
            }
            if (function->extern_library != NULL) {
                static const char *extern_registers[] = {"r8", "r9"};
                size_t extern_label_id = function->name.line * 1000 + function->name.column;
                if (fprintf(state->file,
                            "    lea rcx, [rip + aben_extern_lib_%zu]\n"
                            "    lea rdx, [rip + aben_extern_sym_%zu]\n",
                            extern_label_id,
                            extern_label_id) < 0) {
                    return false;
                }
                for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                    if (index < 2) {
                        if (fprintf(state->file, "    mov %s, QWORD PTR [rbp-%d]\n", extern_registers[index], offset_from_slot(temps[index])) < 0) {
                            return false;
                        }
                    } else if (fprintf(state->file, "    mov rax, QWORD PTR [rbp-%d]\n    mov QWORD PTR [rsp+%d], rax\n",
                                       offset_from_slot(temps[index]),
                                       32 + (int)((index - 2) * 8)) < 0) {
                        return false;
                    }
                }
                for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                    free_temp(state);
                }
                if (fprintf(state->file, "    call aben_ffi_invoke%zu\n", expr->as.call.arguments.count) < 0) {
                    return false;
                }
                switch (function->extern_return_type) {
                    case FFI_TYPE_CSTRING:
                        return fputs("    mov rcx, rax\n    call aben_memory_read_cstring\n", state->file) != EOF;
                    case FFI_TYPE_BOOL:
                        return fputs("    cmp rax, 0\n    setne al\n    movzx rax, al\n", state->file) != EOF;
                    case FFI_TYPE_VOID:
                        return fputs("    xor rax, rax\n", state->file) != EOF;
                    case FFI_TYPE_NUMBER:
                    case FFI_TYPE_PTR:
                    default:
                        return true;
                }
            }
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                if (index < 4) {
                    if (fprintf(state->file, "    mov %s, QWORD PTR [rbp-%d]\n", registers[index], offset_from_slot(temps[index])) < 0) {
                        return false;
                    }
                } else if (fprintf(state->file, "    mov rax, QWORD PTR [rbp-%d]\n    mov QWORD PTR [rsp+32], rax\n",
                                   offset_from_slot(temps[index])) < 0) {
                    return false;
                }
            }
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                free_temp(state);
            }
            return fprintf(state->file, "    call aben_task_%.*s\n", (int)function->name.length, function->name.start) >= 0;
        }
        case EXPR_BINARY:
            break;
    }

    if (expr->as.binary.op.type == TOKEN_AND || expr->as.binary.op.type == TOKEN_OR) {
        int false_label = state->label_counter++;
        int end_label = state->label_counter++;
        if (!emit_expr(state, expr->as.binary.left)) {
            return false;
        }
        if (expr->as.binary.op.type == TOKEN_AND) {
            if (fprintf(state->file, "    cmp rax, 0\n    je aben_logic_%d\n", false_label) < 0) {
                return false;
            }
            if (!emit_expr(state, expr->as.binary.right)) {
                return false;
            }
            if (fprintf(state->file,
                        "    cmp rax, 0\n    sete al\n    xor al, 1\n    movzx rax, al\n"
                        "    jmp aben_logic_%d\n"
                        "aben_logic_%d:\n"
                        "    xor rax, rax\n"
                        "aben_logic_%d:\n",
                        end_label,
                        false_label,
                        end_label) < 0) {
                return false;
            }
            return true;
        }
        if (fprintf(state->file, "    cmp rax, 0\n    jne aben_logic_%d\n", false_label) < 0) {
            return false;
        }
        if (!emit_expr(state, expr->as.binary.right)) {
            return false;
        }
        if (fprintf(state->file,
                    "    cmp rax, 0\n    setne al\n    movzx rax, al\n"
                    "    jmp aben_logic_%d\n"
                    "aben_logic_%d:\n"
                    "    mov rax, 1\n"
                    "aben_logic_%d:\n",
                    end_label,
                    false_label,
                    end_label) < 0) {
            return false;
        }
        return true;
    }

    int temp = alloc_temp(state);
    if (!emit_expr(state, expr->as.binary.left) ||
        fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(temp)) < 0 ||
        !emit_expr(state, expr->as.binary.right)) {
        return false;
    }

    bool ok = true;
    switch (expr->as.binary.op.type) {
        case TOKEN_PLUS:
            if (expr->as.binary.left->inferred_type == NATIVE_TYPE_STRING &&
                expr->as.binary.right->inferred_type == NATIVE_TYPE_STRING) {
                ok = fprintf(state->file,
                             "    mov rdx, rax\n"
                             "    mov rcx, QWORD PTR [rbp-%d]\n"
                             "    call aben_string_concat\n",
                             offset_from_slot(temp)) >= 0;
                break;
            }
            ok = fprintf(state->file, "    mov rcx, QWORD PTR [rbp-%d]\n    add rax, rcx\n", offset_from_slot(temp)) >= 0;
            break;
        case TOKEN_MINUS:
            ok = fprintf(state->file,
                         "    mov rcx, rax\n"
                         "    mov rax, QWORD PTR [rbp-%d]\n"
                         "    sub rax, rcx\n",
                         offset_from_slot(temp)) >= 0;
            break;
        case TOKEN_STAR:
            ok = fprintf(state->file, "    mov rcx, QWORD PTR [rbp-%d]\n    imul rax, rcx\n", offset_from_slot(temp)) >= 0;
            break;
        case TOKEN_SLASH:
        case TOKEN_PERCENT:
            ok = fprintf(state->file,
                         "    mov rcx, rax\n"
                         "    mov rax, QWORD PTR [rbp-%d]\n"
                         "    cqo\n"
                         "    idiv rcx\n",
                         offset_from_slot(temp)) >= 0;
            if (ok && expr->as.binary.op.type == TOKEN_PERCENT) {
                ok = fputs("    mov rax, rdx\n", state->file) != EOF;
            }
            break;
        case TOKEN_GREATER:
        case TOKEN_GREATER_EQUAL:
        case TOKEN_LESS:
        case TOKEN_LESS_EQUAL:
        case TOKEN_EQUAL_EQUAL:
        case TOKEN_BANG_EQUAL: {
            if (expr->as.binary.left->inferred_type == NATIVE_TYPE_STRING &&
                expr->as.binary.right->inferred_type == NATIVE_TYPE_STRING) {
                ok = fprintf(state->file,
                             "    mov rdx, rax\n"
                             "    mov rcx, QWORD PTR [rbp-%d]\n"
                             "    call aben_string_equal\n",
                             offset_from_slot(temp)) >= 0;
                if (ok && expr->as.binary.op.type == TOKEN_BANG_EQUAL) {
                    ok = fputs("    xor eax, 1\n", state->file) != EOF;
                }
                break;
            }
            const char *set_op = "sete";
            if (expr->as.binary.op.type == TOKEN_GREATER) {
                set_op = "setg";
            } else if (expr->as.binary.op.type == TOKEN_GREATER_EQUAL) {
                set_op = "setge";
            } else if (expr->as.binary.op.type == TOKEN_LESS) {
                set_op = "setl";
            } else if (expr->as.binary.op.type == TOKEN_LESS_EQUAL) {
                set_op = "setle";
            } else if (expr->as.binary.op.type == TOKEN_BANG_EQUAL) {
                set_op = "setne";
            }
            ok = fprintf(state->file,
                         "    mov rcx, rax\n"
                         "    mov rax, QWORD PTR [rbp-%d]\n"
                         "    cmp rax, rcx\n"
                         "    %s al\n"
                         "    movzx rax, al\n",
                         offset_from_slot(temp),
                         set_op) >= 0;
            break;
        }
        default:
            set_error(state->diagnostic, expr->token, "unsupported operator in code generator");
            ok = false;
            break;
    }

    free_temp(state);
    return ok;
}

static bool emit_stmt(CodegenState *state, Stmt *stmt) {
    if (stmt == NULL) {
        return true;
    }

    switch (stmt->kind) {
        case STMT_EXPR:
            return emit_expr(state, stmt->as.expr.expression);
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
            set_error(state->diagnostic, stmt->token, "imports must be resolved before native compilation");
            return false;
        case STMT_EXTERN_TASK:
            return true;
        case STMT_RECORD:
        case STMT_CHOICE:
            return true;
        case STMT_HOLD:
            if (!push_slot(state,
                           stmt->as.hold.name,
                           (NativeType)stmt->as.hold.initializer->inferred_type,
                           stmt->as.hold.initializer->inferred_type == NATIVE_TYPE_RECORD ? stmt->as.hold.initializer->aux_index : -1) ||
                !emit_expr(state, stmt->as.hold.initializer)) {
                return false;
            }
            return fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n",
                           offset_from_slot(state->locals[state->local_count - 1].slot)) >= 0;
        case STMT_CHANGE: {
            if (stmt->as.change.target->kind == EXPR_VARIABLE) {
                LocalSlot *slot = find_slot(state, stmt->as.change.target->as.variable.name);
                if (slot == NULL) {
                    set_error(state->diagnostic, stmt->token, "unknown local in code generator");
                    return false;
                }
                if (!emit_expr(state, stmt->as.change.value)) {
                    return false;
                }
                return fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(slot->slot)) >= 0;
            }
            if (stmt->as.change.target->kind == EXPR_FIELD) {
                if (stmt->as.change.target->as.field.target->kind == EXPR_VARIABLE) {
                    int64_t ignored_choice_value = 0;
                    if (lookup_choice_value(state->program,
                                            stmt->as.change.target->as.field.target->as.variable.name,
                                            stmt->as.change.target->as.field.name,
                                            &ignored_choice_value)) {
                        set_error(state->diagnostic, stmt->token, "cannot change a choice value");
                        return false;
                    }
                }
                if (!emit_expr(state, stmt->as.change.target->as.field.target)) {
                    return false;
                }
                int target_slot = alloc_temp(state);
                if (fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(target_slot)) < 0) {
                    free_temp(state);
                    return false;
                }
                if (!emit_expr(state, stmt->as.change.value)) {
                    free_temp(state);
                    return false;
                }
                bool ok = fprintf(state->file,
                                  "    mov rcx, QWORD PTR [rbp-%d]\n"
                                  "    mov QWORD PTR [rcx + %d], rax\n",
                                  offset_from_slot(target_slot),
                                  stmt->as.change.target->aux_index * 8) >= 0;
                free_temp(state);
                return ok;
            }
            set_error(state->diagnostic, stmt->token, "native build only supports changing names or structure fields");
            return false;
        }
        case STMT_SHOW:
            if (!emit_expr(state, stmt->as.show.expression)) {
                return false;
            }
            if (fputs("    mov rcx, rax\n", state->file) == EOF) {
                return false;
            }
            if (stmt->as.show.expression->inferred_type == NATIVE_TYPE_NUMBER) {
                return fputs(stmt->as.show.newline ? "    call aben_show_number\n" : "    call aben_show_number_inline\n", state->file) != EOF;
            }
            if (stmt->as.show.expression->inferred_type == NATIVE_TYPE_STRING) {
                return fputs(stmt->as.show.newline ? "    call aben_show_string\n" : "    call aben_show_string_inline\n", state->file) != EOF;
            }
            if (stmt->as.show.expression->inferred_type == NATIVE_TYPE_BOOL) {
                return fputs(stmt->as.show.newline ? "    call aben_show_bool\n" : "    call aben_show_bool_inline\n", state->file) != EOF;
            }
            return fputs(stmt->as.show.newline ? "    call aben_show_nothing\n" : "    call aben_show_nothing_inline\n", state->file) != EOF;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            state->depth += 1;
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                if (!emit_stmt(state, stmt->as.block.statements.items[index])) {
                    return false;
                }
            }
            state->depth -= 1;
            pop_slots(state, state->depth);
            return true;
        case STMT_IF: {
            int else_label = state->label_counter++;
            int end_label = state->label_counter++;
            if (!emit_expr(state, stmt->as.if_stmt.condition) ||
                fprintf(state->file, "    cmp rax, 0\n    je aben_if_%d\n", else_label) < 0 ||
                !emit_stmt(state, stmt->as.if_stmt.then_branch) ||
                fprintf(state->file, "    jmp aben_if_%d\n", end_label) < 0 ||
                !emit_label(state, "aben_if", else_label)) {
                return false;
            }
            if (stmt->as.if_stmt.else_branch != NULL && !emit_stmt(state, stmt->as.if_stmt.else_branch)) {
                return false;
            }
            return emit_label(state, "aben_if", end_label);
        }
        case STMT_WHILE: {
            int loop_label = state->label_counter++;
            int end_label = state->label_counter++;
            state->break_labels[state->loop_depth] = end_label;
            state->continue_labels[state->loop_depth] = loop_label;
            state->loop_kinds[state->loop_depth] = 0;
            state->loop_depth += 1;
            if (!emit_label(state, "aben_loop", loop_label) ||
                !emit_expr(state, stmt->as.while_stmt.condition) ||
                fprintf(state->file, "    cmp rax, 0\n    je aben_loop_%d\n", end_label) < 0 ||
                !emit_stmt(state, stmt->as.while_stmt.body) ||
                fprintf(state->file, "    jmp aben_loop_%d\n", loop_label) < 0 ||
                !emit_label(state, "aben_loop", end_label)) {
                state->loop_depth -= 1;
                return false;
            }
            state->loop_depth -= 1;
            return true;
        }
        case STMT_REPEAT: {
            int counter_slot = alloc_temp(state);
            int loop_label = state->label_counter++;
            int end_label = state->label_counter++;
            state->break_labels[state->loop_depth] = end_label;
            state->continue_labels[state->loop_depth] = loop_label;
            state->loop_kinds[state->loop_depth] = 1;
            state->loop_depth += 1;
            if (!emit_expr(state, stmt->as.repeat_stmt.count) ||
                fprintf(state->file, "    mov QWORD PTR [rbp-%d], rax\n", offset_from_slot(counter_slot)) < 0 ||
                !emit_label(state, "aben_repeat", loop_label) ||
                fprintf(state->file,
                        "    cmp QWORD PTR [rbp-%d], 0\n"
                        "    jle aben_repeat_%d\n",
                        offset_from_slot(counter_slot),
                        end_label) < 0 ||
                !emit_stmt(state, stmt->as.repeat_stmt.body) ||
                fprintf(state->file,
                        "    sub QWORD PTR [rbp-%d], 1\n"
                        "    jmp aben_repeat_%d\n",
                        offset_from_slot(counter_slot),
                        loop_label) < 0 ||
                !emit_label(state, "aben_repeat", end_label)) {
                state->loop_depth -= 1;
                return false;
            }
            state->loop_depth -= 1;
            free_temp(state);
            return true;
        }
        case STMT_TASK:
            set_error(state->diagnostic, stmt->token, "nested tasks are not supported in native build");
            return false;
        case STMT_GIVE:
            if (stmt->as.give.value != NULL && !emit_expr(state, stmt->as.give.value)) {
                return false;
            }
            if (stmt->as.give.value == NULL && fputs("    xor rax, rax\n", state->file) == EOF) {
                return false;
            }
            return fprintf(state->file, "    jmp %s\n", state->end_label) >= 0;
        case STMT_BREAK:
            if (state->loop_depth <= 0) {
                set_error(state->diagnostic, stmt->token, "break can only be used inside a loop");
                return false;
            }
            return fprintf(state->file,
                           state->loop_kinds[state->loop_depth - 1] == 0 ? "    jmp aben_loop_%d\n" : "    jmp aben_repeat_%d\n",
                           state->break_labels[state->loop_depth - 1]) >= 0;
        case STMT_CONTINUE:
            if (state->loop_depth <= 0) {
                set_error(state->diagnostic, stmt->token, "continue can only be used inside a loop");
                return false;
            }
            return fprintf(state->file,
                           state->loop_kinds[state->loop_depth - 1] == 0 ? "    jmp aben_loop_%d\n" : "    jmp aben_repeat_%d\n",
                           state->continue_labels[state->loop_depth - 1]) >= 0;
        case STMT_MEANWHILE: {
            Expr launch_expr;
            memset(&launch_expr, 0, sizeof(launch_expr));
            launch_expr.kind = EXPR_LAUNCH;
            launch_expr.token = stmt->token;
            launch_expr.as.launch.call = stmt->as.meanwhile_stmt.call;
            if (!emit_async_launch(state, &launch_expr)) {
                return false;
            }
            return true;
        }
    }
    return false;
}

static bool emit_function(FILE *file,
                          Diagnostic *diagnostic,
                          Program *program,
                          FunctionInfo *function,
                          FunctionInfo *functions,
                          size_t function_count,
                          RecordInfo *records,
                          size_t record_count) {
    bool count_ok = true;
    int local_count = count_locals_stmt(function->body, diagnostic, &count_ok);
    if (!count_ok) {
        return false;
    }

    CodegenState state;
    memset(&state, 0, sizeof(state));
    state.file = file;
    state.program = program;
    state.diagnostic = diagnostic;
    state.functions = functions;
    state.function_count = function_count;
    state.records = records;
    state.record_count = record_count;
    state.function = function;
    state.depth = 0;
    state.slot_count = 0;
    state.temp_capacity = 16;
    state.label_counter = (int)(function - functions) * 1000;
    snprintf(state.end_label, sizeof(state.end_label), "aben_task_end_%.*s", (int)function->name.length, function->name.start);

    for (size_t index = 0; index < function->parameter_count; ++index) {
        if (!push_slot(&state, function->parameters[index], function->parameter_types[index], -1)) {
            diagnostic->message = "failed to allocate code generator locals";
            diagnostic->line = 1;
            diagnostic->column = 1;
            free(state.locals);
            return false;
        }
    }

    state.temp_base_slot = (int)function->parameter_count + local_count;
    int frame_size = ((state.temp_base_slot + state.temp_capacity) * 8 + 32 + 15) & ~15;

    if (fprintf(file,
                ".globl aben_task_%.*s\n"
                "aben_task_%.*s:\n"
                "    push rbp\n"
                "    mov rbp, rsp\n"
                "    sub rsp, %d\n",
                (int)function->name.length, function->name.start,
                (int)function->name.length, function->name.start,
                frame_size) < 0) {
        free(state.locals);
        return false;
    }

    static const char *registers[] = {"rcx", "rdx", "r8", "r9"};
    for (size_t index = 0; index < function->parameter_count; ++index) {
        if (index < 4) {
            if (fprintf(file, "    mov QWORD PTR [rbp-%d], %s\n", offset_from_slot((int)index), registers[index]) < 0) {
                free(state.locals);
                return false;
            }
        } else if (fprintf(file, "    mov rax, QWORD PTR [rbp+%d]\n    mov QWORD PTR [rbp-%d], rax\n",
                           48 + (int)((index - 4) * 8),
                           offset_from_slot((int)index)) < 0) {
            free(state.locals);
            return false;
        }
    }

    state.depth = 1;
    if (!emit_stmt(&state, function->body)) {
        free(state.locals);
        return false;
    }

    if (function->return_type == NATIVE_TYPE_NOTHING && fputs("    xor rax, rax\n", file) == EOF) {
        free(state.locals);
        return false;
    }
    if (fprintf(file, "%s:\n    mov rsp, rbp\n    pop rbp\n    ret\n\n", state.end_label) < 0) {
        free(state.locals);
        return false;
    }

    free(state.locals);
    return true;
}

bool emit_assembly(const SourceView *source, Program *program, FunctionInfo *functions, size_t function_count, const char *asm_path, Diagnostic *diagnostic) {
    FILE *file = fopen(asm_path, "wb");
    if (file == NULL) {
        diagnostic->message = "failed to create generated assembly";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    RecordInfo *records = NULL;
    size_t record_count = 0;
    if (!gather_record_info(program, &records, &record_count, diagnostic)) {
        fclose(file);
        return false;
    }

    size_t task_count = 0;
    for (size_t index = 0; index < function_count; ++index) {
        if (functions[index].extern_library == NULL) {
            task_count += 1;
        }
    }
    uint64_t source_hash = source != NULL && source->source != NULL ? fnv1a64_bytes(source->source, source->length) : 0;

    bool ok =
        fputs(".intel_syntax noprefix\n"
              ".extern printf\n"
              ".extern puts\n"
              ".extern strlen\n"
              ".extern aben_runtime_init\n"
              ".extern aben_meanwhile_start\n"
              ".extern aben_async_launch0\n"
              ".extern aben_async_launch1\n"
              ".extern aben_async_launch2\n"
              ".extern aben_async_launch3\n"
              ".extern aben_async_launch4\n"
              ".extern aben_async_launch5\n"
              ".extern aben_async_launch6\n"
              ".extern aben_async_done\n"
              ".extern aben_async_wait\n"
              ".extern aben_async_await\n"
              ".extern aben_async_error\n"
              ".extern aben_args_count\n"
              ".extern aben_arg_at\n"
              ".extern aben_memory_alloc\n"
              ".extern aben_memory_free\n"
              ".extern aben_memory_fill\n"
              ".extern aben_memory_copy\n"
              ".extern aben_memory_read8\n"
              ".extern aben_memory_write8\n"
              ".extern aben_memory_read32\n"
              ".extern aben_memory_write32\n"
              ".extern aben_memory_read64\n"
              ".extern aben_memory_write64\n"
              ".extern aben_text_address\n"
              ".extern aben_memory_read_cstring\n"
              ".extern aben_ffi_load_library\n"
              ".extern aben_ffi_free_library\n"
              ".extern aben_ffi_get_symbol\n"
              ".extern aben_ffi_last_error\n"
              ".extern aben_ffi_last_error_text\n"
              ".extern aben_ffi_call0\n"
              ".extern aben_ffi_call1\n"
              ".extern aben_ffi_call2\n"
              ".extern aben_ffi_call3\n"
              ".extern aben_ffi_call4\n"
              ".extern aben_ffi_call5\n"
              ".extern aben_ffi_call6\n"
              ".extern aben_ffi_invoke0\n"
              ".extern aben_ffi_invoke1\n"
              ".extern aben_ffi_invoke2\n"
              ".extern aben_ffi_invoke3\n"
              ".extern aben_ffi_invoke4\n"
              ".extern aben_ffi_invoke5\n"
              ".extern aben_ffi_invoke6\n"
              ".extern aben_crypto_random_number\n"
              ".extern aben_crypto_random_between\n"
              ".extern aben_crypto_random_hex\n"
              ".extern aben_crypto_uuid_v4\n"
              ".extern aben_crypto_sha1\n"
              ".extern aben_crypto_sha256\n"
              ".extern aben_crypto_sha512\n"
              ".extern aben_crypto_md5\n"
              ".extern aben_input\n"
              ".extern aben_file_exists\n"
              ".extern aben_delete_file\n"
              ".extern aben_copy_file\n"
              ".extern aben_move_file\n"
              ".extern aben_make_dir\n"
              ".extern aben_dir_exists\n"
              ".extern aben_file_size\n"
              ".extern aben_current_dir\n"
              ".extern aben_set_current_dir\n"
              ".extern aben_read_text\n"
              ".extern aben_write_text\n"
              ".extern aben_append_text\n"
              ".extern aben_text_upper\n"
              ".extern aben_text_lower\n"
              ".extern aben_text_contains\n"
              ".extern aben_text_starts_with\n"
              ".extern aben_text_ends_with\n"
              ".extern aben_text_find\n"
              ".extern aben_text_trim\n"
              ".extern aben_text_before\n"
              ".extern aben_text_after\n"
              ".extern aben_text_replace\n"
              ".extern aben_math_pow\n"
              ".extern aben_math_sqrt_floor\n"
              ".extern aben_math_max\n"
              ".extern aben_math_min\n"
              ".extern aben_math_clamp\n"
              ".extern aben_http_status\n"
              ".extern aben_http_get\n"
              ".extern aben_http_post\n"
              ".extern aben_http_clear_headers\n"
              ".extern aben_http_add_header\n"
              ".extern aben_http_send\n"
              ".extern aben_http_response_headers\n"
              ".extern aben_http_status_text\n"
              ".extern aben_http_last_header\n"
              ".extern aben_http_url_encode\n"
              ".extern aben_show_number\n"
              ".extern aben_show_number_inline\n"
              ".extern aben_show_string\n"
              ".extern aben_show_string_inline\n"
              ".extern aben_show_bool\n"
              ".extern aben_show_bool_inline\n"
              ".extern aben_show_nothing\n"
              ".extern aben_show_nothing_inline\n"
              ".extern aben_string_equal\n"
              ".extern aben_string_concat\n"
              ".extern aben_to_text_number\n"
              ".extern aben_to_text_bool\n"
              ".extern aben_to_text_string\n"
              ".extern aben_to_text_number_array\n"
              ".extern aben_to_text_bool_array\n"
              ".extern aben_webserver_accept_once\n"
              ".extern aben_webserver_last_method\n"
              ".extern aben_webserver_last_path\n"
              ".extern aben_webserver_last_query\n"
              ".extern aben_webserver_last_body\n"
              ".extern aben_webserver_all_headers\n"
              ".extern aben_webserver_last_header\n"
              ".extern aben_webserver_last_remote_address\n"
              ".extern aben_webserver_set_status\n"
              ".extern aben_webserver_clear_headers\n"
              ".extern aben_webserver_add_header\n"
              ".extern aben_webserver_set_status_text\n"
              ".extern aben_webserver_reply_last\n"
              ".extern aben_webserver_reply_once\n"
              ".extern aben_webserver_bind\n"
              ".extern aben_webserver_receive\n"
              ".extern aben_webserver_reply\n"
              ".extern aben_webserver_close\n"
              ".extern aben_webserver_set_rate_limit\n"
              ".extern aben_webserver_clear_rate_limit\n"
              ".extern aben_websocket_roundtrip\n"
              ".extern aben_winapi_sleep\n"
              ".extern aben_winapi_shell\n"
              ".extern aben_unsafe_shell_capture\n"
              ".extern aben_winapi_open\n"
              ".extern aben_winapi_message\n"
              ".section .abmeta,\"dr\"\n"
              "aben_meta_magic:\n    .asciz \"ABENOJUR-PE\"\n"
              "aben_meta_version:\n    .asciz \"native-v0\"\n"
              ".section .abconst,\"dr\"\n",
              file) != EOF;

    if (ok) {
        ok = fprintf(file,
                     ".section .abmeta,\"dr\"\n"
                     "aben_meta_source_hash:\n    .quad 0x%llx\n"
                     "aben_meta_task_count:\n    .quad %zu\n"
                     "aben_meta_entry_name:\n    .asciz \"start\"\n"
                     ".section .abconst,\"dr\"\n",
                     (unsigned long long)source_hash,
                     task_count) >= 0;
    }

    if (ok) {
        for (size_t index = 0; index < program->statements.count; ++index) {
            ok = emit_stmt_data(file, program->statements.items[index]);
            if (!ok) {
                break;
            }
        }
    }

    if (ok) {
        for (size_t index = 0; index < function_count; ++index) {
            if (functions[index].extern_library == NULL) {
                continue;
            }
            int label_id = functions[index].name.line * 1000 + (int)functions[index].name.column;
            if (fprintf(file,
                        "aben_extern_lib_%d:\n    .asciz ",
                        label_id) < 0 ||
                !write_asm_string(file, functions[index].extern_library, strlen(functions[index].extern_library)) ||
                fputs("\n", file) == EOF ||
                fprintf(file,
                        "aben_extern_sym_%d:\n    .asciz ",
                        label_id) < 0 ||
                !write_asm_string(file, functions[index].extern_symbol, strlen(functions[index].extern_symbol)) ||
                fputs("\n", file) == EOF) {
                ok = false;
                break;
            }
        }
    }

    if (ok) {
        ok = fputs(".section .abtext,\"xr\"\n", file) != EOF;
    }

    if (ok) {
        for (size_t index = 0; index < function_count; ++index) {
            if (!functions[index].reachable) {
                continue;
            }
            if (functions[index].extern_library != NULL) {
                continue;
            }
            ok = emit_function(file,
                               diagnostic,
                               program,
                               &functions[index],
                               functions,
                               function_count,
                               records,
                               record_count);
            if (!ok) {
                break;
            }
        }
    }

    if (ok) {
        FunctionInfo *start = NULL;
        for (size_t index = 0; index < function_count; ++index) {
            if (token_equals_cstr(functions[index].name, "start")) {
                start = &functions[index];
                break;
            }
        }
        if (fputs(".globl aben_entry_dispatch\n"
                  "aben_entry_dispatch:\n"
                  "    sub rsp, 40\n", file) == EOF) {
            ok = false;
        }
        if (ok && fputs("    call aben_runtime_init\n", file) == EOF) {
            ok = false;
        }
        if (ok && start != NULL) {
            if (start->parameter_count != 0) {
                set_error(diagnostic, start->name, "start task must not take arguments for native build");
                ok = false;
            } else if (fprintf(file, "    call aben_task_%.*s\n", (int)start->name.length, start->name.start) < 0) {
                ok = false;
            }
        }
        if (ok && fputs("    xor eax, eax\n    add rsp, 40\n    ret\n"
                        ".globl main\n"
                        "main:\n"
                        "    jmp aben_entry_dispatch\n", file) == EOF) {
            ok = false;
        }
    }

    fclose(file);
    free_record_info(records, record_count);
    if (!ok && diagnostic->message == NULL) {
        diagnostic->message = "failed while writing native assembly";
        diagnostic->line = 1;
        diagnostic->column = 1;
    }
    return ok;
}
