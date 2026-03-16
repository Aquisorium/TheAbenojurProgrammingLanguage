#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "compiler_internal.h"

#include <stdlib.h>
#include <string.h>

static bool fold_expr_constants(Expr *expr) {
    if (expr == NULL) {
        return false;
    }

    bool changed = false;
    switch (expr->kind) {
        case EXPR_ASSIGN:
            return fold_expr_constants(expr->as.assign.value);
        case EXPR_UNARY:
            changed = fold_expr_constants(expr->as.unary.right);
            if (expr->as.unary.right != NULL && expr->as.unary.right->kind == EXPR_LITERAL) {
                Expr *right = expr->as.unary.right;
                if (expr->as.unary.op.type == TOKEN_MINUS && right->as.literal.kind == LITERAL_NUMBER) {
                    expr->kind = EXPR_LITERAL;
                    expr->as.literal.kind = LITERAL_NUMBER;
                    expr->as.literal.number = -right->as.literal.number;
                    expr->as.literal.string = NULL;
                    changed = true;
                } else if (expr->as.unary.op.type == TOKEN_BANG) {
                    bool value = false;
                    if (right->as.literal.kind == LITERAL_BOOL) {
                        value = !right->as.literal.boolean;
                    } else if (right->as.literal.kind == LITERAL_NUMBER) {
                        value = right->as.literal.number == 0;
                    } else {
                        return changed;
                    }
                    expr->kind = EXPR_LITERAL;
                    expr->as.literal.kind = LITERAL_BOOL;
                    expr->as.literal.boolean = value;
                    expr->as.literal.string = NULL;
                    changed = true;
                }
            }
            return changed;
        case EXPR_BINARY: {
            changed = fold_expr_constants(expr->as.binary.left) || changed;
            changed = fold_expr_constants(expr->as.binary.right) || changed;
            Expr *left = expr->as.binary.left;
            Expr *right = expr->as.binary.right;
            if (left == NULL || right == NULL || left->kind != EXPR_LITERAL || right->kind != EXPR_LITERAL) {
                return changed;
            }

            TokenType op = expr->as.binary.op.type;
            if (left->as.literal.kind == LITERAL_NUMBER && right->as.literal.kind == LITERAL_NUMBER) {
                int64_t l = left->as.literal.number;
                int64_t r = right->as.literal.number;
                expr->kind = EXPR_LITERAL;
                expr->as.literal.string = NULL;
                switch (op) {
                    case TOKEN_PLUS:
                        expr->as.literal.kind = LITERAL_NUMBER;
                        expr->as.literal.number = l + r;
                        return true;
                    case TOKEN_MINUS:
                        expr->as.literal.kind = LITERAL_NUMBER;
                        expr->as.literal.number = l - r;
                        return true;
                    case TOKEN_STAR:
                        expr->as.literal.kind = LITERAL_NUMBER;
                        expr->as.literal.number = l * r;
                        return true;
                    case TOKEN_SLASH:
                        if (r == 0) {
                            return changed;
                        }
                        expr->as.literal.kind = LITERAL_NUMBER;
                        expr->as.literal.number = l / r;
                        return true;
                    case TOKEN_PERCENT:
                        if (r == 0) {
                            return changed;
                        }
                        expr->as.literal.kind = LITERAL_NUMBER;
                        expr->as.literal.number = l % r;
                        return true;
                    case TOKEN_GREATER:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l > r;
                        return true;
                    case TOKEN_GREATER_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l >= r;
                        return true;
                    case TOKEN_LESS:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l < r;
                        return true;
                    case TOKEN_LESS_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l <= r;
                        return true;
                    case TOKEN_EQUAL_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l == r;
                        return true;
                    case TOKEN_BANG_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l != r;
                        return true;
                    default:
                        break;
                }
                return changed;
            }

            if (left->as.literal.kind == LITERAL_BOOL && right->as.literal.kind == LITERAL_BOOL) {
                bool l = left->as.literal.boolean;
                bool r = right->as.literal.boolean;
                expr->kind = EXPR_LITERAL;
                expr->as.literal.string = NULL;
                switch (op) {
                    case TOKEN_AND:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l && r;
                        return true;
                    case TOKEN_OR:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l || r;
                        return true;
                    case TOKEN_EQUAL_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l == r;
                        return true;
                    case TOKEN_BANG_EQUAL:
                        expr->as.literal.kind = LITERAL_BOOL;
                        expr->as.literal.boolean = l != r;
                        return true;
                    default:
                        return changed;
                }
            }

            if (left->as.literal.kind == LITERAL_STRING && right->as.literal.kind == LITERAL_STRING) {
                if (op == TOKEN_EQUAL_EQUAL || op == TOKEN_BANG_EQUAL) {
                    int equal = strcmp(left->as.literal.string, right->as.literal.string) == 0;
                    expr->kind = EXPR_LITERAL;
                    expr->as.literal.kind = LITERAL_BOOL;
                    expr->as.literal.boolean = op == TOKEN_EQUAL_EQUAL ? equal : !equal;
                    expr->as.literal.string = NULL;
                    return true;
                }
                if (op == TOKEN_PLUS) {
                    size_t left_length = strlen(left->as.literal.string);
                    size_t right_length = strlen(right->as.literal.string);
                    char *joined = (char *)malloc(left_length + right_length + 1);
                    if (joined == NULL) {
                        return changed;
                    }
                    memcpy(joined, left->as.literal.string, left_length);
                    memcpy(joined + left_length, right->as.literal.string, right_length + 1);
                    expr->kind = EXPR_LITERAL;
                    expr->as.literal.kind = LITERAL_STRING;
                    expr->as.literal.string = joined;
                    return true;
                }
            }
            return changed;
        }
        case EXPR_GROUPING:
            changed = fold_expr_constants(expr->as.grouping.expression);
            if (expr->as.grouping.expression != NULL && expr->as.grouping.expression->kind == EXPR_LITERAL) {
                Expr *inner = expr->as.grouping.expression;
                expr->kind = EXPR_LITERAL;
                expr->as.literal = inner->as.literal;
                return true;
            }
            return changed;
        case EXPR_CALL:
            changed = fold_expr_constants(expr->as.call.callee) || changed;
            for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
                changed = fold_expr_constants(expr->as.call.arguments.items[index]) || changed;
            }
            return changed;
        case EXPR_LAUNCH:
            return fold_expr_constants(expr->as.launch.call);
        case EXPR_ARRAY:
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                changed = fold_expr_constants(expr->as.array.elements.items[index]) || changed;
            }
            return changed;
        case EXPR_INDEX:
            changed = fold_expr_constants(expr->as.index.target) || changed;
            changed = fold_expr_constants(expr->as.index.index) || changed;
            return changed;
        case EXPR_FIELD:
            return fold_expr_constants(expr->as.field.target);
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                changed = fold_expr_constants(expr->as.record_init.fields.items[index].value) || changed;
            }
            return changed;
        case EXPR_LITERAL:
        case EXPR_VARIABLE:
            return false;
    }
    return false;
}

static bool fold_stmt_constants(Stmt *stmt) {
    if (stmt == NULL) {
        return false;
    }
    bool changed = false;
    switch (stmt->kind) {
        case STMT_EXPR:
            return fold_expr_constants(stmt->as.expr.expression);
        case STMT_HOLD:
            return fold_expr_constants(stmt->as.hold.initializer);
        case STMT_CHANGE:
            return fold_expr_constants(stmt->as.change.target) || fold_expr_constants(stmt->as.change.value);
        case STMT_SHOW:
            return fold_expr_constants(stmt->as.show.expression);
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED:
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                changed = fold_stmt_constants(stmt->as.block.statements.items[index]) || changed;
            }
            return changed;
        case STMT_IF:
            changed = fold_expr_constants(stmt->as.if_stmt.condition) || changed;
            changed = fold_stmt_constants(stmt->as.if_stmt.then_branch) || changed;
            changed = fold_stmt_constants(stmt->as.if_stmt.else_branch) || changed;
            return changed;
        case STMT_WHILE:
            return fold_expr_constants(stmt->as.while_stmt.condition) || fold_stmt_constants(stmt->as.while_stmt.body);
        case STMT_REPEAT:
            return fold_expr_constants(stmt->as.repeat_stmt.count) || fold_stmt_constants(stmt->as.repeat_stmt.body);
        case STMT_TASK:
            return fold_stmt_constants(stmt->as.task.body);
        case STMT_GIVE:
            return fold_expr_constants(stmt->as.give.value);
        case STMT_MEANWHILE:
            return fold_expr_constants(stmt->as.meanwhile_stmt.call);
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
        case STMT_RECORD:
        case STMT_CHOICE:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return false;
    }
    return false;
}

void optimize_program_constants(Program *program) {
    if (program == NULL) {
        return;
    }
    for (size_t index = 0; index < program->statements.count; ++index) {
        fold_stmt_constants(program->statements.items[index]);
    }
}
