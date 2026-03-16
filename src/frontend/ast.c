#include "ast.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static bool grow_array(void **items, size_t item_size, size_t *capacity, size_t needed) {
    if (*capacity >= needed) {
        return true;
    }

    size_t next_capacity = *capacity == 0 ? 8 : *capacity * 2;
    while (next_capacity < needed) {
        next_capacity *= 2;
    }

    void *next = realloc(*items, next_capacity * item_size);
    if (next == NULL) {
        return false;
    }

    *items = next;
    *capacity = next_capacity;
    return true;
}

bool expr_list_push(ExprList *list, Expr *expr) {
    if (!grow_array((void **)&list->items, sizeof(Expr *), &list->capacity, list->count + 1)) {
        return false;
    }

    list->items[list->count++] = expr;
    return true;
}

bool field_init_list_push(FieldInitList *list, FieldInit field) {
    if (!grow_array((void **)&list->items, sizeof(FieldInit), &list->capacity, list->count + 1)) {
        return false;
    }
    list->items[list->count++] = field;
    return true;
}

bool stmt_list_push(StmtList *list, Stmt *stmt) {
    if (!grow_array((void **)&list->items, sizeof(Stmt *), &list->capacity, list->count + 1)) {
        return false;
    }

    list->items[list->count++] = stmt;
    return true;
}

static void free_expr(Expr *expr);
static void free_stmt(Stmt *stmt);

static void free_expr_list(ExprList *list) {
    for (size_t index = 0; index < list->count; ++index) {
        free_expr(list->items[index]);
    }
    free(list->items);
}

static void free_field_init_list(FieldInitList *list) {
    for (size_t index = 0; index < list->count; ++index) {
        free_expr(list->items[index].value);
    }
    free(list->items);
}

static void free_stmt_list(StmtList *list) {
    for (size_t index = 0; index < list->count; ++index) {
        free_stmt(list->items[index]);
    }
    free(list->items);
}

static void free_expr(Expr *expr) {
    if (expr == NULL) {
        return;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
            if (expr->as.literal.kind == LITERAL_STRING) {
                free(expr->as.literal.string);
            }
            break;
        case EXPR_ASSIGN:
            free_expr(expr->as.assign.value);
            break;
        case EXPR_UNARY:
            free_expr(expr->as.unary.right);
            break;
        case EXPR_BINARY:
            free_expr(expr->as.binary.left);
            free_expr(expr->as.binary.right);
            break;
        case EXPR_GROUPING:
            free_expr(expr->as.grouping.expression);
            break;
        case EXPR_CALL:
            free_expr(expr->as.call.callee);
            free_expr_list(&expr->as.call.arguments);
            break;
        case EXPR_LAUNCH:
            free_expr(expr->as.launch.call);
            break;
        case EXPR_ARRAY:
            free_expr_list(&expr->as.array.elements);
            break;
        case EXPR_INDEX:
            free_expr(expr->as.index.target);
            free_expr(expr->as.index.index);
            break;
        case EXPR_FIELD:
            free_expr(expr->as.field.target);
            break;
        case EXPR_RECORD_INIT:
            free_field_init_list(&expr->as.record_init.fields);
            break;
        case EXPR_VARIABLE:
            break;
    }

    free(expr);
}

static void free_stmt(Stmt *stmt) {
    if (stmt == NULL) {
        return;
    }

    switch (stmt->kind) {
        case STMT_EXPR:
            free_expr(stmt->as.expr.expression);
            break;
        case STMT_IMPORT:
            free(stmt->as.import_stmt.path);
            break;
        case STMT_EXTERN_LIBRARY:
            free(stmt->as.extern_library.path);
            break;
        case STMT_EXTERN_TASK:
            free(stmt->as.extern_task.parameters);
            free(stmt->as.extern_task.parameter_modes);
            free(stmt->as.extern_task.parameter_types);
            free(stmt->as.extern_task.library_path);
            free(stmt->as.extern_task.symbol_name);
            break;
        case STMT_RECORD:
            free(stmt->as.record_stmt.fields);
            break;
        case STMT_CHOICE:
            free(stmt->as.choice_stmt.variants);
            break;
        case STMT_HOLD:
            free_expr(stmt->as.hold.initializer);
            break;
        case STMT_CHANGE:
            free_expr(stmt->as.change.target);
            free_expr(stmt->as.change.value);
            break;
        case STMT_SHOW:
            free_expr(stmt->as.show.expression);
            break;
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            free_stmt_list(&stmt->as.block.statements);
            break;
        case STMT_IF:
            free_expr(stmt->as.if_stmt.condition);
            free_stmt(stmt->as.if_stmt.then_branch);
            free_stmt(stmt->as.if_stmt.else_branch);
            break;
        case STMT_WHILE:
            free_expr(stmt->as.while_stmt.condition);
            free_stmt(stmt->as.while_stmt.body);
            break;
        case STMT_REPEAT:
            free_expr(stmt->as.repeat_stmt.count);
            free_stmt(stmt->as.repeat_stmt.body);
            break;
        case STMT_TASK:
            free(stmt->as.task.parameters);
            free(stmt->as.task.parameter_modes);
            free(stmt->as.task.ffi_parameter_types);
            free_stmt(stmt->as.task.body);
            break;
        case STMT_GIVE:
            free_expr(stmt->as.give.value);
            break;
        case STMT_BREAK:
        case STMT_CONTINUE:
            break;
        case STMT_MEANWHILE:
            free_expr(stmt->as.meanwhile_stmt.call);
            break;
    }

    free(stmt);
}

void free_program(Program *program) {
    free_stmt_list(&program->statements);
    memset(program, 0, sizeof(*program));
}

static void print_indent(size_t depth) {
    for (size_t index = 0; index < depth; ++index) {
        printf("  ");
    }
}

static void print_expr(const Expr *expr, size_t depth);
static void print_stmt(const Stmt *stmt, size_t depth);

static void print_expr_list(const ExprList *list, size_t depth) {
    for (size_t index = 0; index < list->count; ++index) {
        print_expr(list->items[index], depth + 1);
    }
}

static void print_stmt_list(const StmtList *list, size_t depth) {
    for (size_t index = 0; index < list->count; ++index) {
        print_stmt(list->items[index], depth + 1);
    }
}

static void print_expr(const Expr *expr, size_t depth) {
    print_indent(depth);
    switch (expr->kind) {
        case EXPR_LITERAL:
            printf("literal ");
            switch (expr->as.literal.kind) {
                case LITERAL_NUMBER:
                    printf("%lld\n", (long long)expr->as.literal.number);
                    break;
                case LITERAL_STRING:
                    printf("\"%s\"\n", expr->as.literal.string);
                    break;
                case LITERAL_BOOL:
                    printf("%s\n", expr->as.literal.boolean ? "yes" : "no");
                    break;
                case LITERAL_NOTHING:
                    printf("nothing\n");
                    break;
            }
            break;
        case EXPR_VARIABLE:
            printf("variable %.*s\n", (int)expr->as.variable.name.length, expr->as.variable.name.start);
            break;
        case EXPR_ASSIGN:
            printf("assign %.*s\n", (int)expr->as.assign.name.length, expr->as.assign.name.start);
            print_expr(expr->as.assign.value, depth + 1);
            break;
        case EXPR_UNARY:
            printf("unary %s\n", token_type_name(expr->as.unary.op.type));
            print_expr(expr->as.unary.right, depth + 1);
            break;
        case EXPR_BINARY:
            printf("binary %s\n", token_type_name(expr->as.binary.op.type));
            print_expr(expr->as.binary.left, depth + 1);
            print_expr(expr->as.binary.right, depth + 1);
            break;
        case EXPR_GROUPING:
            printf("grouping\n");
            print_expr(expr->as.grouping.expression, depth + 1);
            break;
        case EXPR_CALL:
            printf("call\n");
            print_expr(expr->as.call.callee, depth + 1);
            print_expr_list(&expr->as.call.arguments, depth + 1);
            break;
        case EXPR_LAUNCH:
            printf("launch\n");
            print_expr(expr->as.launch.call, depth + 1);
            break;
        case EXPR_ARRAY:
            printf("array\n");
            print_expr_list(&expr->as.array.elements, depth + 1);
            break;
        case EXPR_INDEX:
            printf("index\n");
            print_expr(expr->as.index.target, depth + 1);
            print_expr(expr->as.index.index, depth + 1);
            break;
        case EXPR_FIELD:
            printf("field %.*s\n", (int)expr->as.field.name.length, expr->as.field.name.start);
            print_expr(expr->as.field.target, depth + 1);
            break;
        case EXPR_RECORD_INIT:
            printf("record %.*s\n", (int)expr->as.record_init.name.length, expr->as.record_init.name.start);
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                print_indent(depth + 1);
                printf("field %.*s\n", (int)expr->as.record_init.fields.items[index].name.length, expr->as.record_init.fields.items[index].name.start);
                print_expr(expr->as.record_init.fields.items[index].value, depth + 2);
            }
            break;
    }
}

static void print_stmt(const Stmt *stmt, size_t depth) {
    print_indent(depth);
    switch (stmt->kind) {
        case STMT_EXPR:
            printf("expr\n");
            print_expr(stmt->as.expr.expression, depth + 1);
            break;
        case STMT_IMPORT:
            printf("import \"%s\"\n", stmt->as.import_stmt.path);
            break;
        case STMT_EXTERN_LIBRARY:
            printf("extern library %.*s from \"%s\"\n",
                   (int)stmt->as.extern_library.name.length,
                   stmt->as.extern_library.name.start,
                   stmt->as.extern_library.path);
            break;
        case STMT_EXTERN_TASK:
            printf("extern task %.*s from ",
                   (int)stmt->as.extern_task.name.length,
                   stmt->as.extern_task.name.start);
            if (stmt->as.extern_task.library_path != NULL) {
                printf("\"%s\"", stmt->as.extern_task.library_path);
            } else {
                printf("%.*s", (int)stmt->as.extern_task.library_name.length, stmt->as.extern_task.library_name.start);
            }
            printf(" bind \"%s\"\n", stmt->as.extern_task.symbol_name);
            break;
        case STMT_RECORD:
            printf("record %.*s\n", (int)stmt->as.record_stmt.name.length, stmt->as.record_stmt.name.start);
            for (size_t index = 0; index < stmt->as.record_stmt.field_count; ++index) {
                print_indent(depth + 1);
                printf("field %.*s\n", (int)stmt->as.record_stmt.fields[index].length, stmt->as.record_stmt.fields[index].start);
            }
            break;
        case STMT_CHOICE:
            printf("choice %.*s\n", (int)stmt->as.choice_stmt.name.length, stmt->as.choice_stmt.name.start);
            for (size_t index = 0; index < stmt->as.choice_stmt.variant_count; ++index) {
                print_indent(depth + 1);
                printf("variant %.*s = %lld\n",
                       (int)stmt->as.choice_stmt.variants[index].name.length,
                       stmt->as.choice_stmt.variants[index].name.start,
                       (long long)stmt->as.choice_stmt.variants[index].value);
            }
            break;
        case STMT_HOLD:
            printf(stmt->as.hold.is_locked ? "hold locked %.*s\n" : "hold %.*s\n",
                   (int)stmt->as.hold.name.length,
                   stmt->as.hold.name.start);
            print_expr(stmt->as.hold.initializer, depth + 1);
            break;
        case STMT_CHANGE:
            printf("change\n");
            print_expr(stmt->as.change.target, depth + 1);
            print_expr(stmt->as.change.value, depth + 1);
            break;
        case STMT_SHOW:
            printf("%s\n", stmt->as.show.newline ? "show" : "showsl");
            print_expr(stmt->as.show.expression, depth + 1);
            break;
        case STMT_BLOCK:
            printf("block\n");
            print_stmt_list(&stmt->as.block.statements, depth);
            break;
        case STMT_IF:
            printf("if\n");
            print_expr(stmt->as.if_stmt.condition, depth + 1);
            print_stmt(stmt->as.if_stmt.then_branch, depth + 1);
            if (stmt->as.if_stmt.else_branch != NULL) {
                print_stmt(stmt->as.if_stmt.else_branch, depth + 1);
            }
            break;
        case STMT_WHILE:
            printf("while\n");
            print_expr(stmt->as.while_stmt.condition, depth + 1);
            print_stmt(stmt->as.while_stmt.body, depth + 1);
            break;
        case STMT_REPEAT:
            printf("repeat\n");
            print_expr(stmt->as.repeat_stmt.count, depth + 1);
            print_stmt(stmt->as.repeat_stmt.body, depth + 1);
            break;
        case STMT_TASK:
            printf("%stask %.*s\n",
                   stmt->as.task.is_shared ? "share " : "",
                   (int)stmt->as.task.name.length,
                   stmt->as.task.name.start);
            print_stmt(stmt->as.task.body, depth + 1);
            break;
        case STMT_GIVE:
            printf("give\n");
            if (stmt->as.give.value != NULL) {
                print_expr(stmt->as.give.value, depth + 1);
            }
            break;
        case STMT_BREAK:
            printf("break\n");
            break;
        case STMT_CONTINUE:
            printf("continue\n");
            break;
        case STMT_MEANWHILE:
            printf("meanwhile\n");
            print_expr(stmt->as.meanwhile_stmt.call, depth + 1);
            break;
        case STMT_SAFETYDISABLED:
            printf("safetydisabled\n");
            print_stmt_list(&stmt->as.block.statements, depth);
            break;
    }
}

void print_program_ast(const Program *program) {
    printf("program\n");
    print_stmt_list(&program->statements, 0);
}
