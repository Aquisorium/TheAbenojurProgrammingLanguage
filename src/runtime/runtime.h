#ifndef ABENOJUR_RUNTIME_H
#define ABENOJUR_RUNTIME_H

#include "ast.h"

typedef enum {
    VALUE_NOTHING,
    VALUE_NUMBER,
    VALUE_BOOL,
    VALUE_STRING,
    VALUE_ARRAY,
    VALUE_FUNCTION,
    VALUE_CHOICE_TYPE,
    VALUE_RECORD_TYPE,
    VALUE_RECORD_INSTANCE
} ValueKind;

typedef struct Value Value;
typedef struct RuntimeArray RuntimeArray;
typedef struct Environment Environment;
typedef struct Function Function;
typedef struct ChoiceType ChoiceType;
typedef struct RecordType RecordType;
typedef struct RecordInstance RecordInstance;

struct RuntimeArray {
    Value *items;
    size_t count;
};

struct Function {
    char *name;
    size_t parameter_count;
    Token *parameters;
    Stmt *body;
    Environment *closure;
    bool is_extern;
    Stmt *extern_stmt;
};

struct ChoiceType {
    char *name;
    char **variant_names;
    int64_t *variant_values;
    size_t variant_count;
};

struct RecordType {
    char *name;
    char **field_names;
    size_t field_count;
};

struct RecordInstance {
    RecordType *type;
    Value *fields;
};

struct Value {
    ValueKind kind;
    union {
        int64_t number;
        bool boolean;
        char *string;
        RuntimeArray array;
        Function *function;
        ChoiceType *choice_type;
        RecordType *record_type;
        RecordInstance *record_instance;
    } as;
};

bool interpret_program(const Program *program, Diagnostic *diagnostic);
void runtime_set_process_args(int64_t argc, char **argv);
bool interpret_exported_task(const Program *program,
                             size_t export_index,
                             const int64_t *arguments,
                             size_t argument_count,
                             int64_t *out_result,
                             Diagnostic *diagnostic);
void free_runtime_value(Value value);
void print_value(Value value);

#endif
