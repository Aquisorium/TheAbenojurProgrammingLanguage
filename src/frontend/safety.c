#include "safety.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    Token name;
    int depth;
    bool owns_allocation;
    bool freed;
    bool locked;
} SafetyLocal;

typedef struct {
    SafetyLocal *items;
    size_t count;
    size_t capacity;
} SafetyLocalList;

typedef struct {
    const Program *program;
    Token *extern_tasks;
    size_t extern_task_count;
    size_t extern_task_capacity;
    Token *owner_return_tasks;
    size_t owner_return_task_count;
    size_t owner_return_task_capacity;
    Token *owner_free_tasks;
    size_t owner_free_task_count;
    size_t owner_free_task_capacity;
    Diagnostic *diagnostic;
    SafetyLocalList locals;
    int unsafe_depth;
    int scope_depth;
    bool current_task_returns_owner;
} SafetyState;

static bool token_equals(Token left, Token right);

static const Stmt *find_task_decl(const Program *program, Token name) {
    if (program == NULL) {
        return NULL;
    }
    for (size_t index = 0; index < program->statements.count; ++index) {
        const Stmt *stmt = program->statements.items[index];
        if (stmt != NULL && stmt->kind == STMT_TASK && token_equals(stmt->as.task.name, name)) {
            return stmt;
        }
    }
    return NULL;
}

static const Stmt *find_extern_task_decl(const Program *program, Token name) {
    if (program == NULL) {
        return NULL;
    }
    for (size_t index = 0; index < program->statements.count; ++index) {
        const Stmt *stmt = program->statements.items[index];
        if (stmt != NULL && stmt->kind == STMT_EXTERN_TASK && token_equals(stmt->as.extern_task.name, name)) {
            return stmt;
        }
    }
    return NULL;
}

static ParamMode get_task_param_mode(const Stmt *task, size_t index) {
    if (task == NULL) {
        return PARAM_MODE_BORROW;
    }
    if (task->kind == STMT_TASK) {
        if (task->as.task.parameter_modes == NULL || index >= task->as.task.parameter_count) {
            return PARAM_MODE_BORROW;
        }
        return task->as.task.parameter_modes[index];
    }
    if (task->kind == STMT_EXTERN_TASK) {
        if (task->as.extern_task.parameter_modes == NULL || index >= task->as.extern_task.parameter_count) {
            return PARAM_MODE_BORROW;
        }
        return task->as.extern_task.parameter_modes[index];
    }
    return PARAM_MODE_BORROW;
}

static bool task_returns_owner(const Stmt *task) {
    if (task == NULL) {
        return false;
    }
    if (task->kind == STMT_TASK) {
        return task->as.task.returns_owner;
    }
    if (task->kind == STMT_EXTERN_TASK) {
        return task->as.extern_task.returns_owner;
    }
    return false;
}

static bool token_equals(Token left, Token right) {
    return left.length == right.length && strncmp(left.start, right.start, left.length) == 0;
}

static bool token_equals_cstr(Token token, const char *text) {
    size_t length = strlen(text);
    return token.length == length && strncmp(token.start, text, length) == 0;
}

static void set_error(Diagnostic *diagnostic, Token token, const char *message) {
    diagnostic->message = message;
    diagnostic->line = token.line;
    diagnostic->column = token.column;
}

static bool ensure_locals(SafetyLocalList *list, size_t needed) {
    if (list->capacity >= needed) {
        return true;
    }
    size_t next = list->capacity == 0 ? 16 : list->capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    SafetyLocal *items = (SafetyLocal *)realloc(list->items, next * sizeof(SafetyLocal));
    if (items == NULL) {
        return false;
    }
    list->items = items;
    list->capacity = next;
    return true;
}

static SafetyLocal *find_local(SafetyLocalList *list, Token name) {
    for (size_t index = list->count; index > 0; --index) {
        if (token_equals(list->items[index - 1].name, name)) {
            return &list->items[index - 1];
        }
    }
    return NULL;
}

static bool push_local(SafetyLocalList *list, Token name, int depth, bool owns_allocation, bool locked) {
    if (!ensure_locals(list, list->count + 1)) {
        return false;
    }
    list->items[list->count].name = name;
    list->items[list->count].depth = depth;
    list->items[list->count].owns_allocation = owns_allocation;
    list->items[list->count].freed = false;
    list->items[list->count].locked = locked;
    list->count += 1;
    return true;
}

static bool is_extern_task(const SafetyState *state, Token name) {
    for (size_t index = 0; index < state->extern_task_count; ++index) {
        if (token_equals(state->extern_tasks[index], name)) {
            return true;
        }
    }
    return false;
}

static bool token_list_contains(const Token *items, size_t count, Token name) {
    for (size_t index = 0; index < count; ++index) {
        if (token_equals(items[index], name)) {
            return true;
        }
    }
    return false;
}

static bool push_token(Token **items, size_t *count, size_t *capacity, Token token) {
    if (*capacity <= *count) {
        size_t next = *capacity == 0 ? 8 : *capacity * 2;
        Token *next_items = (Token *)realloc(*items, next * sizeof(Token));
        if (next_items == NULL) {
            return false;
        }
        *items = next_items;
        *capacity = next;
    }
    (*items)[(*count)++] = token;
    return true;
}

static bool is_low_level_builtin(Token name) {
    static const char *builtins[] = {
        "memory_alloc", "memory_free", "memory_fill", "memory_copy",
        "memory_read8", "memory_write8", "memory_read32", "memory_write32",
        "memory_read64", "memory_write64", "text_address", "memory_read_cstring",
        "ffi_load_library", "ffi_free_library", "ffi_get_symbol", "ffi_last_error", "ffi_last_error_text",
        "ffi_call0", "ffi_call1", "ffi_call2", "ffi_call3", "ffi_call4", "ffi_call5", "ffi_call6",
        "winapi_sleep", "winapi_message", "winapi_shell", "winapi_open", "unsafe_shell_capture",
        "webserver_reply_once", "webserver_accept_once", "webserver_reply_last",
        "webserver_last_method", "webserver_last_path", "webserver_last_query", "webserver_last_body",
        "webserver_all_headers", "webserver_last_header", "webserver_last_remote_address",
        "webserver_set_status", "webserver_clear_headers", "webserver_add_header",
        "webserver_set_status_text", "webserver_bind", "webserver_receive", "webserver_reply",
        "webserver_close", "webserver_set_rate_limit", "webserver_clear_rate_limit"
    };
    for (size_t index = 0; index < sizeof(builtins) / sizeof(builtins[0]); ++index) {
        if (token_equals_cstr(name, builtins[index])) {
            return true;
        }
    }
    return false;
}

static bool is_owner_return_call(const SafetyState *state, const Expr *expr) {
    if (expr == NULL ||
        expr->kind != EXPR_CALL ||
        expr->as.call.callee->kind != EXPR_VARIABLE) {
        return false;
    }
    Token callee = expr->as.call.callee->as.variable.name;
    const Stmt *task_decl = find_task_decl(state->program, callee);
    const Stmt *extern_task_decl = find_extern_task_decl(state->program, callee);
    return token_equals_cstr(callee, "memory_alloc") ||
           token_equals_cstr(callee, "ffi_load_library") ||
           task_returns_owner(task_decl) ||
           task_returns_owner(extern_task_decl) ||
           token_list_contains(state->owner_return_tasks, state->owner_return_task_count, callee);
}

static bool is_owner_free_call(const SafetyState *state, const Expr *expr) {
    return expr != NULL &&
           expr->kind == EXPR_CALL &&
           expr->as.call.callee->kind == EXPR_VARIABLE &&
           (token_equals_cstr(expr->as.call.callee->as.variable.name, "memory_free") ||
            token_equals_cstr(expr->as.call.callee->as.variable.name, "ffi_free_library") ||
            token_list_contains(state->owner_free_tasks, state->owner_free_task_count, expr->as.call.callee->as.variable.name));
}

static bool is_consuming_move_context(const Expr *expr) {
    return expr != NULL && (expr->kind == EXPR_VARIABLE);
}

static bool clone_locals(const SafetyLocalList *source, SafetyLocalList *target) {
    memset(target, 0, sizeof(*target));
    if (source->count == 0) {
        return true;
    }
    target->items = (SafetyLocal *)malloc(source->count * sizeof(SafetyLocal));
    if (target->items == NULL) {
        return false;
    }
    memcpy(target->items, source->items, source->count * sizeof(SafetyLocal));
    target->count = source->count;
    target->capacity = source->count;
    return true;
}

static void free_locals(SafetyLocalList *list) {
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

static bool check_expr(SafetyState *state, Expr *expr);
static bool check_stmt(SafetyState *state, Stmt *stmt);

static bool check_launch_call(SafetyState *state, Expr *expr) {
    if (expr == NULL || expr->kind != EXPR_LAUNCH || expr->as.launch.call == NULL) {
        return true;
    }
    Expr *call = expr->as.launch.call;
    if (!check_expr(state, call)) {
        return false;
    }
    if (state->unsafe_depth > 0 ||
        call->kind != EXPR_CALL ||
        call->as.call.callee->kind != EXPR_VARIABLE) {
        return true;
    }

    Token callee = call->as.call.callee->as.variable.name;
    const Stmt *task_decl = find_task_decl(state->program, callee);
    const Stmt *extern_task_decl = find_extern_task_decl(state->program, callee);
    if (task_decl == NULL || extern_task_decl != NULL) {
        set_error(state->diagnostic, call->token, "launch needs a direct Aben task in the safe subset");
        return false;
    }
    if (task_returns_owner(task_decl) || task_returns_owner(extern_task_decl)) {
        set_error(state->diagnostic, call->token, "launch cannot start an owner-returning task in the safe subset");
        return false;
    }
    for (size_t index = 0; index < call->as.call.arguments.count; ++index) {
        Expr *argument = call->as.call.arguments.items[index];
        if (argument != NULL && argument->kind == EXPR_VARIABLE) {
            SafetyLocal *local = find_local(&state->locals, argument->as.variable.name);
            if (local != NULL && local->owns_allocation && !local->freed) {
                set_error(state->diagnostic, argument->token, "launch cannot capture owned memory in the safe subset");
                return false;
            }
        }
    }
    return true;
}

static SafetyLocal *find_change_root_local(SafetyState *state, Expr *expr) {
    Expr *current = expr;
    while (current != NULL && current->kind == EXPR_FIELD) {
        current = current->as.field.target;
    }
    if (current != NULL && current->kind == EXPR_VARIABLE) {
        return find_local(&state->locals, current->as.variable.name);
    }
    return NULL;
}

static bool check_variable_use(SafetyState *state, Token name) {
    SafetyLocal *local = find_local(&state->locals, name);
    if (local != NULL && local->freed) {
        set_error(state->diagnostic, name, "use after free");
        return false;
    }
    return true;
}

static bool check_call(SafetyState *state, Expr *expr) {
    if (expr->as.call.callee->kind != EXPR_VARIABLE) {
        if (!check_expr(state, expr->as.call.callee)) {
            return false;
        }
        for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
            if (!check_expr(state, expr->as.call.arguments.items[index])) {
                return false;
            }
        }
        return true;
    }

    Token callee = expr->as.call.callee->as.variable.name;
    bool low_level = is_low_level_builtin(callee) || is_extern_task(state, callee);
    if (low_level && state->unsafe_depth <= 0) {
        set_error(state->diagnostic, callee, "unsafe operation requires unsafe { ... }");
        return false;
    }

    const Stmt *task_decl = find_task_decl(state->program, callee);
    const Stmt *extern_task_decl = find_extern_task_decl(state->program, callee);

    for (size_t index = 0; index < expr->as.call.arguments.count; ++index) {
        if (!check_expr(state, expr->as.call.arguments.items[index])) {
            return false;
        }
        if (!is_owner_free_call(state, expr) &&
            expr->as.call.arguments.items[index]->kind == EXPR_VARIABLE) {
            SafetyLocal *argument_local = find_local(&state->locals, expr->as.call.arguments.items[index]->as.variable.name);
            if (argument_local != NULL && argument_local->owns_allocation && !argument_local->freed) {
                ParamMode mode = PARAM_MODE_BORROW;
                if (task_decl != NULL) {
                    mode = get_task_param_mode(task_decl, index);
                } else if (extern_task_decl != NULL) {
                    mode = get_task_param_mode(extern_task_decl, index);
                }
                if (mode == PARAM_MODE_OWNER) {
                    if (argument_local->locked) {
                        set_error(state->diagnostic,
                                  expr->as.call.arguments.items[index]->token,
                                  "locked variable cannot be consumed or transferred");
                        return false;
                    }
                    if (state->unsafe_depth <= 0) {
                        argument_local->freed = true;
                        argument_local->owns_allocation = false;
                    }
                } else if (mode == PARAM_MODE_BORROW) {
                    /* Borrow is non-consuming by design. */
                } else if (state->unsafe_depth <= 0) {
                    set_error(state->diagnostic,
                              expr->as.call.arguments.items[index]->token,
                              "owned memory cannot be passed through a safe task call unless the parameter is declared as owner");
                    return false;
                }
            }
        }
    }

    if (is_owner_free_call(state, expr)) {
        if (expr->as.call.arguments.count == 1 &&
            expr->as.call.arguments.items[0]->kind == EXPR_VARIABLE) {
            SafetyLocal *locked_local = find_local(&state->locals, expr->as.call.arguments.items[0]->as.variable.name);
            if (locked_local != NULL && locked_local->locked) {
                set_error(state->diagnostic, expr->as.call.arguments.items[0]->token, "locked variable cannot be consumed or transferred");
                return false;
            }
        }
        if (state->unsafe_depth > 0) {
            if (expr->as.call.arguments.count == 1 &&
                expr->as.call.arguments.items[0]->kind == EXPR_VARIABLE) {
                SafetyLocal *unsafe_local = find_local(&state->locals, expr->as.call.arguments.items[0]->as.variable.name);
                if (unsafe_local != NULL && unsafe_local->owns_allocation && !unsafe_local->freed) {
                    unsafe_local->freed = true;
                    unsafe_local->owns_allocation = false;
                }
            }
            return true;
        }
        if (expr->as.call.arguments.count != 1 ||
            expr->as.call.arguments.items[0]->kind != EXPR_VARIABLE) {
            set_error(state->diagnostic, expr->token, "memory_free needs a plain owned variable");
            return false;
        }
        SafetyLocal *local = find_local(&state->locals, expr->as.call.arguments.items[0]->as.variable.name);
        if (local == NULL || !local->owns_allocation) {
            set_error(state->diagnostic, expr->as.call.arguments.items[0]->token, "memory_free needs an owned allocation");
            return false;
        }
        if (local->locked) {
            set_error(state->diagnostic, expr->as.call.arguments.items[0]->token, "locked variable cannot be consumed or transferred");
            return false;
        }
        if (local->freed) {
            set_error(state->diagnostic, expr->as.call.arguments.items[0]->token, "double free");
            return false;
        }
        local->freed = true;
        local->owns_allocation = false;
    }

    return true;
}

static bool check_expr(SafetyState *state, Expr *expr) {
    if (expr == NULL) {
        return true;
    }

    switch (expr->kind) {
        case EXPR_LITERAL:
            return true;
        case EXPR_VARIABLE:
            return check_variable_use(state, expr->as.variable.name);
        case EXPR_ASSIGN:
            return check_expr(state, expr->as.assign.value);
        case EXPR_UNARY:
            return check_expr(state, expr->as.unary.right);
        case EXPR_BINARY:
            return check_expr(state, expr->as.binary.left) && check_expr(state, expr->as.binary.right);
        case EXPR_GROUPING:
            return check_expr(state, expr->as.grouping.expression);
        case EXPR_CALL:
            return check_call(state, expr);
        case EXPR_LAUNCH:
            return check_launch_call(state, expr);
        case EXPR_ARRAY:
            for (size_t index = 0; index < expr->as.array.elements.count; ++index) {
                if (!check_expr(state, expr->as.array.elements.items[index])) {
                    return false;
                }
                if (state->unsafe_depth <= 0 && expr->as.array.elements.items[index]->kind == EXPR_VARIABLE) {
                    SafetyLocal *element_local = find_local(&state->locals, expr->as.array.elements.items[index]->as.variable.name);
                    if (element_local != NULL && element_local->owns_allocation && !element_local->freed) {
                        set_error(state->diagnostic,
                                  expr->as.array.elements.items[index]->token,
                                  "owned memory cannot be stored inside arrays in the safe subset");
                        return false;
                    }
                }
            }
            return true;
        case EXPR_INDEX:
            return check_expr(state, expr->as.index.target) && check_expr(state, expr->as.index.index);
        case EXPR_FIELD:
            return check_expr(state, expr->as.field.target);
        case EXPR_RECORD_INIT:
            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                if (!check_expr(state, expr->as.record_init.fields.items[index].value)) {
                    return false;
                }
                if (state->unsafe_depth <= 0 && expr->as.record_init.fields.items[index].value->kind == EXPR_VARIABLE) {
                    SafetyLocal *field_local = find_local(&state->locals, expr->as.record_init.fields.items[index].value->as.variable.name);
                    if (field_local != NULL && field_local->owns_allocation && !field_local->freed) {
                        set_error(state->diagnostic,
                                  expr->as.record_init.fields.items[index].value->token,
                                  "owned memory cannot be stored inside records in the safe subset");
                        return false;
                    }
                }
            }
            return true;
    }
    return true;
}

static bool merge_branch_states(SafetyLocalList *base, const SafetyLocalList *then_branch, const SafetyLocalList *else_branch) {
    for (size_t index = 0; index < base->count; ++index) {
        bool then_freed = false;
        bool else_freed = false;
        bool then_owned = base->items[index].owns_allocation;
        bool else_owned = base->items[index].owns_allocation;

        for (size_t inner = 0; inner < then_branch->count; ++inner) {
            if (token_equals(base->items[index].name, then_branch->items[inner].name)) {
                then_freed = then_branch->items[inner].freed;
                then_owned = then_branch->items[inner].owns_allocation;
                break;
            }
        }
        for (size_t inner = 0; inner < else_branch->count; ++inner) {
            if (token_equals(base->items[index].name, else_branch->items[inner].name)) {
                else_freed = else_branch->items[inner].freed;
                else_owned = else_branch->items[inner].owns_allocation;
                break;
            }
        }

        base->items[index].freed = then_freed && else_freed;
        base->items[index].owns_allocation = then_owned || else_owned;
        if (base->items[index].freed) {
            base->items[index].owns_allocation = false;
        }
    }
    return true;
}

static bool check_scope_exit(SafetyState *state, int depth, Token token) {
    if (state->unsafe_depth > 0) {
        while (state->locals.count > 0 && state->locals.items[state->locals.count - 1].depth > depth) {
            state->locals.count -= 1;
        }
        return true;
    }
    for (size_t index = state->locals.count; index > 0; --index) {
        SafetyLocal *local = &state->locals.items[index - 1];
        if (local->depth <= depth) {
            break;
        }
        if (local->owns_allocation && !local->freed) {
            set_error(state->diagnostic, local->name.length > 0 ? local->name : token, "allocated memory must be freed before leaving scope");
            return false;
        }
    }
    while (state->locals.count > 0 && state->locals.items[state->locals.count - 1].depth > depth) {
        state->locals.count -= 1;
    }
    return true;
}

static bool check_stmt(SafetyState *state, Stmt *stmt) {
    if (stmt == NULL) {
        return true;
    }

    switch (stmt->kind) {
        case STMT_IMPORT:
        case STMT_EXTERN_LIBRARY:
        case STMT_EXTERN_TASK:
        case STMT_RECORD:
        case STMT_CHOICE:
        case STMT_BREAK:
        case STMT_CONTINUE:
            return true;
        case STMT_EXPR:
            return check_expr(state, stmt->as.expr.expression);
        case STMT_HOLD:
            if (!check_expr(state, stmt->as.hold.initializer)) {
                return false;
            }
            if (state->unsafe_depth <= 0 && stmt->as.hold.initializer->kind == EXPR_VARIABLE) {
                SafetyLocal *source = find_local(&state->locals, stmt->as.hold.initializer->as.variable.name);
                if (source != NULL && source->owns_allocation && !source->freed) {
                    set_error(state->diagnostic, stmt->as.hold.initializer->token, "owned memory cannot be copied into another variable");
                    return false;
                }
            }
            return push_local(&state->locals,
                              stmt->as.hold.name,
                              state->scope_depth,
                              is_owner_return_call(state, stmt->as.hold.initializer),
                              stmt->as.hold.is_locked);
        case STMT_CHANGE: {
            SafetyLocal *changed_local = find_change_root_local(state, stmt->as.change.target);
            if (changed_local != NULL && changed_local->locked) {
                set_error(state->diagnostic, stmt->as.change.target->token, "locked variable cannot be changed");
                return false;
            }
            if (!check_expr(state, stmt->as.change.value)) {
                return false;
            }
            if (state->unsafe_depth <= 0 && stmt->as.change.target->kind == EXPR_VARIABLE) {
                SafetyLocal *target = find_local(&state->locals, stmt->as.change.target->as.variable.name);
                if (target != NULL && target->owns_allocation && !target->freed && !is_owner_return_call(state, stmt->as.change.value)) {
                    set_error(state->diagnostic, stmt->as.change.target->token, "owned memory cannot be overwritten before memory_free");
                    return false;
                }
                if (target != NULL) {
                    target->owns_allocation = is_owner_return_call(state, stmt->as.change.value);
                    target->freed = false;
                }
            }
            return true;
        }
        case STMT_SHOW:
            if (state->unsafe_depth <= 0 && stmt->as.show.expression != NULL && is_consuming_move_context(stmt->as.show.expression)) {
                SafetyLocal *local = find_local(&state->locals, stmt->as.show.expression->as.variable.name);
                if (local != NULL && local->owns_allocation && !local->freed) {
                    set_error(state->diagnostic, stmt->as.show.expression->token, "owned memory cannot be shown directly; free it or pass it through unsafe APIs");
                    return false;
                }
            }
            return check_expr(state, stmt->as.show.expression);
        case STMT_BLOCK:
        case STMT_SAFETYDISABLED: {
            int previous_depth = state->scope_depth;
            if (stmt->kind == STMT_SAFETYDISABLED) {
                state->unsafe_depth += 1;
            }
            state->scope_depth += 1;
            for (size_t index = 0; index < stmt->as.block.statements.count; ++index) {
                if (!check_stmt(state, stmt->as.block.statements.items[index])) {
                    if (stmt->kind == STMT_SAFETYDISABLED) {
                        state->unsafe_depth -= 1;
                    }
                    return false;
                }
            }
            state->scope_depth = previous_depth;
            if (!check_scope_exit(state, previous_depth, stmt->token)) {
                if (stmt->kind == STMT_SAFETYDISABLED) {
                    state->unsafe_depth -= 1;
                }
                return false;
            }
            if (stmt->kind == STMT_SAFETYDISABLED) {
                state->unsafe_depth -= 1;
            }
            return true;
        }
        case STMT_IF: {
            SafetyLocalList then_locals;
            SafetyLocalList else_locals;
            memset(&then_locals, 0, sizeof(then_locals));
            memset(&else_locals, 0, sizeof(else_locals));
            if (!check_expr(state, stmt->as.if_stmt.condition) ||
                !clone_locals(&state->locals, &then_locals) ||
                !clone_locals(&state->locals, &else_locals)) {
                free_locals(&then_locals);
                free_locals(&else_locals);
                return false;
            }
            SafetyState then_state = *state;
            SafetyState else_state = *state;
            then_state.locals = then_locals;
            else_state.locals = else_locals;
            if (!check_stmt(&then_state, stmt->as.if_stmt.then_branch)) {
                free_locals(&then_state.locals);
                free_locals(&else_state.locals);
                return false;
            }
            if (stmt->as.if_stmt.else_branch != NULL && !check_stmt(&else_state, stmt->as.if_stmt.else_branch)) {
                free_locals(&then_state.locals);
                free_locals(&else_state.locals);
                return false;
            }
            merge_branch_states(&state->locals, &then_state.locals, &else_state.locals);
            free_locals(&then_state.locals);
            free_locals(&else_state.locals);
            return true;
        }
        case STMT_WHILE:
            if (!check_expr(state, stmt->as.while_stmt.condition)) {
                return false;
            }
            return check_stmt(state, stmt->as.while_stmt.body);
        case STMT_REPEAT:
            if (!check_expr(state, stmt->as.repeat_stmt.count)) {
                return false;
            }
            return check_stmt(state, stmt->as.repeat_stmt.body);
        case STMT_TASK: {
            size_t saved_count = state->locals.count;
            int saved_scope = state->scope_depth;
            bool saved_returns_owner = state->current_task_returns_owner;
            state->scope_depth = 1;
            state->current_task_returns_owner = stmt->as.task.returns_owner;
            for (size_t parameter_index = 0; parameter_index < stmt->as.task.parameter_count; ++parameter_index) {
                if (!push_local(&state->locals,
                                stmt->as.task.parameters[parameter_index],
                                state->scope_depth,
                                get_task_param_mode(stmt, parameter_index) == PARAM_MODE_OWNER,
                                false)) {
                    state->locals.count = saved_count;
                    state->scope_depth = saved_scope;
                    state->current_task_returns_owner = saved_returns_owner;
                    set_error(state->diagnostic, stmt->token, "failed to allocate safety local");
                    return false;
                }
            }
            if (!check_stmt(state, stmt->as.task.body)) {
                state->locals.count = saved_count;
                state->scope_depth = saved_scope;
                state->current_task_returns_owner = saved_returns_owner;
                return false;
            }
            if (!check_scope_exit(state, 0, stmt->token)) {
                state->locals.count = saved_count;
                state->scope_depth = saved_scope;
                state->current_task_returns_owner = saved_returns_owner;
                return false;
            }
            state->locals.count = saved_count;
            state->scope_depth = saved_scope;
            state->current_task_returns_owner = saved_returns_owner;
            return true;
        }
        case STMT_GIVE:
            if (state->unsafe_depth <= 0 &&
                stmt->as.give.value != NULL &&
                is_owner_return_call(state, stmt->as.give.value) &&
                !state->current_task_returns_owner) {
                set_error(state->diagnostic, stmt->as.give.value->token, "task returns an owned resource; declare the task as returns owner");
                return false;
            }
            if (!check_expr(state, stmt->as.give.value)) {
                return false;
            }
            if (state->unsafe_depth <= 0 &&
                stmt->as.give.value != NULL &&
                is_consuming_move_context(stmt->as.give.value)) {
                SafetyLocal *local = find_local(&state->locals, stmt->as.give.value->as.variable.name);
                if (local != NULL && local->owns_allocation && !local->freed) {
                    if (!state->current_task_returns_owner) {
                        set_error(state->diagnostic, stmt->as.give.value->token, "owned memory cannot escape a task in the safe subset; declare the task as returns owner to transfer it");
                        return false;
                    }
                    local->freed = true;
                    local->owns_allocation = false;
                }
            }
            return true;
        case STMT_MEANWHILE:
            if (!check_expr(state, stmt->as.meanwhile_stmt.call)) {
                return false;
            }
            if (state->unsafe_depth <= 0 &&
                stmt->as.meanwhile_stmt.call != NULL &&
                stmt->as.meanwhile_stmt.call->kind == EXPR_CALL &&
                stmt->as.meanwhile_stmt.call->as.call.callee->kind == EXPR_VARIABLE) {
                Token callee = stmt->as.meanwhile_stmt.call->as.call.callee->as.variable.name;
                const Stmt *task_decl = find_task_decl(state->program, callee);
                const Stmt *extern_task_decl = find_extern_task_decl(state->program, callee);
                if (task_returns_owner(task_decl) ||
                    task_returns_owner(extern_task_decl) ||
                    token_list_contains(state->owner_return_tasks, state->owner_return_task_count, callee)) {
                    set_error(state->diagnostic,
                              stmt->as.meanwhile_stmt.call->token,
                              "meanwhile cannot discard an owned return value in the safe subset");
                    return false;
                }
            }
            return true;
    }

    return true;
}

bool check_program_safety(const Program *program, Diagnostic *diagnostic) {
    SafetyState state;
    memset(&state, 0, sizeof(state));
    state.program = program;
    state.diagnostic = diagnostic;

    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind == STMT_EXTERN_TASK) {
            if (!push_token(&state.extern_tasks, &state.extern_task_count, &state.extern_task_capacity, stmt->as.extern_task.name)) {
                diagnostic->message = "failed to allocate safety extern table";
                diagnostic->line = 1;
                diagnostic->column = 1;
                free(state.extern_tasks);
                free(state.owner_return_tasks);
                free(state.owner_free_tasks);
                free_locals(&state.locals);
                return false;
            }
        }
    }

    for (size_t pass = 0; pass < 16; ++pass) {
        bool changed = false;
        for (size_t index = 0; index < program->statements.count; ++index) {
            Stmt *stmt = program->statements.items[index];
            if (stmt->kind != STMT_TASK || stmt->as.task.body == NULL ||
                stmt->as.task.body->kind != STMT_BLOCK || stmt->as.task.body->as.block.statements.count != 1) {
                continue;
            }
            Stmt *body_stmt = stmt->as.task.body->as.block.statements.items[0];
            if (body_stmt == NULL || (body_stmt->kind != STMT_SAFETYDISABLED && body_stmt->kind != STMT_BLOCK) ||
                body_stmt->as.block.statements.count != 1) {
                continue;
            }
            Stmt *inner = body_stmt->as.block.statements.items[0];
            if (inner == NULL || inner->kind != STMT_GIVE || inner->as.give.value == NULL ||
                inner->as.give.value->kind != EXPR_CALL || inner->as.give.value->as.call.callee->kind != EXPR_VARIABLE) {
                continue;
            }
            Token callee = inner->as.give.value->as.call.callee->as.variable.name;
            if ((token_equals_cstr(callee, "memory_alloc") ||
                 token_equals_cstr(callee, "ffi_load_library") ||
                 token_list_contains(state.owner_return_tasks, state.owner_return_task_count, callee)) &&
                !token_list_contains(state.owner_return_tasks, state.owner_return_task_count, stmt->as.task.name)) {
                if (!push_token(&state.owner_return_tasks, &state.owner_return_task_count, &state.owner_return_task_capacity, stmt->as.task.name)) {
                    diagnostic->message = "failed to allocate safety ownership table";
                    diagnostic->line = 1;
                    diagnostic->column = 1;
                    free(state.extern_tasks);
                    free(state.owner_return_tasks);
                    free(state.owner_free_tasks);
                    free_locals(&state.locals);
                    return false;
                }
                changed = true;
            }
            if ((token_equals_cstr(callee, "memory_free") ||
                 token_equals_cstr(callee, "ffi_free_library") ||
                 token_list_contains(state.owner_free_tasks, state.owner_free_task_count, callee)) &&
                !token_list_contains(state.owner_free_tasks, state.owner_free_task_count, stmt->as.task.name)) {
                if (!push_token(&state.owner_free_tasks, &state.owner_free_task_count, &state.owner_free_task_capacity, stmt->as.task.name)) {
                    diagnostic->message = "failed to allocate safety ownership table";
                    diagnostic->line = 1;
                    diagnostic->column = 1;
                    free(state.extern_tasks);
                    free(state.owner_return_tasks);
                    free(state.owner_free_tasks);
                    free_locals(&state.locals);
                    return false;
                }
                changed = true;
            }
        }
        if (!changed) {
            break;
        }
    }

    for (size_t index = 0; index < program->statements.count; ++index) {
        if (!check_stmt(&state, program->statements.items[index])) {
            free(state.extern_tasks);
            free(state.owner_return_tasks);
            free(state.owner_free_tasks);
            free_locals(&state.locals);
            return false;
        }
    }

    free(state.extern_tasks);
    free(state.owner_return_tasks);
    free(state.owner_free_tasks);
    free_locals(&state.locals);
    return true;
}
