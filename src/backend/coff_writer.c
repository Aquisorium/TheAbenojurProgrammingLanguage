#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "coff_writer.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#pragma pack(push, 1)
typedef struct {
    uint16_t machine;
    uint16_t number_of_sections;
    uint32_t time_date_stamp;
    uint32_t pointer_to_symbol_table;
    uint32_t number_of_symbols;
    uint16_t size_of_optional_header;
    uint16_t characteristics;
} CoffFileHeader;

typedef struct {
    unsigned char name[8];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t pointer_to_relocations;
    uint32_t pointer_to_linenumbers;
    uint16_t number_of_relocations;
    uint16_t number_of_linenumbers;
    uint32_t characteristics;
} CoffSectionHeader;

typedef struct {
    unsigned char name[8];
    uint32_t value;
    int16_t section_number;
    uint16_t type;
    uint8_t storage_class;
    uint8_t number_of_aux_symbols;
} CoffSymbol;

typedef struct {
    uint32_t length;
    uint16_t number_of_relocations;
    uint16_t number_of_linenumbers;
    uint32_t checksum;
    uint16_t number;
    uint8_t selection;
    uint8_t reserved;
    uint16_t high_number;
} CoffSectionAux;
#pragma pack(pop)

enum {
    IMAGE_FILE_MACHINE_AMD64 = 0x8664,
    IMAGE_SYM_CLASS_EXTERNAL = 2,
    IMAGE_SYM_CLASS_STATIC = 3,
    IMAGE_SCN_CNT_INITIALIZED_DATA = 0x00000040u,
    IMAGE_SCN_ALIGN_4BYTES = 0x00300000u,
    IMAGE_SCN_MEM_READ = 0x40000000u
};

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
    ABEN_FEATURE_OWNER = 1u << 9,
    ABEN_FEATURE_BORROW = 1u << 10,
    ABEN_FEATURE_FFI = 1u << 11,
    ABEN_FEATURE_ASYNC = 1u << 12
};

typedef struct {
    char *items;
    size_t count;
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
} AbenObjHeader;

typedef struct {
    uint64_t source_length;
    uint32_t path_length;
    uint32_t flags;
    uint64_t xor_key;
} AbenSourceHeader;

enum {
    ABEN_SOURCE_FLAG_XOR = 1u
};

static uint64_t fnv1a64_bytes(const char *text, size_t length) {
    uint64_t hash = 1469598103934665603ULL;
    for (size_t index = 0; index < length; ++index) {
        hash ^= (unsigned char)text[index];
        hash *= 1099511628211ULL;
    }
    return hash;
}

static unsigned char obfuscate_byte(unsigned char value, uint64_t key, size_t index) {
    unsigned char key_byte = (unsigned char)((key >> ((index & 7u) * 8u)) & 0xFFu);
    unsigned char twist = (unsigned char)(((index * 17u) + 31u) & 0xFFu);
    return (unsigned char)(value ^ key_byte ^ twist);
}

static uint32_t align_up(uint32_t value, uint32_t alignment) {
    uint32_t mask = alignment - 1;
    return (value + mask) & ~mask;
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

static bool append_bytes(ByteBuffer *buffer, const void *bytes, size_t length) {
    if (!ensure_buffer(buffer, buffer->count + length)) {
        return false;
    }
    memcpy(buffer->items + buffer->count, bytes, length);
    buffer->count += length;
    return true;
}

static bool append_cstring(ByteBuffer *buffer, const char *text) {
    return append_bytes(buffer, text, strlen(text) + 1);
}

static bool append_obfuscated_bytes(ByteBuffer *buffer, const char *bytes, size_t length, uint64_t key) {
    for (size_t index = 0; index < length; ++index) {
        unsigned char encoded = obfuscate_byte((unsigned char)bytes[index], key, index);
        if (!append_bytes(buffer, &encoded, 1)) {
            return false;
        }
    }
    return true;
}

static bool append_token_name(ByteBuffer *buffer, Token name) {
    if (!ensure_buffer(buffer, buffer->count + name.length + 1)) {
        return false;
    }
    memcpy(buffer->items + buffer->count, name.start, name.length);
    buffer->count += name.length;
    buffer->items[buffer->count++] = '\0';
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
        case STMT_SAFETYDISABLED:
            if (stmt->kind == STMT_SAFETYDISABLED) {
                *flags |= ABEN_FEATURE_UNSAFE;
            }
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
                } else {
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
    }
}

static uint32_t collect_feature_flags(Program *program) {
    uint32_t flags = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        scan_stmt(program->statements.items[index], &flags);
    }
    return flags;
}

static bool append_program_task_names(ByteBuffer *constants, Program *program, size_t *out_count, Diagnostic *diagnostic) {
    size_t task_count = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_TASK) {
            continue;
        }
        if (!append_token_name(constants, stmt->as.task.name)) {
            diagnostic->message = "failed to allocate COFF task table";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        }
        task_count += 1;
    }
    *out_count = task_count;
    return true;
}

bool emit_coff_object(const SourceView *source,
                      Program *program,
                      FunctionInfo *functions,
                      size_t function_count,
                      const char *output_path,
                      Diagnostic *diagnostic) {
    ByteBuffer meta = {0};
    ByteBuffer constants = {0};
    ByteBuffer source_data = {0};
    FILE *file = NULL;

    size_t reachable_task_count = 0;
    if (functions != NULL && function_count > 0) {
        for (size_t index = 0; index < function_count; ++index) {
            if (!functions[index].reachable || functions[index].extern_library != NULL) {
                continue;
            }
            if (!append_token_name(&constants, functions[index].name)) {
                diagnostic->message = "failed to allocate COFF task table";
                diagnostic->line = 1;
                diagnostic->column = 1;
                goto fail;
            }
            reachable_task_count += 1;
        }
    } else if (!append_program_task_names(&constants, program, &reachable_task_count, diagnostic)) {
        goto fail;
    }

    AbenObjHeader meta_header;
    memset(&meta_header, 0, sizeof(meta_header));
    memcpy(meta_header.magic, "ABEN-OBJ-COFF\0\1", 16);
    meta_header.version = 1;
    meta_header.feature_flags = collect_feature_flags(program);
    meta_header.source_hash = source != NULL && source->source != NULL ? fnv1a64_bytes(source->source, source->length) : 0;
    meta_header.task_count = functions != NULL && function_count > 0 ? (uint32_t)function_count : (uint32_t)reachable_task_count;
    meta_header.reachable_task_count = (uint32_t)reachable_task_count;
    meta_header.task_name_bytes = (uint32_t)constants.count;
    meta_header.abi_version = 1;
    memcpy(meta_header.target, "windows-x64", 11);
    if (!append_bytes(&meta, &meta_header, sizeof(meta_header))) {
        diagnostic->message = "failed to allocate COFF metadata";
        diagnostic->line = 1;
        diagnostic->column = 1;
        goto fail;
    }
    if (!append_cstring(&meta, "Abenojur COFF object v1")) {
        diagnostic->message = "failed to extend COFF metadata";
        diagnostic->line = 1;
        diagnostic->column = 1;
        goto fail;
    }

    {
        AbenSourceHeader source_header;
        const char *path = source != NULL && source->path != NULL ? source->path : "";
        const char *text = source != NULL && source->source != NULL ? source->source : "";
        size_t path_length = strlen(path);
        size_t text_length = source != NULL ? source->length : 0;
        uint64_t xor_key = meta_header.source_hash ^ 0x9E3779B185EBCA87ULL;
        if (xor_key == 0) {
            xor_key = 0xA8F13C4D95E2716BULL;
        }
        memset(&source_header, 0, sizeof(source_header));
        source_header.source_length = (uint64_t)text_length;
        source_header.path_length = (uint32_t)path_length;
        source_header.flags = ABEN_SOURCE_FLAG_XOR;
        source_header.xor_key = xor_key;
        if (!append_bytes(&source_data, &source_header, sizeof(source_header)) ||
            !append_obfuscated_bytes(&source_data, path, path_length, xor_key) ||
            !append_obfuscated_bytes(&source_data, text, text_length, xor_key ^ 0xC3D2E1F0A5968778ULL)) {
            diagnostic->message = "failed to allocate embedded source section";
            diagnostic->line = 1;
            diagnostic->column = 1;
            goto fail;
        }
    }

    CoffFileHeader file_header;
    memset(&file_header, 0, sizeof(file_header));
    file_header.machine = IMAGE_FILE_MACHINE_AMD64;
    file_header.number_of_sections = 3;

    uint32_t section_table_size = 3 * (uint32_t)sizeof(CoffSectionHeader);
    uint32_t meta_offset = align_up((uint32_t)sizeof(CoffFileHeader) + section_table_size, 4);
    uint32_t const_offset = align_up(meta_offset + (uint32_t)meta.count, 4);
    uint32_t source_offset = align_up(const_offset + (uint32_t)constants.count, 4);
    uint32_t symtab_offset = align_up(source_offset + (uint32_t)source_data.count, 4);

    file_header.pointer_to_symbol_table = symtab_offset;
    file_header.number_of_symbols = 10;

    CoffSectionHeader meta_section;
    memset(&meta_section, 0, sizeof(meta_section));
    memcpy(meta_section.name, ".abmeta", 7);
    meta_section.size_of_raw_data = (uint32_t)meta.count;
    meta_section.pointer_to_raw_data = meta_offset;
    meta_section.characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_MEM_READ;

    CoffSectionHeader const_section;
    memset(&const_section, 0, sizeof(const_section));
    memcpy(const_section.name, ".abconst", 8);
    const_section.size_of_raw_data = (uint32_t)constants.count;
    const_section.pointer_to_raw_data = const_offset;
    const_section.characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_MEM_READ;

    CoffSectionHeader source_section;
    memset(&source_section, 0, sizeof(source_section));
    memcpy(source_section.name, ".absrc", 6);
    source_section.size_of_raw_data = (uint32_t)source_data.count;
    source_section.pointer_to_raw_data = source_offset;
    source_section.characteristics = IMAGE_SCN_CNT_INITIALIZED_DATA | IMAGE_SCN_ALIGN_4BYTES | IMAGE_SCN_MEM_READ;

    CoffSymbol meta_symbol;
    memset(&meta_symbol, 0, sizeof(meta_symbol));
    memcpy(meta_symbol.name, ".abmeta", 7);
    meta_symbol.section_number = 1;
    meta_symbol.storage_class = IMAGE_SYM_CLASS_STATIC;
    meta_symbol.number_of_aux_symbols = 1;

    CoffSectionAux meta_aux;
    memset(&meta_aux, 0, sizeof(meta_aux));
    meta_aux.length = (uint32_t)meta.count;

    CoffSymbol const_symbol;
    memset(&const_symbol, 0, sizeof(const_symbol));
    memcpy(const_symbol.name, ".abconst", 8);
    const_symbol.section_number = 2;
    const_symbol.storage_class = IMAGE_SYM_CLASS_STATIC;
    const_symbol.number_of_aux_symbols = 1;

    CoffSectionAux const_aux;
    memset(&const_aux, 0, sizeof(const_aux));
    const_aux.length = (uint32_t)constants.count;

    CoffSymbol exported_symbol;
    memset(&exported_symbol, 0, sizeof(exported_symbol));
    memcpy(exported_symbol.name, "abenmeta", 8);
    exported_symbol.section_number = 1;
    exported_symbol.storage_class = IMAGE_SYM_CLASS_EXTERNAL;

    CoffSymbol source_symbol;
    memset(&source_symbol, 0, sizeof(source_symbol));
    memcpy(source_symbol.name, ".absrc", 6);
    source_symbol.section_number = 3;
    source_symbol.storage_class = IMAGE_SYM_CLASS_STATIC;
    source_symbol.number_of_aux_symbols = 1;

    CoffSectionAux source_aux;
    memset(&source_aux, 0, sizeof(source_aux));
    source_aux.length = (uint32_t)source_data.count;

    CoffSymbol entry_path_symbol;
    memset(&entry_path_symbol, 0, sizeof(entry_path_symbol));
    memcpy(entry_path_symbol.name, "aben_epa", 8);
    entry_path_symbol.section_number = 3;
    entry_path_symbol.value = (uint32_t)sizeof(AbenSourceHeader);
    entry_path_symbol.storage_class = IMAGE_SYM_CLASS_EXTERNAL;

    CoffSymbol entry_source_symbol;
    memset(&entry_source_symbol, 0, sizeof(entry_source_symbol));
    memcpy(entry_source_symbol.name, "aben_eso", 8);
    entry_source_symbol.section_number = 3;
    entry_source_symbol.value = (uint32_t)(sizeof(AbenSourceHeader) + strlen(source != NULL && source->path != NULL ? source->path : ""));
    entry_source_symbol.storage_class = IMAGE_SYM_CLASS_EXTERNAL;

    CoffSymbol entry_length_symbol;
    memset(&entry_length_symbol, 0, sizeof(entry_length_symbol));
    memcpy(entry_length_symbol.name, "aben_eln", 8);
    entry_length_symbol.section_number = 3;
    entry_length_symbol.value = 0;
    entry_length_symbol.storage_class = IMAGE_SYM_CLASS_EXTERNAL;

    file = fopen(output_path, "wb");
    if (file == NULL) {
        diagnostic->message = "failed to create generated COFF object";
        diagnostic->line = 1;
        diagnostic->column = 1;
        goto fail;
    }

    {
        uint32_t meta_padding = const_offset - (meta_offset + (uint32_t)meta.count);
        uint32_t const_padding = source_offset - (const_offset + (uint32_t)constants.count);
        uint32_t source_padding = symtab_offset - (source_offset + (uint32_t)source_data.count);
        unsigned char zero_pad[4] = {0, 0, 0, 0};
        uint32_t string_table_size = 4;
        bool ok =
            fwrite(&file_header, sizeof(file_header), 1, file) == 1 &&
            fwrite(&meta_section, sizeof(meta_section), 1, file) == 1 &&
            fwrite(&const_section, sizeof(const_section), 1, file) == 1 &&
            fwrite(&source_section, sizeof(source_section), 1, file) == 1 &&
            (meta_offset == (uint32_t)ftell(file) || fwrite(zero_pad, 1, meta_offset - (uint32_t)ftell(file), file) == meta_offset - (uint32_t)ftell(file)) &&
            fwrite(meta.items, 1, meta.count, file) == meta.count &&
            (meta_padding == 0 || fwrite(zero_pad, 1, meta_padding, file) == meta_padding) &&
            fwrite(constants.items, 1, constants.count, file) == constants.count &&
            (const_padding == 0 || fwrite(zero_pad, 1, const_padding, file) == const_padding) &&
            fwrite(source_data.items, 1, source_data.count, file) == source_data.count &&
            (source_padding == 0 || fwrite(zero_pad, 1, source_padding, file) == source_padding) &&
            fwrite(&meta_symbol, sizeof(meta_symbol), 1, file) == 1 &&
            fwrite(&meta_aux, sizeof(meta_aux), 1, file) == 1 &&
            fwrite(&const_symbol, sizeof(const_symbol), 1, file) == 1 &&
            fwrite(&const_aux, sizeof(const_aux), 1, file) == 1 &&
            fwrite(&exported_symbol, sizeof(exported_symbol), 1, file) == 1 &&
            fwrite(&source_symbol, sizeof(source_symbol), 1, file) == 1 &&
            fwrite(&source_aux, sizeof(source_aux), 1, file) == 1 &&
            fwrite(&entry_path_symbol, sizeof(entry_path_symbol), 1, file) == 1 &&
            fwrite(&entry_source_symbol, sizeof(entry_source_symbol), 1, file) == 1 &&
            fwrite(&entry_length_symbol, sizeof(entry_length_symbol), 1, file) == 1 &&
            fwrite(&string_table_size, sizeof(string_table_size), 1, file) == 1;
        fclose(file);
        file = NULL;
        if (!ok) {
            diagnostic->message = "failed while writing generated COFF object";
            diagnostic->line = 1;
            diagnostic->column = 1;
            goto fail;
        }
    }

    free(meta.items);
    free(constants.items);
    free(source_data.items);
    return true;

fail:
    if (file != NULL) {
        fclose(file);
    }
    free(meta.items);
    free(constants.items);
    free(source_data.items);
    return false;
}
