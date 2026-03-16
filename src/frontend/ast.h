#ifndef ABENOJUR_AST_H
#define ABENOJUR_AST_H

#include "lexer.h"

typedef enum {
    EXPR_LITERAL,
    EXPR_VARIABLE,
    EXPR_ASSIGN,
    EXPR_UNARY,
    EXPR_BINARY,
    EXPR_GROUPING,
    EXPR_CALL,
    EXPR_LAUNCH,
    EXPR_ARRAY,
    EXPR_INDEX,
    EXPR_FIELD,
    EXPR_RECORD_INIT
} ExprKind;

typedef enum {
    LITERAL_NUMBER,
    LITERAL_STRING,
    LITERAL_BOOL,
    LITERAL_NOTHING
} LiteralKind;

typedef struct Expr Expr;
typedef struct Stmt Stmt;

typedef enum {
    FFI_TYPE_NUMBER,
    FFI_TYPE_PTR,
    FFI_TYPE_CSTRING,
    FFI_TYPE_BOOL,
    FFI_TYPE_VOID
} FfiType;

typedef enum {
    PARAM_MODE_BORROW = 0,
    PARAM_MODE_OWNER = 1
} ParamMode;

typedef struct {
    Token name;
    char *path;
} ExternLibraryDecl;

typedef struct {
    Token name;
    Expr *value;
} FieldInit;

typedef struct {
    Expr **items;
    size_t count;
    size_t capacity;
} ExprList;

typedef struct {
    FieldInit *items;
    size_t count;
    size_t capacity;
} FieldInitList;

typedef struct {
    Token name;
    int64_t value;
} ChoiceVariant;

typedef struct {
    Stmt **items;
    size_t count;
    size_t capacity;
} StmtList;

struct Expr {
    ExprKind kind;
    Token token;
    int inferred_type;
    int aux_index;
    union {
        struct {
            LiteralKind kind;
            int64_t number;
            bool boolean;
            char *string;
        } literal;
        struct {
            Token name;
        } variable;
        struct {
            Token name;
            Expr *value;
        } assign;
        struct {
            Token op;
            Expr *right;
        } unary;
        struct {
            Expr *left;
            Token op;
            Expr *right;
        } binary;
        struct {
            Expr *expression;
        } grouping;
        struct {
            Expr *callee;
            Token paren;
            ExprList arguments;
        } call;
        struct {
            Expr *call;
        } launch;
        struct {
            ExprList elements;
        } array;
        struct {
            Expr *target;
            Expr *index;
            Token bracket;
        } index;
        struct {
            Expr *target;
            Token name;
        } field;
        struct {
            Token name;
            FieldInitList fields;
        } record_init;
    } as;
};

typedef enum {
    STMT_EXPR,
    STMT_IMPORT,
    STMT_EXTERN_LIBRARY,
    STMT_EXTERN_TASK,
    STMT_RECORD,
    STMT_CHOICE,
    STMT_HOLD,
    STMT_CHANGE,
    STMT_SHOW,
    STMT_BLOCK,
    STMT_IF,
    STMT_WHILE,
    STMT_REPEAT,
    STMT_TASK,
    STMT_GIVE,
    STMT_BREAK,
    STMT_CONTINUE,
    STMT_MEANWHILE,
    STMT_SAFETYDISABLED
} StmtKind;

struct Stmt {
    StmtKind kind;
    Token token;
    union {
        struct {
            Expr *expression;
        } expr;
        struct {
            char *path;
        } import_stmt;
        struct {
            Token name;
            char *path;
        } extern_library;
        struct {
            Token name;
            Token *parameters;
            ParamMode *parameter_modes;
            FfiType *parameter_types;
            size_t parameter_count;
            bool returns_owner;
            FfiType return_type;
            char *library_path;
            Token library_name;
            char *symbol_name;
        } extern_task;
        struct {
            Token name;
            Token *fields;
            size_t field_count;
        } record_stmt;
        struct {
            Token name;
            ChoiceVariant *variants;
            size_t variant_count;
        } choice_stmt;
        struct {
            Token name;
            Expr *initializer;
            bool is_locked;
        } hold;
        struct {
            Expr *target;
            Expr *value;
        } change;
        struct {
            Expr *expression;
            bool newline;
        } show;
        struct {
            StmtList statements;
        } block;
        struct {
            Expr *condition;
            Stmt *then_branch;
            Stmt *else_branch;
        } if_stmt;
        struct {
            Expr *condition;
            Stmt *body;
        } while_stmt;
        struct {
            Expr *count;
            Stmt *body;
        } repeat_stmt;
        struct {
            Token name;
            Token *parameters;
            ParamMode *parameter_modes;
            FfiType *ffi_parameter_types;
            size_t parameter_count;
            bool returns_owner;
            bool is_shared;
            FfiType ffi_return_type;
            Stmt *body;
        } task;
        struct {
            Expr *value;
        } give;
        struct {
            Expr *call;
        } meanwhile_stmt;
    } as;
};

typedef struct {
    StmtList statements;
} Program;

bool expr_list_push(ExprList *list, Expr *expr);
bool field_init_list_push(FieldInitList *list, FieldInit field);
bool stmt_list_push(StmtList *list, Stmt *stmt);
void free_program(Program *program);
void print_program_ast(const Program *program);

#endif
