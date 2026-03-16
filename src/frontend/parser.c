#include "parser.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    const TokenList *tokens;
    size_t current;
    Diagnostic *diagnostic;
} Parser;

static Expr *parse_expression(Parser *parser);
static Stmt *parse_declaration(Parser *parser);
static bool match_token(Parser *parser, TokenType type);

static bool token_equals_text(Token token, const char *text) {
    size_t length = strlen(text);
    return token.length == length && strncmp(token.start, text, length) == 0;
}

static bool parse_ffi_type_name(Token token, FfiType *out_type) {
    if (token_equals_text(token, "number") || token_equals_text(token, "i32") ||
        token_equals_text(token, "u32") || token_equals_text(token, "usize")) {
        *out_type = FFI_TYPE_NUMBER;
        return true;
    }
    if (token_equals_text(token, "ptr")) {
        *out_type = FFI_TYPE_PTR;
        return true;
    }
    if (token_equals_text(token, "cstring")) {
        *out_type = FFI_TYPE_CSTRING;
        return true;
    }
    if (token_equals_text(token, "bool")) {
        *out_type = FFI_TYPE_BOOL;
        return true;
    }
    if (token_equals_text(token, "void")) {
        *out_type = FFI_TYPE_VOID;
        return true;
    }
    return false;
}

static ParamMode parse_parameter_mode(Parser *parser) {
    if (match_token(parser, TOKEN_OWNER_KW)) {
        return PARAM_MODE_OWNER;
    }
    if (match_token(parser, TOKEN_BORROW_KW)) {
        return PARAM_MODE_BORROW;
    }
    return PARAM_MODE_BORROW;
}

static void set_error(Parser *parser, const Token *token, const char *message) {
    parser->diagnostic->message = message;
    parser->diagnostic->line = token->line;
    parser->diagnostic->column = token->column;
}

static bool same_type(const Parser *parser, TokenType type) {
    return parser->tokens->items[parser->current].type == type;
}

static const Token *peek_token(const Parser *parser) {
    return &parser->tokens->items[parser->current];
}

static const Token *previous_token(const Parser *parser) {
    return &parser->tokens->items[parser->current - 1];
}

static const Token *advance_token(Parser *parser) {
    if (!same_type(parser, TOKEN_EOF)) {
        parser->current += 1;
    }
    return previous_token(parser);
}

static bool match_token(Parser *parser, TokenType type) {
    if (!same_type(parser, type)) {
        return false;
    }
    advance_token(parser);
    return true;
}

static bool consume_token(Parser *parser, TokenType type, const char *message, Token *out) {
    if (!same_type(parser, type)) {
        set_error(parser, peek_token(parser), message);
        return false;
    }

    *out = *advance_token(parser);
    return true;
}

static Expr *new_expr(ExprKind kind, Token token) {
    Expr *expr = (Expr *)calloc(1, sizeof(Expr));
    if (expr == NULL) {
        return NULL;
    }
    expr->kind = kind;
    expr->token = token;
    return expr;
}

static Stmt *new_stmt(StmtKind kind, Token token) {
    Stmt *stmt = (Stmt *)calloc(1, sizeof(Stmt));
    if (stmt == NULL) {
        return NULL;
    }
    stmt->kind = kind;
    stmt->token = token;
    return stmt;
}

static char *copy_token_text(Token token, size_t trim_left, size_t trim_right) {
    size_t length = token.length - trim_left - trim_right;
    const char *source = token.start + trim_left;
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }

    size_t write_index = 0;
    for (size_t read_index = 0; read_index < length; ++read_index) {
        char ch = source[read_index];
        if (ch == '\\' && read_index + 1 < length) {
            char next = source[++read_index];
            switch (next) {
                case 'n':
                    copy[write_index++] = '\n';
                    break;
                case 'r':
                    copy[write_index++] = '\r';
                    break;
                case 't':
                    copy[write_index++] = '\t';
                    break;
                case '\\':
                    copy[write_index++] = '\\';
                    break;
                case '"':
                    copy[write_index++] = '"';
                    break;
                default:
                    copy[write_index++] = next;
                    break;
            }
        } else {
            copy[write_index++] = ch;
        }
    }
    copy[write_index] = '\0';
    return copy;
}

static Expr *parse_change_target(Parser *parser) {
    Token name;
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected name after 'change'", &name)) {
        return NULL;
    }

    Expr *expr = new_expr(EXPR_VARIABLE, name);
    expr->as.variable.name = name;

    while (match_token(parser, TOKEN_DOT)) {
        Token field_name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected field name after '.'", &field_name)) {
            return NULL;
        }
        Expr *field = new_expr(EXPR_FIELD, field_name);
        field->as.field.target = expr;
        field->as.field.name = field_name;
        expr = field;
    }

    return expr;
}

static Stmt *parse_import(Parser *parser) {
    Token keyword = *previous_token(parser);
    Stmt *stmt = new_stmt(STMT_IMPORT, keyword);
    Token path_token;
    if (!consume_token(parser, TOKEN_STRING, "expected import path string", &path_token)) {
        return NULL;
    }
    stmt->as.import_stmt.path = copy_token_text(path_token, 1, 1);
    if (stmt->as.import_stmt.path == NULL) {
        set_error(parser, &path_token, "failed to allocate import path");
        return NULL;
    }
    Token end;
    if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after import", &end)) {
        return NULL;
    }
    return stmt;
}

static Stmt *parse_extern_library(Parser *parser, Token keyword) {
    Stmt *stmt = new_stmt(STMT_EXTERN_LIBRARY, keyword);
    Token library_keyword;
    Token from_keyword;
    Token path_token;
    if (!consume_token(parser, TOKEN_LIBRARY, "expected 'library' after 'extern'", &library_keyword) ||
        !consume_token(parser, TOKEN_IDENTIFIER, "expected extern library name", &stmt->as.extern_library.name) ||
        !consume_token(parser, TOKEN_FROM, "expected 'from' in extern library", &from_keyword) ||
        !consume_token(parser, TOKEN_STRING, "expected dll path string after 'from'", &path_token)) {
        return NULL;
    }
    stmt->as.extern_library.path = copy_token_text(path_token, 1, 1);
    if (stmt->as.extern_library.path == NULL) {
        set_error(parser, &path_token, "failed to allocate extern library path");
        return NULL;
    }
    Token end;
    if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after extern library", &end)) {
        return NULL;
    }
    ABEN_UNUSED(library_keyword);
    return stmt;
}

static Stmt *parse_extern_task(Parser *parser) {
    Token keyword = *previous_token(parser);
    Token task_keyword;
    if (!consume_token(parser, TOKEN_TASK, "expected 'task' after 'extern'", &task_keyword)) {
        return NULL;
    }

    Stmt *stmt = new_stmt(STMT_EXTERN_TASK, keyword);
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected extern task name", &stmt->as.extern_task.name)) {
        return NULL;
    }

    if (match_token(parser, TOKEN_TAKES)) {
        size_t count = 0;
        size_t capacity = 0;
        Token *parameters = NULL;
        ParamMode *parameter_modes = NULL;
        FfiType *parameter_types = NULL;

        do {
            Token type_name;
            Token name;
            ParamMode mode = parse_parameter_mode(parser);
            if (!consume_token(parser, TOKEN_IDENTIFIER, "expected ffi parameter type", &type_name)) {
                free(parameters);
                free(parameter_modes);
                free(parameter_types);
                return NULL;
            }
            FfiType ffi_type;
            if (!parse_ffi_type_name(type_name, &ffi_type)) {
                free(parameters);
                free(parameter_modes);
                free(parameter_types);
                set_error(parser, &type_name, "unknown ffi parameter type, expected number/ptr/cstring/bool/u32/i32/usize");
                return NULL;
            }
            if (!consume_token(parser, TOKEN_IDENTIFIER, "expected parameter name", &name)) {
                free(parameters);
                free(parameter_modes);
                free(parameter_types);
                return NULL;
            }
            if (capacity <= count) {
                size_t next_capacity = capacity == 0 ? 4 : capacity * 2;
                Token *next = (Token *)realloc(parameters, next_capacity * sizeof(Token));
                ParamMode *next_modes = (ParamMode *)realloc(parameter_modes, next_capacity * sizeof(ParamMode));
                FfiType *next_types = (FfiType *)realloc(parameter_types, next_capacity * sizeof(FfiType));
                if (next == NULL || next_modes == NULL || next_types == NULL) {
                    if (next != NULL) {
                        parameters = next;
                    }
                    if (next_modes != NULL) {
                        parameter_modes = next_modes;
                    }
                    if (next_types != NULL) {
                        parameter_types = next_types;
                    }
                    free(parameters);
                    free(parameter_modes);
                    free(parameter_types);
                    return NULL;
                }
                parameters = next;
                parameter_modes = next_modes;
                parameter_types = next_types;
                capacity = next_capacity;
            }
            parameters[count++] = name;
            parameter_modes[count - 1] = mode;
            parameter_types[count - 1] = ffi_type;
        } while (match_token(parser, TOKEN_COMMA));

        stmt->as.extern_task.parameters = parameters;
        stmt->as.extern_task.parameter_modes = parameter_modes;
        stmt->as.extern_task.parameter_types = parameter_types;
        stmt->as.extern_task.parameter_count = count;
    }

    stmt->as.extern_task.return_type = FFI_TYPE_NUMBER;
    if (same_type(parser, TOKEN_IDENTIFIER) && token_equals_text(*peek_token(parser), "returns")) {
        Token returns_keyword = *advance_token(parser);
        stmt->as.extern_task.returns_owner = match_token(parser, TOKEN_OWNER_KW);
        Token return_type_name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected ffi return type after 'returns'", &return_type_name)) {
            ABEN_UNUSED(returns_keyword);
            return NULL;
        }
        if (!parse_ffi_type_name(return_type_name, &stmt->as.extern_task.return_type)) {
            set_error(parser, &return_type_name, "unknown ffi return type, expected number/ptr/cstring/bool/void/u32/i32/usize");
            return NULL;
        }
    }

    Token from_keyword;
    Token bind_keyword;
    Token symbol_token;
    if (!consume_token(parser, TOKEN_FROM, "expected 'from' in extern task", &from_keyword)) {
        return NULL;
    }

    Token library_token;
    if (match_token(parser, TOKEN_STRING)) {
        library_token = *previous_token(parser);
        stmt->as.extern_task.library_path = copy_token_text(library_token, 1, 1);
        if (stmt->as.extern_task.library_path == NULL) {
            set_error(parser, &library_token, "failed to allocate extern task library path");
            return NULL;
        }
    } else if (!consume_token(parser, TOKEN_IDENTIFIER, "expected dll path string or extern library name after 'from'", &stmt->as.extern_task.library_name)) {
        return NULL;
    }

    if (!consume_token(parser, TOKEN_BIND, "expected 'bind' in extern task", &bind_keyword) ||
        !consume_token(parser, TOKEN_STRING, "expected symbol name string after 'bind'", &symbol_token)) {
        return NULL;
    }
    stmt->as.extern_task.symbol_name = copy_token_text(symbol_token, 1, 1);
    if (stmt->as.extern_task.symbol_name == NULL) {
        set_error(parser, &symbol_token, "failed to allocate extern task symbol");
        return NULL;
    }
    Token end;
    if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after extern task", &end)) {
        return NULL;
    }
    return stmt;
}

static Expr *parse_primary(Parser *parser) {
    if (match_token(parser, TOKEN_NUMBER)) {
        Expr *expr = new_expr(EXPR_LITERAL, *previous_token(parser));
        expr->as.literal.kind = LITERAL_NUMBER;
        expr->as.literal.number = previous_token(parser)->number;
        return expr;
    }

    if (match_token(parser, TOKEN_STRING)) {
        Token token = *previous_token(parser);
        Expr *expr = new_expr(EXPR_LITERAL, token);
        expr->as.literal.kind = LITERAL_STRING;
        expr->as.literal.string = copy_token_text(token, 1, 1);
        return expr;
    }

    if (match_token(parser, TOKEN_YES) || match_token(parser, TOKEN_NO)) {
        Expr *expr = new_expr(EXPR_LITERAL, *previous_token(parser));
        expr->as.literal.kind = LITERAL_BOOL;
        expr->as.literal.boolean = previous_token(parser)->type == TOKEN_YES;
        return expr;
    }

    if (match_token(parser, TOKEN_NOTHING)) {
        Expr *expr = new_expr(EXPR_LITERAL, *previous_token(parser));
        expr->as.literal.kind = LITERAL_NOTHING;
        return expr;
    }

    if (match_token(parser, TOKEN_MAKE)) {
        Token type_name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected record name after 'make'", &type_name)) {
            return NULL;
        }
        Token open;
        if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after record name", &open)) {
            return NULL;
        }

        Expr *expr = new_expr(EXPR_RECORD_INIT, type_name);
        expr->as.record_init.name = type_name;

        if (!same_type(parser, TOKEN_RIGHT_BRACE)) {
            do {
                FieldInit field;
                memset(&field, 0, sizeof(field));
                if (!consume_token(parser, TOKEN_IDENTIFIER, "expected field name in record", &field.name)) {
                    return NULL;
                }
                Token equals;
                if (!consume_token(parser, TOKEN_EQUAL, "expected '=' in record field", &equals)) {
                    return NULL;
                }
                field.value = parse_expression(parser);
                if (field.value == NULL) {
                    return NULL;
                }
                if (!field_init_list_push(&expr->as.record_init.fields, field)) {
                    return NULL;
                }
            } while (match_token(parser, TOKEN_COMMA));
        }

        Token close;
        if (!consume_token(parser, TOKEN_RIGHT_BRACE, "expected '}' after record fields", &close)) {
            return NULL;
        }
        return expr;
    }

    if (match_token(parser, TOKEN_IDENTIFIER)) {
        Expr *expr = new_expr(EXPR_VARIABLE, *previous_token(parser));
        expr->as.variable.name = *previous_token(parser);
        return expr;
    }

    if (match_token(parser, TOKEN_LEFT_PAREN)) {
        Token start = *previous_token(parser);
        Expr *inner = parse_expression(parser);
        if (inner == NULL) {
            return NULL;
        }

        Token close;
        if (!consume_token(parser, TOKEN_RIGHT_PAREN, "expected ')' after grouped expression", &close)) {
            return NULL;
        }

        Expr *expr = new_expr(EXPR_GROUPING, start);
        expr->as.grouping.expression = inner;
        return expr;
    }

    if (match_token(parser, TOKEN_LEFT_BRACKET)) {
        Token start = *previous_token(parser);
        Expr *expr = new_expr(EXPR_ARRAY, start);
        if (!same_type(parser, TOKEN_RIGHT_BRACKET)) {
            do {
                Expr *element = parse_expression(parser);
                if (element == NULL) {
                    return NULL;
                }
                if (!expr_list_push(&expr->as.array.elements, element)) {
                    return NULL;
                }
            } while (match_token(parser, TOKEN_COMMA));
        }

        Token close;
        if (!consume_token(parser, TOKEN_RIGHT_BRACKET, "expected ']' after array literal", &close)) {
            return NULL;
        }
        return expr;
    }

    set_error(parser, peek_token(parser), "expected expression");
    return NULL;
}

static Expr *parse_call(Parser *parser) {
    Expr *expr = parse_primary(parser);
    if (expr == NULL) {
        return NULL;
    }

    for (;;) {
        if (match_token(parser, TOKEN_LEFT_PAREN)) {
            Token paren = *previous_token(parser);
            Expr *call = new_expr(EXPR_CALL, paren);
            call->as.call.callee = expr;

            if (!same_type(parser, TOKEN_RIGHT_PAREN)) {
                do {
                    Expr *argument = parse_expression(parser);
                    if (argument == NULL) {
                        return NULL;
                    }
                    if (!expr_list_push(&call->as.call.arguments, argument)) {
                        return NULL;
                    }
                } while (match_token(parser, TOKEN_COMMA));
            }

            Token close;
            if (!consume_token(parser, TOKEN_RIGHT_PAREN, "expected ')' after call arguments", &close)) {
                return NULL;
            }

            call->as.call.paren = close;
            expr = call;
        } else if (match_token(parser, TOKEN_LEFT_BRACKET)) {
            Token bracket = *previous_token(parser);
            Expr *index = parse_expression(parser);
            if (index == NULL) {
                return NULL;
            }

            Token close;
            if (!consume_token(parser, TOKEN_RIGHT_BRACKET, "expected ']' after index", &close)) {
                return NULL;
            }

            Expr *indexed = new_expr(EXPR_INDEX, bracket);
            indexed->as.index.target = expr;
            indexed->as.index.index = index;
            indexed->as.index.bracket = close;
            expr = indexed;
        } else if (match_token(parser, TOKEN_DOT)) {
            Token name;
            if (!consume_token(parser, TOKEN_IDENTIFIER, "expected field name after '.'", &name)) {
                return NULL;
            }
            Expr *field = new_expr(EXPR_FIELD, name);
            field->as.field.target = expr;
            field->as.field.name = name;
            expr = field;
        } else {
            break;
        }
    }

    return expr;
}

static Expr *parse_unary(Parser *parser) {
    if (match_token(parser, TOKEN_LAUNCH)) {
        Token keyword = *previous_token(parser);
        Expr *call = parse_call(parser);
        if (call == NULL) {
            return NULL;
        }
        if (call->kind != EXPR_CALL) {
            set_error(parser, &keyword, "launch needs a direct task call like launch worker(...)");
            return NULL;
        }
        Expr *expr = new_expr(EXPR_LAUNCH, keyword);
        expr->as.launch.call = call;
        return expr;
    }

    if (match_token(parser, TOKEN_BANG) || match_token(parser, TOKEN_MINUS)) {
        Token op = *previous_token(parser);
        Expr *right = parse_unary(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *expr = new_expr(EXPR_UNARY, op);
        expr->as.unary.op = op;
        expr->as.unary.right = right;
        return expr;
    }

    return parse_call(parser);
}

static Expr *parse_factor(Parser *parser) {
    Expr *expr = parse_unary(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_STAR) || match_token(parser, TOKEN_SLASH) || match_token(parser, TOKEN_PERCENT)) {
        Token op = *previous_token(parser);
        Expr *right = parse_unary(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_term(Parser *parser) {
    Expr *expr = parse_factor(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_PLUS) || match_token(parser, TOKEN_MINUS)) {
        Token op = *previous_token(parser);
        Expr *right = parse_factor(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_comparison(Parser *parser) {
    Expr *expr = parse_term(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_GREATER) || match_token(parser, TOKEN_GREATER_EQUAL) ||
           match_token(parser, TOKEN_LESS) || match_token(parser, TOKEN_LESS_EQUAL)) {
        Token op = *previous_token(parser);
        Expr *right = parse_term(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_equality(Parser *parser) {
    Expr *expr = parse_comparison(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_EQUAL_EQUAL) || match_token(parser, TOKEN_BANG_EQUAL)) {
        Token op = *previous_token(parser);
        Expr *right = parse_comparison(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_and(Parser *parser) {
    Expr *expr = parse_equality(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_AND)) {
        Token op = *previous_token(parser);
        Expr *right = parse_equality(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_or(Parser *parser) {
    Expr *expr = parse_and(parser);
    if (expr == NULL) {
        return NULL;
    }

    while (match_token(parser, TOKEN_OR)) {
        Token op = *previous_token(parser);
        Expr *right = parse_and(parser);
        if (right == NULL) {
            return NULL;
        }

        Expr *binary = new_expr(EXPR_BINARY, op);
        binary->as.binary.left = expr;
        binary->as.binary.op = op;
        binary->as.binary.right = right;
        expr = binary;
    }

    return expr;
}

static Expr *parse_expression(Parser *parser) {
    return parse_or(parser);
}

static Stmt *parse_block(Parser *parser, StmtKind kind, Token token) {
    Stmt *block = new_stmt(kind, token);
    while (!same_type(parser, TOKEN_RIGHT_BRACE) && !same_type(parser, TOKEN_EOF)) {
        Stmt *statement = parse_declaration(parser);
        if (statement == NULL) {
            return NULL;
        }
        if (!stmt_list_push(&block->as.block.statements, statement)) {
            return NULL;
        }
    }

    Token close;
    if (!consume_token(parser, TOKEN_RIGHT_BRACE, "expected '}' after block", &close)) {
        return NULL;
    }
    return block;
}

static Stmt *parse_statement(Parser *parser) {
    if (match_token(parser, TOKEN_SHOW) || match_token(parser, TOKEN_SHOWSL)) {
        Stmt *stmt = new_stmt(STMT_SHOW, *previous_token(parser));
        stmt->as.show.newline = stmt->token.type == TOKEN_SHOW;
        stmt->as.show.expression = parse_expression(parser);
        if (stmt->as.show.expression == NULL) {
            return NULL;
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after show statement", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_CHANGE)) {
        Token start = *previous_token(parser);
        Stmt *stmt = new_stmt(STMT_CHANGE, start);
        stmt->as.change.target = parse_change_target(parser);
        if (stmt->as.change.target == NULL) {
            return NULL;
        }
        Token equals;
        if (!consume_token(parser, TOKEN_EQUAL, "expected '=' in change statement", &equals)) {
            return NULL;
        }
        stmt->as.change.value = parse_expression(parser);
        if (stmt->as.change.value == NULL) {
            return NULL;
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after change statement", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_BREAK)) {
        Stmt *stmt = new_stmt(STMT_BREAK, *previous_token(parser));
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after break", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_CONTINUE)) {
        Stmt *stmt = new_stmt(STMT_CONTINUE, *previous_token(parser));
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after continue", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_IF)) {
        Token start = *previous_token(parser);
        Stmt *stmt = new_stmt(STMT_IF, start);
        stmt->as.if_stmt.condition = parse_expression(parser);
        if (stmt->as.if_stmt.condition == NULL) {
            return NULL;
        }
        Token open;
        if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after if condition", &open)) {
            return NULL;
        }
        stmt->as.if_stmt.then_branch = parse_block(parser, STMT_BLOCK, open);
        if (stmt->as.if_stmt.then_branch == NULL) {
            return NULL;
        }
        if (match_token(parser, TOKEN_OTHERWISE)) {
            if (match_token(parser, TOKEN_LEFT_BRACE)) {
                stmt->as.if_stmt.else_branch = parse_block(parser, STMT_BLOCK, *previous_token(parser));
            } else {
                stmt->as.if_stmt.else_branch = parse_statement(parser);
            }
            if (stmt->as.if_stmt.else_branch == NULL) {
                return NULL;
            }
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_LOOP)) {
        Token start = *previous_token(parser);
        if (match_token(parser, TOKEN_WHILE)) {
            Stmt *stmt = new_stmt(STMT_WHILE, start);
            stmt->as.while_stmt.condition = parse_expression(parser);
            if (stmt->as.while_stmt.condition == NULL) {
                return NULL;
            }
            Token open;
            if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after loop condition", &open)) {
                return NULL;
            }
            stmt->as.while_stmt.body = parse_block(parser, STMT_BLOCK, open);
            if (stmt->as.while_stmt.body == NULL) {
                return NULL;
            }
            return stmt;
        }
        if (match_token(parser, TOKEN_TIMES)) {
            Stmt *stmt = new_stmt(STMT_REPEAT, start);
            stmt->as.repeat_stmt.count = parse_expression(parser);
            if (stmt->as.repeat_stmt.count == NULL) {
                return NULL;
            }
            Token open;
            if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after loop times count", &open)) {
                return NULL;
            }
            stmt->as.repeat_stmt.body = parse_block(parser, STMT_BLOCK, open);
            if (stmt->as.repeat_stmt.body == NULL) {
                return NULL;
            }
            return stmt;
        }
        set_error(parser, peek_token(parser), "expected 'while' or 'times' after 'loop'");
        return NULL;
    }

    if (match_token(parser, TOKEN_GIVE)) {
        Stmt *stmt = new_stmt(STMT_GIVE, *previous_token(parser));
        if (!same_type(parser, TOKEN_SEMICOLON)) {
            stmt->as.give.value = parse_expression(parser);
            if (stmt->as.give.value == NULL) {
                return NULL;
            }
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after give statement", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_MEANWHILE)) {
        Stmt *stmt = new_stmt(STMT_MEANWHILE, *previous_token(parser));
        stmt->as.meanwhile_stmt.call = parse_expression(parser);
        if (stmt->as.meanwhile_stmt.call == NULL) {
            return NULL;
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after meanwhile statement", &end)) {
            return NULL;
        }
        return stmt;
    }

    if (match_token(parser, TOKEN_SAFETYDISABLED)) {
        Token keyword = *previous_token(parser);
        Token open;
        if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after 'unsafe' block", &open)) {
            return NULL;
        }
        return parse_block(parser, STMT_SAFETYDISABLED, keyword);
    }

    if (match_token(parser, TOKEN_LEFT_BRACE)) {
        return parse_block(parser, STMT_BLOCK, *previous_token(parser));
    }

    Stmt *stmt = new_stmt(STMT_EXPR, *peek_token(parser));
    stmt->as.expr.expression = parse_expression(parser);
    if (stmt->as.expr.expression == NULL) {
        return NULL;
    }

    Token end;
    if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after expression", &end)) {
        return NULL;
    }
    return stmt;
}

static bool parse_task_returns_clause(Parser *parser, Stmt *stmt, Token *keyword) {
    if (!(same_type(parser, TOKEN_IDENTIFIER) && token_equals_text(*peek_token(parser), "returns"))) {
        return true;
    }

    Token returns_keyword = *advance_token(parser);
    if (stmt->as.task.is_shared) {
        Token return_type_name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected export return type after 'returns' in shared task", &return_type_name)) {
            ABEN_UNUSED(returns_keyword);
            return false;
        }
        if (!parse_ffi_type_name(return_type_name, &stmt->as.task.ffi_return_type)) {
            set_error(parser, &return_type_name, "unknown shared task return type, expected number/ptr/cstring/bool/void/u32/i32/usize");
            return false;
        }
        return true;
    }

    ABEN_UNUSED(returns_keyword);
    if (!consume_token(parser, TOKEN_OWNER_KW, "expected 'owner' after 'returns' in task declaration", keyword)) {
        return false;
    }
    stmt->as.task.returns_owner = true;
    return true;
}

static Stmt *parse_task(Parser *parser, bool is_shared) {
    Token keyword = *previous_token(parser);
    Stmt *stmt = new_stmt(STMT_TASK, keyword);
    stmt->as.task.is_shared = is_shared;
    stmt->as.task.ffi_return_type = FFI_TYPE_VOID;
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected task name", &stmt->as.task.name)) {
        return NULL;
    }

    if (!parse_task_returns_clause(parser, stmt, &keyword)) {
        return NULL;
    }

    if (match_token(parser, TOKEN_TAKES)) {
        size_t count = 0;
        size_t capacity = 0;
        Token *parameters = NULL;
        ParamMode *parameter_modes = NULL;
        FfiType *ffi_parameter_types = NULL;

        do {
            Token name;
            ParamMode mode = parse_parameter_mode(parser);
            FfiType ffi_type = FFI_TYPE_NUMBER;
            if (is_shared) {
                Token type_name;
                if (!consume_token(parser, TOKEN_IDENTIFIER, "expected shared task parameter type", &type_name)) {
                    free(parameters);
                    free(parameter_modes);
                    free(ffi_parameter_types);
                    return NULL;
                }
                if (!parse_ffi_type_name(type_name, &ffi_type)) {
                    free(parameters);
                    free(parameter_modes);
                    free(ffi_parameter_types);
                    set_error(parser, &type_name, "unknown shared task parameter type, expected number/ptr/cstring/bool/u32/i32/usize");
                    return NULL;
                }
            }
            if (!consume_token(parser, TOKEN_IDENTIFIER, "expected parameter name", &name)) {
                free(parameters);
                free(parameter_modes);
                free(ffi_parameter_types);
                return NULL;
            }

            if (capacity <= count) {
                size_t next_capacity = capacity == 0 ? 4 : capacity * 2;
                Token *next = (Token *)realloc(parameters, next_capacity * sizeof(Token));
                ParamMode *next_modes = (ParamMode *)realloc(parameter_modes, next_capacity * sizeof(ParamMode));
                FfiType *next_types = (FfiType *)realloc(ffi_parameter_types, next_capacity * sizeof(FfiType));
                if (next == NULL || next_modes == NULL || (is_shared && next_types == NULL)) {
                    free(parameters);
                    free(parameter_modes);
                    free(ffi_parameter_types);
                    return NULL;
                }
                parameters = next;
                parameter_modes = next_modes;
                ffi_parameter_types = next_types;
                capacity = next_capacity;
            }

            parameters[count++] = name;
            parameter_modes[count - 1] = mode;
            if (is_shared) {
                ffi_parameter_types[count - 1] = ffi_type;
            }
        } while (match_token(parser, TOKEN_COMMA));

        stmt->as.task.parameters = parameters;
        stmt->as.task.parameter_modes = parameter_modes;
        stmt->as.task.ffi_parameter_types = ffi_parameter_types;
        stmt->as.task.parameter_count = count;
    }

    if (!parse_task_returns_clause(parser, stmt, &keyword)) {
        return NULL;
    }

    Token open;
    if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' before task body", &open)) {
        return NULL;
    }
    stmt->as.task.body = parse_block(parser, STMT_BLOCK, open);
    return stmt;
}

static Stmt *parse_record(Parser *parser) {
    Token keyword = *previous_token(parser);
    Stmt *stmt = new_stmt(STMT_RECORD, keyword);
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected record name", &stmt->as.record_stmt.name)) {
        return NULL;
    }
    Token open;
    if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after record name", &open)) {
        return NULL;
    }

    size_t count = 0;
    size_t capacity = 0;
    Token *fields = NULL;
    while (!same_type(parser, TOKEN_RIGHT_BRACE) && !same_type(parser, TOKEN_EOF)) {
        Token name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected field name in record", &name)) {
            free(fields);
            return NULL;
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after record field", &end)) {
            free(fields);
            return NULL;
        }
        if (capacity <= count) {
            size_t next_capacity = capacity == 0 ? 4 : capacity * 2;
            Token *next = (Token *)realloc(fields, next_capacity * sizeof(Token));
            if (next == NULL) {
                free(fields);
                return NULL;
            }
            fields = next;
            capacity = next_capacity;
        }
        fields[count++] = name;
    }

    Token close;
    if (!consume_token(parser, TOKEN_RIGHT_BRACE, "expected '}' after record", &close)) {
        free(fields);
        return NULL;
    }

    stmt->as.record_stmt.fields = fields;
    stmt->as.record_stmt.field_count = count;
    return stmt;
}

static Stmt *parse_choice(Parser *parser) {
    Token keyword = *previous_token(parser);
    Stmt *stmt = new_stmt(STMT_CHOICE, keyword);
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected choice name", &stmt->as.choice_stmt.name)) {
        return NULL;
    }
    Token open;
    if (!consume_token(parser, TOKEN_LEFT_BRACE, "expected '{' after choice name", &open)) {
        return NULL;
    }

    size_t count = 0;
    size_t capacity = 0;
    ChoiceVariant *variants = NULL;
    int64_t next_value = 0;
    while (!same_type(parser, TOKEN_RIGHT_BRACE) && !same_type(parser, TOKEN_EOF)) {
        Token name;
        if (!consume_token(parser, TOKEN_IDENTIFIER, "expected choice variant name", &name)) {
            free(variants);
            return NULL;
        }
        int64_t value = next_value;
        if (match_token(parser, TOKEN_EQUAL)) {
            Token number;
            if (!consume_token(parser, TOKEN_NUMBER, "expected number after '=' in choice variant", &number)) {
                free(variants);
                return NULL;
            }
            value = number.number;
        }
        Token end;
        if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after choice variant", &end)) {
            free(variants);
            return NULL;
        }
        if (capacity <= count) {
            size_t next_capacity = capacity == 0 ? 4 : capacity * 2;
            ChoiceVariant *next = (ChoiceVariant *)realloc(variants, next_capacity * sizeof(ChoiceVariant));
            if (next == NULL) {
                free(variants);
                return NULL;
            }
            variants = next;
            capacity = next_capacity;
        }
        variants[count].name = name;
        variants[count].value = value;
        count += 1;
        next_value = value + 1;
    }

    Token close;
    if (!consume_token(parser, TOKEN_RIGHT_BRACE, "expected '}' after choice", &close)) {
        free(variants);
        return NULL;
    }
    stmt->as.choice_stmt.variants = variants;
    stmt->as.choice_stmt.variant_count = count;
    return stmt;
}

static Stmt *parse_hold(Parser *parser) {
    Token keyword = *previous_token(parser);
    Stmt *stmt = new_stmt(STMT_HOLD, keyword);
    stmt->as.hold.is_locked = match_token(parser, TOKEN_LOCKED);
    if (!consume_token(parser, TOKEN_IDENTIFIER, "expected name after 'hold'", &stmt->as.hold.name)) {
        return NULL;
    }
    Token equals;
    if (!consume_token(parser, TOKEN_EQUAL, "expected '=' after held name", &equals)) {
        return NULL;
    }
    stmt->as.hold.initializer = parse_expression(parser);
    if (stmt->as.hold.initializer == NULL) {
        return NULL;
    }
    Token end;
    if (!consume_token(parser, TOKEN_SEMICOLON, "expected ';' after hold statement", &end)) {
        return NULL;
    }
    return stmt;
}

static Stmt *parse_declaration(Parser *parser) {
    if (match_token(parser, TOKEN_IMPORT)) {
        return parse_import(parser);
    }
    if (match_token(parser, TOKEN_EXTERN)) {
        if (same_type(parser, TOKEN_LIBRARY)) {
            return parse_extern_library(parser, *previous_token(parser));
        }
        return parse_extern_task(parser);
    }
    if (match_token(parser, TOKEN_RECORD)) {
        return parse_record(parser);
    }
    if (match_token(parser, TOKEN_CHOICE)) {
        return parse_choice(parser);
    }
    if (match_token(parser, TOKEN_TASK)) {
        return parse_task(parser, false);
    }
    if (match_token(parser, TOKEN_SHARE)) {
        Token share_keyword = *previous_token(parser);
        if (!match_token(parser, TOKEN_TASK)) {
            set_error(parser, peek_token(parser), "expected 'task' after 'share'");
            ABEN_UNUSED(share_keyword);
            return NULL;
        }
        return parse_task(parser, true);
    }
    if (match_token(parser, TOKEN_HOLD)) {
        return parse_hold(parser);
    }
    return parse_statement(parser);
}

bool parse_program(const TokenList *tokens, Program *program, Diagnostic *diagnostic) {
    memset(program, 0, sizeof(*program));
    memset(diagnostic, 0, sizeof(*diagnostic));

    Parser parser;
    parser.tokens = tokens;
    parser.current = 0;
    parser.diagnostic = diagnostic;

    while (!same_type(&parser, TOKEN_EOF)) {
        Stmt *statement = parse_declaration(&parser);
        if (statement == NULL) {
            free_program(program);
            return false;
        }
        if (!stmt_list_push(&program->statements, statement)) {
            free_program(program);
            return false;
        }
    }

    return true;
}
