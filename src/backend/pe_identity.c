#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "pe_identity.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    ABEN_FEATURE_IMPORT = 1u << 0,
    ABEN_FEATURE_EXTERN = 1u << 1,
    ABEN_FEATURE_STRUCTURE = 1u << 2,
    ABEN_FEATURE_CHOICE = 1u << 3,
    ABEN_FEATURE_ARRAY = 1u << 4,
    ABEN_FEATURE_INDEX = 1u << 5,
    ABEN_FEATURE_FIELD = 1u << 6,
    ABEN_FEATURE_UNSAFE = 1u << 7,
    ABEN_FEATURE_MEANWHILE = 1u << 8,
    ABEN_FEATURE_ASYNC = 1u << 12,
    ABEN_FEATURE_OWNER = 1u << 9,
    ABEN_FEATURE_BORROW = 1u << 10,
    ABEN_FEATURE_FFI = 1u << 11
};

typedef struct {
    char *items;
    size_t length;
    size_t capacity;
} ByteBuffer;

typedef struct {
    unsigned char magic[16];
    uint32_t version;
    uint32_t feature_flags;
    uint64_t source_hash;
    uint32_t task_count;
    uint32_t reachable_task_count;
    uint32_t task_name_bytes;
    uint32_t abi_version;
    unsigned char target[16];
} AbenIdentityHeader;

typedef struct {
    unsigned char magic[16];
    uint32_t total_size;
    uint32_t checksum;
} AbenIdentityFooter;

static uint64_t fnv1a64_bytes(const char *text, size_t length) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t index = 0; index < length; ++index) {
        hash ^= (unsigned char)text[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static uint32_t fnv1a32_bytes(const unsigned char *bytes, size_t length) {
    uint32_t hash = 2166136261u;
    for (size_t index = 0; index < length; ++index) {
        hash ^= bytes[index];
        hash *= 16777619u;
    }
    return hash;
}

static bool ensure_buffer(ByteBuffer *buffer, size_t needed) {
    if (buffer->capacity >= needed) {
        return true;
    }
    size_t next = buffer->capacity == 0 ? 128 : buffer->capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    char *items = (char *)realloc(buffer->items, next);
    if (items == NULL) {
        return false;
    }
    buffer->items = items;
    buffer->capacity = next;
    return true;
}

static bool append_name(ByteBuffer *buffer, Token name) {
    if (!ensure_buffer(buffer, buffer->length + name.length + 1)) {
        return false;
    }
    memcpy(buffer->items + buffer->length, name.start, name.length);
    buffer->length += name.length;
    buffer->items[buffer->length++] = '\0';
    return true;
}

static bool append_program_task_names(ByteBuffer *buffer, Program *program, size_t *out_count, Diagnostic *diagnostic) {
    size_t task_count = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_TASK) {
            continue;
        }
        if (!append_name(buffer, stmt->as.task.name)) {
            diagnostic->message = "failed to build Aben executable identity block";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        }
        task_count += 1;
    }
    *out_count = task_count;
    return true;
}

static void scan_expr(Expr *expr, uint32_t *flags) {
    if (expr == NULL) {
        return;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
            return;
        case EXPR_ASSIGN:
            scan_expr(expr->as.assign.value, flags);
            return;
        case EXPR_UNARY:
            scan_expr(expr->as.unary.right, flags);
            return;
        case EXPR_BINARY:
            scan_expr(expr->as.binary.left, flags);
            scan_expr(expr->as.binary.right, flags);
            return;
        case EXPR_GROUPING:
            scan_expr(expr->as.grouping.expression, flags);
            return;
        case EXPR_CALL:
            scan_expr(expr->as.call.callee, flags);
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                scan_expr(expr->as.call.arguments.items[index], flags);
            }
            return;
        case EXPR_LAUNCH:
            *flags |= ABEN_FEATURE_ASYNC;
            scan_expr(expr->as.launch.call, flags);
            return;
        case EXPR_ARRAY:
            *flags |= ABEN_FEATURE_ARRAY;
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                scan_expr(expr->as.array.elements.items[index], flags);
            }
            return;
        case EXPR_INDEX:
            *flags |= ABEN_FEATURE_INDEX;
            scan_expr(expr->as.index.target, flags);
            scan_expr(expr->as.index.index, flags);
            return;
        case EXPR_FIELD:
            *flags |= ABEN_FEATURE_FIELD;
            scan_expr(expr->as.field.target, flags);
            return;
        case EXPR_RECORD_INIT:
            *flags |= ABEN_FEATURE_STRUCTURE;
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                scan_expr(expr->as.record_init.fields.items[index].value, flags);
            }
            return;
    }
}

static void scan_stmt(Stmt *stmt, uint32_t *flags) {
    if (stmt == NULL) {
        return;
    }

    switch (stmt->kind) {
        case STMT_EXPR:
            scan_expr(stmt->as.expr.expression, flags);
            return;
        case STMT_IMPORT:
            *flags |= ABEN_FEATURE_IMPORT;
            return;
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
            *flags |= ABEN_FEATURE_EXTERN | ABEN_FEATURE_FFI;
            return;
        case STMT_RECORD:
            *flags |= ABEN_FEATURE_STRUCTURE;
            return;
        case STMT_CHOICE:
            *flags |= ABEN_FEATURE_CHOICE;
            return;
        case STMT_HOLD:
            scan_expr(stmt->as.hold.initializer, flags);
            return;
        case STMT_CHANGE:
            scan_expr(stmt->as.change.target, flags);
            scan_expr(stmt->as.change.value, flags);
            return;
        case STMT_SHOW:
            scan_expr(stmt->as.show.expression, flags);
            return;
        case STMT_BLOCK:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                scan_stmt(stmt->as.block.statements.items[index], flags);
            }
            return;
        case STMT_IF:
            scan_expr(stmt->as.if_stmt.condition, flags);
            scan_stmt(stmt->as.if_stmt.then_branch, flags);
            scan_stmt(stmt->as.if_stmt.else_branch, flags);
            return;
        case STMT_WHILE:
            scan_expr(stmt->as.while_stmt.condition, flags);
            scan_stmt(stmt->as.while_stmt.body, flags);
            return;
        case STMT_REPEAT:
            scan_expr(stmt->as.repeat_stmt.count, flags);
            scan_stmt(stmt->as.repeat_stmt.body, flags);
            return;
        case STMT_TASK:
            for (size_t index = 0; index < stmt->as.task.parameter_count; ++index) {
                if (stmt->as.task.parameter_modes[index] == PARAM_MODE_OWNER) {
                    *flags |= ABEN_FEATURE_OWNER;
                }
                if (stmt->as.task.parameter_modes[index] == PARAM_MODE_BORROW) {
                    *flags |= ABEN_FEATURE_BORROW;
                }
            }
            if (stmt->as.task.returns_owner) {
                *flags |= ABEN_FEATURE_OWNER;
            }
            scan_stmt(stmt->as.task.body, flags);
            return;
        case STMT_GIVE:
            scan_expr(stmt->as.give.value, flags);
            return;
        case STMT_BREAK:
        case STMT_CONTINUE:
            return;
        case STMT_MEANWHILE:
            *flags |= ABEN_FEATURE_MEANWHILE;
            scan_expr(stmt->as.meanwhile_stmt.call, flags);
            return;
        case STMT_SAFETYDISABLED:
            *flags |= ABEN_FEATURE_UNSAFE;
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                scan_stmt(stmt->as.block.statements.items[index], flags);
            }
            return;
    }
}

static uint32_t collect_feature_flags(Program *program) {
    uint32_t flags = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        scan_stmt(program->statements.items[index], &flags);
    }
    return flags;
}

bool append_aben_exe_identity(const SourceView *source,
                              Program *program,
                              FunctionInfo *functions,
                              size_t function_count,
                              const char *output_path,
                              Diagnostic *diagnostic) {
    ByteBuffer task_names = {0};
    size_t reachable_task_count = 0;

    if (functions != NULL && function_count > 0) {
        for (size_t index = 0; index < function_count; ++index) {
            if (!functions[index].reachable || functions[index].extern_library != NULL) {
                continue;
            }
            if (!append_name(&task_names, functions[index].name)) {
                free(task_names.items);
                diagnostic->message = "failed to build Aben executable identity block";
                diagnostic->line = 1;
                diagnostic->column = 1;
                return false;
            }
            reachable_task_count += 1;
        }
    } else if (!append_program_task_names(&task_names, program, &reachable_task_count, diagnostic)) {
        free(task_names.items);
        return false;
    }

    AbenIdentityHeader header;
    memset(&header, 0, sizeof(header));
    memcpy(header.magic, "ABEN-EXE-ID\0\0\0\1", 16);
    header.version = 1;
    header.feature_flags = collect_feature_flags(program);
    header.source_hash = source != NULL && source->source != NULL ? fnv1a64_bytes(source->source, source->length) : 0;
    header.task_count = functions != NULL && function_count > 0 ? (uint32_t)function_count : (uint32_t)reachable_task_count;
    header.reachable_task_count = (uint32_t)reachable_task_count;
    header.task_name_bytes = (uint32_t)task_names.length;
    header.abi_version = 1;
    memcpy(header.target, "windows-x64", 11);

    ByteBuffer payload = {0};
    size_t total_payload = sizeof(header) + task_names.length;
    if (!ensure_buffer(&payload, total_payload)) {
        free(task_names.items);
        diagnostic->message = "failed to allocate Aben executable identity payload";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    memcpy(payload.items, &header, sizeof(header));
    payload.length = sizeof(header);
    if (task_names.length > 0) {
        memcpy(payload.items + payload.length, task_names.items, task_names.length);
        payload.length += task_names.length;
    }

    AbenIdentityFooter footer;
    memset(&footer, 0, sizeof(footer));
    memcpy(footer.magic, "ABEN-EXE-END\0\0\0\1", 16);
    footer.total_size = (uint32_t)(payload.length + sizeof(footer));
    footer.checksum = fnv1a32_bytes((const unsigned char *)payload.items, payload.length);

    FILE *file = fopen(output_path, "ab");
    if (file == NULL) {
        free(payload.items);
        free(task_names.items);
        diagnostic->message = "failed to reopen native executable for Aben identity";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    bool ok = fwrite(payload.items, 1, payload.length, file) == payload.length &&
              fwrite(&footer, 1, sizeof(footer), file) == sizeof(footer);
    fclose(file);
    free(payload.items);
    free(task_names.items);

    if (!ok) {
        diagnostic->message = "failed to append Aben executable identity";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    return true;
}
