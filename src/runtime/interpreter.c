#include "runtime.h"
#include "console_output.h"

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#ifndef WINVER
#define WINVER 0x0602
#endif
#ifndef _WINSOCK_DEPRECATED_NO_WARNINGS
#define _WINSOCK_DEPRECATED_NO_WARNINGS
#endif
#define WIN32_LEAN_AND_MEAN
#define TokenType WindowsTokenType
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <http.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#undef TokenType
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "httpapi.lib")
#endif

typedef struct {
    char *items;
    size_t length;
    size_t capacity;
} StringBuffer;

static _Thread_local int g_unsafe_depth = 0;
static int64_t g_process_argc = 0;
static char **g_process_argv = NULL;
static _Thread_local int64_t g_last_http_status = 0;
static _Thread_local char *g_last_http_headers = NULL;
static _Thread_local char *g_last_http_status_text = NULL;
static _Thread_local StringBuffer g_http_request_headers = {0};

#ifdef _WIN32
typedef struct {
    char *remote_address;
    ULONGLONG window_started_ms;
    int64_t count;
} RateLimitEntry;

typedef struct {
    bool active;
    HTTP_SERVER_SESSION_ID session_id;
    HTTP_URL_GROUP_ID url_group_id;
    HANDLE request_queue;
    HTTP_REQUEST_ID pending_request_id;
    bool has_pending_request;
    char *prefix;
    char *last_method;
    char *last_path;
    char *last_query;
    char *last_body;
    char *last_headers;
    char *last_remote_address;
    int64_t status_code;
    char *status_text;
    StringBuffer response_headers;
    bool rate_limit_enabled;
    int64_t rate_limit_max_requests;
    int64_t rate_limit_window_seconds;
    RateLimitEntry *rate_entries;
    size_t rate_entry_count;
    size_t rate_entry_capacity;
} PersistentWebServer;

static bool g_http_api_initialized = false;
static PersistentWebServer *g_persistent_servers = NULL;
static size_t g_persistent_server_count = 0;
static size_t g_persistent_server_capacity = 0;
static PersistentWebServer *g_last_active_server = NULL;
static int64_t g_last_one_shot_server = 0;
#endif

typedef struct Binding {
    char *name;
    Value value;
    bool locked;
    struct Binding *next;
} Binding;

struct Environment {
    Binding *bindings;
    Environment *parent;
};

#ifdef _WIN32
typedef struct {
    Function *function;
    Value *arguments;
    size_t argument_count;
} MeanwhileTask;

typedef struct {
    int64_t id;
    HANDLE thread;
    Function *function;
    Value *arguments;
    size_t argument_count;
    bool completed;
    bool ok;
    Value result;
    char *error_message;
    size_t error_line;
    size_t error_column;
} AsyncHandleTask;

static HANDLE *g_meanwhile_threads = NULL;
static size_t g_meanwhile_thread_count = 0;
static size_t g_meanwhile_thread_capacity = 0;
static CRITICAL_SECTION g_meanwhile_lock;
static bool g_meanwhile_lock_ready = false;

static AsyncHandleTask **g_async_tasks = NULL;
static size_t g_async_task_count = 0;
static size_t g_async_task_capacity = 0;
static int64_t g_next_async_task_id = 1;
static CRITICAL_SECTION g_async_task_lock;
static bool g_async_task_lock_ready = false;
#endif

typedef struct {
    bool ok;
    bool returned;
    bool broke;
    bool continued;
    Value value;
} ExecResult;

static Value evaluate_expr(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok);
static ExecResult execute_stmt(Environment *environment, Stmt *stmt, Diagnostic *diagnostic);
static Value copy_value(Value value);

static Value make_nothing(void) {
    Value value;
    memset(&value, 0, sizeof(value));
    value.kind = VALUE_NOTHING;
    return value;
}

static void free_value_array(Value *values, size_t count) {
    if (values == NULL) {
        return;
    }
    for (size_t index = 0; index < count; ++index) {
        free_runtime_value(values[index]);
    }
}

static Value make_number(int64_t number) {
    Value value = make_nothing();
    value.kind = VALUE_NUMBER;
    value.as.number = number;
    return value;
}

static Value make_bool(bool boolean) {
    Value value = make_nothing();
    value.kind = VALUE_BOOL;
    value.as.boolean = boolean;
    return value;
}

void runtime_set_process_args(int64_t argc, char **argv) {
    g_process_argc = argc;
    g_process_argv = argv;
}

static Value make_choice_type(ChoiceType *choice_type) {
    Value value = make_nothing();
    value.kind = VALUE_CHOICE_TYPE;
    value.as.choice_type = choice_type;
    return value;
}

static Value make_record_type(RecordType *record_type) {
    Value value = make_nothing();
    value.kind = VALUE_RECORD_TYPE;
    value.as.record_type = record_type;
    return value;
}

static Value make_record_instance(RecordInstance *record_instance) {
    Value value = make_nothing();
    value.kind = VALUE_RECORD_INSTANCE;
    value.as.record_instance = record_instance;
    return value;
}

static char *duplicate_cstring(const char *text) {
    size_t length = strlen(text);
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length + 1);
    return copy;
}

static char *duplicate_token(Token token) {
    char *copy = (char *)malloc(token.length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, token.start, token.length);
    copy[token.length] = '\0';
    return copy;
}

static void replace_cstring(char **slot, const char *text) {
    free(*slot);
    *slot = duplicate_cstring(text != NULL ? text : "");
}

static bool ensure_string_buffer(StringBuffer *buffer, size_t needed) {
    if (buffer->capacity >= needed) {
        return true;
    }
    size_t next = buffer->capacity == 0 ? 64 : buffer->capacity * 2;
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

static bool append_buffer_data(StringBuffer *buffer, const char *text, size_t length) {
    if (!ensure_string_buffer(buffer, buffer->length + length + 1)) {
        return false;
    }
    memcpy(buffer->items + buffer->length, text, length);
    buffer->length += length;
    buffer->items[buffer->length] = '\0';
    return true;
}

static void clear_string_buffer(StringBuffer *buffer) {
    if (buffer->items != NULL) {
        buffer->items[0] = '\0';
    }
    buffer->length = 0;
}

static void reset_http_result_state(void) {
    g_last_http_status = 0;
    replace_cstring(&g_last_http_headers, "");
    replace_cstring(&g_last_http_status_text, "");
}

static bool append_buffer_cstr(StringBuffer *buffer, const char *text) {
    return append_buffer_data(buffer, text, strlen(text));
}

static bool append_buffer_char(StringBuffer *buffer, char ch) {
    return append_buffer_data(buffer, &ch, 1);
}

static bool append_buffer_number(StringBuffer *buffer, int64_t value) {
    char text[64];
    int written = snprintf(text, sizeof(text), "%lld", (long long)value);
    return written >= 0 && append_buffer_data(buffer, text, (size_t)written);
}

static char *bytes_to_hex_string(const unsigned char *bytes, size_t length) {
    static const char digits[] = "0123456789abcdef";
    char *text = (char *)malloc(length * 2 + 1);
    if (text == NULL) {
        return NULL;
    }
    for (size_t index = 0; index < length; ++index) {
        text[index * 2] = digits[(bytes[index] >> 4) & 0x0F];
        text[index * 2 + 1] = digits[bytes[index] & 0x0F];
    }
    text[length * 2] = '\0';
    return text;
}

static void *address_to_pointer(int64_t address) {
    return (void *)(intptr_t)address;
}

#ifdef _WIN32
typedef int64_t (*AbenFfiCall0)(void);
typedef int64_t (*AbenFfiCall1)(int64_t);
typedef int64_t (*AbenFfiCall2)(int64_t, int64_t);
typedef int64_t (*AbenFfiCall3)(int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall4)(int64_t, int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall5)(int64_t, int64_t, int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall6)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
#endif

static bool append_value_text(StringBuffer *buffer, Value value);
static bool receive_persistent_web_request(PersistentWebServer *server);

static bool append_array_text(StringBuffer *buffer, RuntimeArray array) {
    if (!append_buffer_char(buffer, '[')) {
        return false;
    }
    for (size_t index = 0; index < array.count; ++index) {
        if (index > 0 && !append_buffer_cstr(buffer, ", ")) {
            return false;
        }
        if (!append_value_text(buffer, array.items[index])) {
            return false;
        }
    }
    return append_buffer_char(buffer, ']');
}

static bool append_record_text(StringBuffer *buffer, const RecordInstance *record) {
    if (!append_buffer_cstr(buffer, record->type->name) || !append_buffer_char(buffer, '{')) {
        return false;
    }
    for (size_t index = 0; index < record->type->field_count; ++index) {
        if (index > 0 && !append_buffer_cstr(buffer, ", ")) {
            return false;
        }
        if (!append_buffer_cstr(buffer, record->type->field_names[index]) ||
            !append_buffer_char(buffer, '=') ||
            !append_value_text(buffer, record->fields[index])) {
            return false;
        }
    }
    return append_buffer_char(buffer, '}');
}

static bool append_value_text(StringBuffer *buffer, Value value) {
    switch (value.kind) {
        case VALUE_NOTHING:
            return append_buffer_cstr(buffer, "nothing");
        case VALUE_NUMBER:
            return append_buffer_number(buffer, value.as.number);
        case VALUE_BOOL:
            return append_buffer_cstr(buffer, value.as.boolean ? "yes" : "no");
        case VALUE_STRING:
            return append_buffer_cstr(buffer, value.as.string);
        case VALUE_ARRAY:
            return append_array_text(buffer, value.as.array);
        case VALUE_FUNCTION:
            return append_buffer_cstr(buffer, "<task>");
        case VALUE_CHOICE_TYPE:
            return append_buffer_cstr(buffer, value.as.choice_type->name);
        case VALUE_RECORD_TYPE:
            return append_buffer_cstr(buffer, value.as.record_type->name);
        case VALUE_RECORD_INSTANCE:
            return append_record_text(buffer, value.as.record_instance);
    }
    return false;
}

static char *value_to_text(Value value) {
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    if (!append_value_text(&buffer, value)) {
        free(buffer.items);
        return NULL;
    }
    if (buffer.items == NULL) {
        buffer.items = duplicate_cstring("");
    }
    return buffer.items;
}

static bool token_matches(Token token, const char *text) {
    size_t length = strlen(text);
    return token.length == length && strncmp(token.start, text, length) == 0;
}

static Value copy_value(Value value);

static RuntimeArray copy_array(RuntimeArray array) {
    RuntimeArray copy;
    copy.items = NULL;
    copy.count = array.count;
    if (array.count == 0) {
        return copy;
    }

    copy.items = (Value *)calloc(array.count, sizeof(Value));
    if (copy.items == NULL) {
        copy.count = 0;
        return copy;
    }

    for (size_t index = 0; index < array.count; ++index) {
        copy.items[index] = copy_value(array.items[index]);
    }
    return copy;
}

static RecordInstance *copy_record_instance(const RecordInstance *instance) {
    RecordInstance *copy = (RecordInstance *)calloc(1, sizeof(RecordInstance));
    if (copy == NULL) {
        return NULL;
    }
    copy->type = instance->type;
    if (instance->type->field_count > 0) {
        copy->fields = (Value *)calloc(instance->type->field_count, sizeof(Value));
        if (copy->fields == NULL) {
            free(copy);
            return NULL;
        }
        for (size_t index = 0; index < instance->type->field_count; ++index) {
            copy->fields[index] = copy_value(instance->fields[index]);
        }
    }
    return copy;
}

static Value copy_value(Value value) {
    Value copy = make_nothing();
    copy.kind = value.kind;
    switch (value.kind) {
        case VALUE_NOTHING:
            break;
        case VALUE_NUMBER:
            copy.as.number = value.as.number;
            break;
        case VALUE_BOOL:
            copy.as.boolean = value.as.boolean;
            break;
        case VALUE_STRING:
            copy.as.string = duplicate_cstring(value.as.string);
            break;
        case VALUE_ARRAY:
            copy.as.array = copy_array(value.as.array);
            break;
        case VALUE_FUNCTION:
            copy.as.function = value.as.function;
            break;
        case VALUE_CHOICE_TYPE:
            copy.as.choice_type = value.as.choice_type;
            break;
        case VALUE_RECORD_TYPE:
            copy.as.record_type = value.as.record_type;
            break;
        case VALUE_RECORD_INSTANCE:
            copy.as.record_instance = copy_record_instance(value.as.record_instance);
            break;
    }
    return copy;
}

void free_runtime_value(Value value) {
    switch (value.kind) {
        case VALUE_STRING:
            free(value.as.string);
            break;
        case VALUE_ARRAY:
            for (size_t index = 0; index < value.as.array.count; ++index) {
                free_runtime_value(value.as.array.items[index]);
            }
            free(value.as.array.items);
            break;
        case VALUE_RECORD_INSTANCE:
            if (value.as.record_instance != NULL) {
                for (size_t index = 0; index < value.as.record_instance->type->field_count; ++index) {
                    free_runtime_value(value.as.record_instance->fields[index]);
                }
                free(value.as.record_instance->fields);
                free(value.as.record_instance);
            }
            break;
        case VALUE_NOTHING:
        case VALUE_NUMBER:
        case VALUE_BOOL:
        case VALUE_FUNCTION:
        case VALUE_CHOICE_TYPE:
        case VALUE_RECORD_TYPE:
            break;
    }
}

static bool value_equals(Value left, Value right) {
    if (left.kind != right.kind) {
        return false;
    }
    switch (left.kind) {
        case VALUE_NOTHING:
            return true;
        case VALUE_NUMBER:
            return left.as.number == right.as.number;
        case VALUE_BOOL:
            return left.as.boolean == right.as.boolean;
        case VALUE_STRING:
            return strcmp(left.as.string, right.as.string) == 0;
        case VALUE_ARRAY:
            if (left.as.array.count != right.as.array.count) {
                return false;
            }
            for (size_t index = 0; index < left.as.array.count; ++index) {
                if (!value_equals(left.as.array.items[index], right.as.array.items[index])) {
                    return false;
                }
            }
            return true;
        case VALUE_FUNCTION:
            return left.as.function == right.as.function;
        case VALUE_CHOICE_TYPE:
            return left.as.choice_type == right.as.choice_type;
        case VALUE_RECORD_TYPE:
            return left.as.record_type == right.as.record_type;
        case VALUE_RECORD_INSTANCE:
            if (left.as.record_instance->type != right.as.record_instance->type) {
                return false;
            }
            for (size_t index = 0; index < left.as.record_instance->type->field_count; ++index) {
                if (!value_equals(left.as.record_instance->fields[index], right.as.record_instance->fields[index])) {
                    return false;
                }
            }
            return true;
    }
    return false;
}

static void print_value_with_mode(Value value, bool newline);

void print_value(Value value) {
    print_value_with_mode(value, false);
}

static void print_value_with_mode(Value value, bool newline) {
    switch (value.kind) {
        case VALUE_NOTHING:
            aben_console_show_nothing(newline);
            break;
        case VALUE_NUMBER:
            aben_console_show_number(value.as.number, newline);
            break;
        case VALUE_BOOL:
            aben_console_show_bool(value.as.boolean ? 1 : 0, newline);
            break;
        case VALUE_STRING:
            aben_console_show_text(value.as.string, newline);
            break;
        case VALUE_ARRAY:
            printf("[");
            for (size_t index = 0; index < value.as.array.count; ++index) {
                if (index > 0) {
                    printf(", ");
                }
                print_value_with_mode(value.as.array.items[index], false);
            }
            printf("]");
            if (newline) {
                printf("\n");
            }
            break;
        case VALUE_FUNCTION:
            printf("<task %s>", value.as.function->name);
            if (newline) {
                printf("\n");
            }
            break;
        case VALUE_CHOICE_TYPE:
            printf("<choice %s>", value.as.choice_type->name);
            if (newline) {
                printf("\n");
            }
            break;
        case VALUE_RECORD_TYPE:
            printf("<record %s>", value.as.record_type->name);
            if (newline) {
                printf("\n");
            }
            break;
        case VALUE_RECORD_INSTANCE:
            printf("%s{", value.as.record_instance->type->name);
            for (size_t index = 0; index < value.as.record_instance->type->field_count; ++index) {
                if (index > 0) {
                    printf(", ");
                }
                printf("%s=", value.as.record_instance->type->field_names[index]);
                print_value_with_mode(value.as.record_instance->fields[index], false);
            }
            printf("}");
            if (newline) {
                printf("\n");
            }
            break;
    }
}

static Environment *new_environment(Environment *parent) {
    Environment *environment = (Environment *)calloc(1, sizeof(Environment));
    if (environment != NULL) {
        environment->parent = parent;
    }
    return environment;
}

static void free_environment(Environment *environment) {
    Binding *binding = environment->bindings;
    while (binding != NULL) {
        Binding *next = binding->next;
        free(binding->name);
        free_runtime_value(binding->value);
        free(binding);
        binding = next;
    }
    free(environment);
}

static Binding *find_binding(Environment *environment, const char *name) {
    for (Environment *scope = environment; scope != NULL; scope = scope->parent) {
        for (Binding *binding = scope->bindings; binding != NULL; binding = binding->next) {
            if (strcmp(binding->name, name) == 0) {
                return binding;
            }
        }
    }
    return NULL;
}

static bool define_binding_with_lock(Environment *environment, const char *name, Value value, bool locked) {
    Binding *binding = (Binding *)calloc(1, sizeof(Binding));
    if (binding == NULL) {
        return false;
    }
    binding->name = duplicate_cstring(name);
    if (binding->name == NULL) {
        free(binding);
        return false;
    }
    binding->value = value;
    binding->locked = locked;
    binding->next = environment->bindings;
    environment->bindings = binding;
    return true;
}

static bool define_binding(Environment *environment, const char *name, Value value) {
    return define_binding_with_lock(environment, name, value, false);
}

static Value lookup_binding(Environment *environment, const char *name, bool *found) {
    Binding *binding = find_binding(environment, name);
    if (binding == NULL) {
        *found = false;
        return make_nothing();
    }
    *found = true;
    return copy_value(binding->value);
}

static bool fail_at(Diagnostic *diagnostic, Token token, const char *message) {
    diagnostic->message = message;
    diagnostic->line = token.line;
    diagnostic->column = token.column;
    return false;
}

static bool fail_builtin(Diagnostic *diagnostic, Token token, const char *builtin, const char *message) {
    static char buffer[256];
    snprintf(buffer, sizeof(buffer), "%s: %s", builtin, message);
    return fail_at(diagnostic, token, buffer);
}

static bool require_unsafe(Token token, Diagnostic *diagnostic, const char *name, bool *ok) {
    if (g_unsafe_depth > 0) {
        return true;
    }
    *ok = fail_builtin(diagnostic, token, name, "can only be used inside unsafe { ... }");
    return false;
}

static bool invoke_aben_task_with_values(Function *function,
                                         Value *arguments,
                                         size_t argument_count,
                                         Diagnostic *diagnostic,
                                         Value *out_value) {
    if (function == NULL || function->is_extern) {
        diagnostic->message = "meanwhile currently supports Aben tasks only";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }
    if (function->parameter_count != argument_count) {
        diagnostic->message = "wrong number of arguments for task call";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    Environment *call_environment = new_environment(function->closure);
    if (call_environment == NULL) {
        diagnostic->message = "failed to create call scope";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    for (size_t index = 0; index < function->parameter_count; ++index) {
        char *name = duplicate_token(function->parameters[index]);
        if (name == NULL || !define_binding(call_environment, name, arguments[index])) {
            free(name);
            free_environment(call_environment);
            diagnostic->message = "failed to bind task argument";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        }
        arguments[index] = make_nothing();
        free(name);
    }

    ExecResult result = execute_stmt(call_environment, function->body, diagnostic);
    if (result.returned) {
        if (out_value != NULL) {
            *out_value = copy_value(result.value);
        }
        free_runtime_value(result.value);
    }
    if (result.broke || result.continued) {
        diagnostic->message = "break/continue cannot escape a task";
        diagnostic->line = function->body != NULL ? function->body->token.line : 1;
        diagnostic->column = function->body != NULL ? function->body->token.column : 1;
        free_environment(call_environment);
        return false;
    }
    free_environment(call_environment);
    return result.ok;
}

#ifdef _WIN32
static bool ensure_meanwhile_registry(size_t needed) {
    if (!g_meanwhile_lock_ready) {
        InitializeCriticalSection(&g_meanwhile_lock);
        g_meanwhile_lock_ready = true;
    }
    if (g_meanwhile_thread_capacity >= needed) {
        return true;
    }
    size_t next = g_meanwhile_thread_capacity == 0 ? 8 : g_meanwhile_thread_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    HANDLE *threads = (HANDLE *)realloc(g_meanwhile_threads, next * sizeof(HANDLE));
    if (threads == NULL) {
        return false;
    }
    g_meanwhile_threads = threads;
    g_meanwhile_thread_capacity = next;
    return true;
}

static bool push_meanwhile_thread(HANDLE thread) {
    bool ok = false;
    EnterCriticalSection(&g_meanwhile_lock);
    if (ensure_meanwhile_registry(g_meanwhile_thread_count + 1)) {
        g_meanwhile_threads[g_meanwhile_thread_count++] = thread;
        ok = true;
    }
    LeaveCriticalSection(&g_meanwhile_lock);
    return ok;
}

static HANDLE *take_meanwhile_threads(size_t *out_count) {
    HANDLE *threads = NULL;
    *out_count = 0;
    if (!g_meanwhile_lock_ready) {
        return NULL;
    }
    EnterCriticalSection(&g_meanwhile_lock);
    if (g_meanwhile_thread_count > 0) {
        size_t bytes = g_meanwhile_thread_count * sizeof(HANDLE);
        threads = (HANDLE *)malloc(bytes);
        if (threads != NULL) {
            memcpy(threads, g_meanwhile_threads, bytes);
            *out_count = g_meanwhile_thread_count;
            g_meanwhile_thread_count = 0;
        }
    }
    LeaveCriticalSection(&g_meanwhile_lock);
    return threads;
}

static void wait_for_meanwhile_threads(void) {
    for (;;) {
        size_t count = 0;
        HANDLE *threads = take_meanwhile_threads(&count);
        if (threads == NULL || count == 0) {
            free(threads);
            return;
        }
        for (size_t index = 0; index < count; ++index) {
            WaitForSingleObject(threads[index], INFINITE);
            CloseHandle(threads[index]);
        }
        free(threads);
    }
}

static DWORD WINAPI meanwhile_trampoline(LPVOID parameter) {
    MeanwhileTask *task = (MeanwhileTask *)parameter;
    Diagnostic diagnostic;
    Value ignored = make_nothing();
    memset(&diagnostic, 0, sizeof(diagnostic));
    if (task != NULL) {
        bool ok = invoke_aben_task_with_values(task->function, task->arguments, task->argument_count, &diagnostic, &ignored);
        free_runtime_value(ignored);
        if (!ok && diagnostic.message != NULL) {
            fprintf(stderr, "meanwhile error");
            if (task->function != NULL && task->function->name != NULL) {
                fprintf(stderr, " in task '%s'", task->function->name);
            }
            fprintf(stderr, ": %s\n", diagnostic.message);
        }
        free_value_array(task->arguments, task->argument_count);
        free(task->arguments);
        free(task);
    }
    return 0;
}

static bool spawn_meanwhile_task(Environment *environment, Expr *call, Diagnostic *diagnostic, bool *ok) {
    Value callee = evaluate_expr(environment, call->as.call.callee, diagnostic, ok);
    if (!*ok) {
        return false;
    }
    if (callee.kind != VALUE_FUNCTION) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "meanwhile can only call a task");
        return false;
    }
    if (callee.as.function->is_extern) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "meanwhile currently supports Aben tasks only");
        return false;
    }
    if (callee.as.function->parameter_count != call->as.call.arguments.count) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "wrong number of arguments for task call");
        return false;
    }

    MeanwhileTask *task = (MeanwhileTask *)calloc(1, sizeof(MeanwhileTask));
    if (task == NULL) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to create meanwhile task");
        return false;
    }
    task->function = callee.as.function;
    task->argument_count = call->as.call.arguments.count;
    if (task->argument_count > 0) {
        task->arguments = (Value *)calloc(task->argument_count, sizeof(Value));
        if (task->arguments == NULL) {
            free(task);
            free_runtime_value(callee);
            *ok = fail_at(diagnostic, call->token, "failed to allocate meanwhile task arguments");
            return false;
        }
    }

    for (size_t index = 0; index < task->argument_count; ++index) {
        task->arguments[index] = evaluate_expr(environment, call->as.call.arguments.items[index], diagnostic, ok);
        if (!*ok) {
            free_value_array(task->arguments, task->argument_count);
            free(task->arguments);
            free(task);
            free_runtime_value(callee);
            return false;
        }
    }

    HANDLE thread = CreateThread(NULL, 0, meanwhile_trampoline, task, 0, NULL);
    if (thread == NULL) {
        free_value_array(task->arguments, task->argument_count);
        free(task->arguments);
        free(task);
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to start meanwhile task");
        return false;
    }
    if (!ensure_meanwhile_registry(g_meanwhile_thread_count + 1) || !push_meanwhile_thread(thread)) {
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread);
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to register meanwhile task");
        return false;
    }

    free_runtime_value(callee);
    return true;
}

static bool ensure_async_task_registry(size_t needed) {
    if (!g_async_task_lock_ready) {
        InitializeCriticalSection(&g_async_task_lock);
        g_async_task_lock_ready = true;
    }
    if (g_async_task_capacity >= needed) {
        return true;
    }
    size_t next = g_async_task_capacity == 0 ? 8 : g_async_task_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    AsyncHandleTask **items = (AsyncHandleTask **)realloc(g_async_tasks, next * sizeof(AsyncHandleTask *));
    if (items == NULL) {
        return false;
    }
    memset(items + g_async_task_capacity, 0, (next - g_async_task_capacity) * sizeof(AsyncHandleTask *));
    g_async_tasks = items;
    g_async_task_capacity = next;
    return true;
}

static AsyncHandleTask *find_async_task_locked(int64_t handle, size_t *out_index) {
    for (size_t index = 0; index < g_async_task_count; ++index) {
        if (g_async_tasks[index] != NULL && g_async_tasks[index]->id == handle) {
            if (out_index != NULL) {
                *out_index = index;
            }
            return g_async_tasks[index];
        }
    }
    return NULL;
}

static void free_async_task_contents(AsyncHandleTask *task, bool free_result) {
    if (task == NULL) {
        return;
    }
    if (task->thread != NULL) {
        CloseHandle(task->thread);
        task->thread = NULL;
    }
    free_value_array(task->arguments, task->argument_count);
    free(task->arguments);
    task->arguments = NULL;
    task->argument_count = 0;
    if (free_result) {
        free_runtime_value(task->result);
    }
    task->result = make_nothing();
    free(task->error_message);
    task->error_message = NULL;
}

static bool remove_async_task(int64_t handle, AsyncHandleTask *out_task) {
    if (!g_async_task_lock_ready) {
        return false;
    }
    bool found = false;
    EnterCriticalSection(&g_async_task_lock);
    size_t index = 0;
    AsyncHandleTask *task = find_async_task_locked(handle, &index);
    if (task != NULL) {
        if (out_task != NULL) {
            *out_task = *task;
        }
        if (index + 1 < g_async_task_count) {
            memmove(&g_async_tasks[index], &g_async_tasks[index + 1], (g_async_task_count - index - 1) * sizeof(AsyncHandleTask *));
        }
        g_async_task_count -= 1;
        free(task);
        found = true;
    }
    LeaveCriticalSection(&g_async_task_lock);
    return found;
}

static DWORD WINAPI async_task_trampoline(LPVOID parameter) {
    AsyncHandleTask *task = (AsyncHandleTask *)parameter;
    if (task == NULL) {
        return 0;
    }
    Diagnostic diagnostic;
    memset(&diagnostic, 0, sizeof(diagnostic));
    Value result = make_nothing();
    bool ok = invoke_aben_task_with_values(task->function, task->arguments, task->argument_count, &diagnostic, &result);
    task->ok = ok;
    task->completed = true;
    if (ok) {
        task->result = result;
    } else {
        free_runtime_value(result);
        task->result = make_nothing();
        if (diagnostic.message != NULL) {
            task->error_message = duplicate_cstring(diagnostic.message);
            task->error_line = diagnostic.line;
            task->error_column = diagnostic.column;
        } else {
            task->error_message = duplicate_cstring("async task failed");
        }
    }
    free_value_array(task->arguments, task->argument_count);
    free(task->arguments);
    task->arguments = NULL;
    task->argument_count = 0;
    return 0;
}

static Value spawn_launch_task(Environment *environment, Expr *launch_expr, Diagnostic *diagnostic, bool *ok) {
    if (launch_expr == NULL ||
        launch_expr->kind != EXPR_LAUNCH ||
        launch_expr->as.launch.call == NULL ||
        launch_expr->as.launch.call->kind != EXPR_CALL) {
        *ok = fail_at(diagnostic,
                      launch_expr != NULL ? launch_expr->token : (Token){0},
                      "launch needs a direct task call");
        return make_nothing();
    }
    Expr *call = launch_expr->as.launch.call;
    Value callee = evaluate_expr(environment, call->as.call.callee, diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    if (callee.kind != VALUE_FUNCTION) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "launch can only start a task");
        return make_nothing();
    }
    if (callee.as.function->is_extern) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "launch currently supports Aben tasks only");
        return make_nothing();
    }
    if (callee.as.function->parameter_count != call->as.call.arguments.count) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "wrong number of arguments for launch");
        return make_nothing();
    }

    AsyncHandleTask *task = (AsyncHandleTask *)calloc(1, sizeof(AsyncHandleTask));
    if (task == NULL) {
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to allocate async task");
        return make_nothing();
    }
    task->function = callee.as.function;
    task->argument_count = call->as.call.arguments.count;
    if (task->argument_count > 0) {
        task->arguments = (Value *)calloc(task->argument_count, sizeof(Value));
        if (task->arguments == NULL) {
            free(task);
            free_runtime_value(callee);
            *ok = fail_at(diagnostic, call->token, "failed to allocate launch arguments");
            return make_nothing();
        }
    }
    for (size_t index = 0; index < task->argument_count; ++index) {
        task->arguments[index] = evaluate_expr(environment, call->as.call.arguments.items[index], diagnostic, ok);
        if (!*ok) {
            free_value_array(task->arguments, task->argument_count);
            free(task->arguments);
            free(task);
            free_runtime_value(callee);
            return make_nothing();
        }
    }

    if (!ensure_async_task_registry(g_async_task_count + 1)) {
        free_value_array(task->arguments, task->argument_count);
        free(task->arguments);
        free(task);
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to prepare async task registry");
        return make_nothing();
    }

    EnterCriticalSection(&g_async_task_lock);
    if (!ensure_async_task_registry(g_async_task_count + 1)) {
        LeaveCriticalSection(&g_async_task_lock);
        free_value_array(task->arguments, task->argument_count);
        free(task->arguments);
        free(task);
        free_runtime_value(callee);
        *ok = fail_at(diagnostic, call->token, "failed to prepare async task registry");
        return make_nothing();
    }
    task->id = g_next_async_task_id++;
    g_async_tasks[g_async_task_count++] = task;
    task->thread = CreateThread(NULL, 0, async_task_trampoline, task, 0, NULL);
    int64_t handle = task->id;
    if (task->thread == NULL) {
        g_async_task_count -= 1;
        handle = 0;
    }
    LeaveCriticalSection(&g_async_task_lock);

    free_runtime_value(callee);
    if (handle == 0) {
        free_value_array(task->arguments, task->argument_count);
        free(task->arguments);
        free(task);
        *ok = fail_at(diagnostic, call->token, "failed to start async task");
        return make_nothing();
    }
    return make_number(handle);
}

static bool try_get_async_task_handle(Value handle_value, Diagnostic *diagnostic, Token token, int64_t *out_handle) {
    if (handle_value.kind != VALUE_NUMBER) {
        return fail_at(diagnostic, token, "async task handle must be a number");
    }
    *out_handle = handle_value.as.number;
    return true;
}

static Value await_async_task(Environment *environment,
                              Expr *expr,
                              const char *builtin_name,
                              ValueKind expected_kind,
                              Diagnostic *diagnostic,
                              bool *ok) {
    Value handle_value = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    int64_t handle = 0;
    if (!try_get_async_task_handle(handle_value, diagnostic, expr->token, &handle)) {
        free_runtime_value(handle_value);
        *ok = false;
        return make_nothing();
    }
    free_runtime_value(handle_value);
    if (!g_async_task_lock_ready) {
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "unknown or already consumed task handle");
        return make_nothing();
    }
    HANDLE thread = NULL;
    EnterCriticalSection(&g_async_task_lock);
    AsyncHandleTask *live_task = find_async_task_locked(handle, NULL);
    if (live_task != NULL) {
        thread = live_task->thread;
    }
    LeaveCriticalSection(&g_async_task_lock);
    if (thread == NULL) {
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "unknown or already consumed task handle");
        return make_nothing();
    }
    WaitForSingleObject(thread, INFINITE);
    AsyncHandleTask task;
    memset(&task, 0, sizeof(task));
    if (!remove_async_task(handle, &task)) {
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "async task registry lost the awaited handle");
        return make_nothing();
    }
    if (!task.ok) {
        const char *message = task.error_message != NULL ? task.error_message : "async task failed";
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, message);
        free_async_task_contents(&task, true);
        return make_nothing();
    }
    if (expected_kind != VALUE_NOTHING && task.result.kind != expected_kind) {
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "task finished with a different result type");
        free_async_task_contents(&task, true);
        return make_nothing();
    }
    Value result = expected_kind == VALUE_NOTHING ? make_nothing() : task.result;
    if (expected_kind != VALUE_NOTHING) {
        task.result = make_nothing();
    }
    free_async_task_contents(&task, false);
    return result;
}

static Value builtin_task_done(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    Value handle_value = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    int64_t handle = 0;
    if (!try_get_async_task_handle(handle_value, diagnostic, expr->token, &handle)) {
        free_runtime_value(handle_value);
        *ok = false;
        return make_nothing();
    }
    free_runtime_value(handle_value);
    if (!g_async_task_lock_ready) {
        return make_bool(false);
    }
    bool done = false;
    EnterCriticalSection(&g_async_task_lock);
    AsyncHandleTask *task = find_async_task_locked(handle, NULL);
    if (task != NULL && task->thread != NULL) {
        done = WaitForSingleObject(task->thread, 0) == WAIT_OBJECT_0;
    }
    LeaveCriticalSection(&g_async_task_lock);
    return make_bool(done);
}

static Value builtin_task_wait(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    Value handle_value = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    Value timeout_value = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
    if (!*ok) {
        free_runtime_value(handle_value);
        return make_nothing();
    }
    int64_t handle = 0;
    if (!try_get_async_task_handle(handle_value, diagnostic, expr->token, &handle) ||
        timeout_value.kind != VALUE_NUMBER) {
        free_runtime_value(handle_value);
        free_runtime_value(timeout_value);
        *ok = fail_builtin(diagnostic, expr->token, "task_wait", "needs handle and numeric timeout");
        return make_nothing();
    }
    free_runtime_value(handle_value);
    DWORD timeout = timeout_value.as.number < 0 ? INFINITE : (DWORD)timeout_value.as.number;
    free_runtime_value(timeout_value);
    if (!g_async_task_lock_ready) {
        return make_bool(false);
    }
    bool done = false;
    EnterCriticalSection(&g_async_task_lock);
    AsyncHandleTask *task = find_async_task_locked(handle, NULL);
    HANDLE thread = task != NULL ? task->thread : NULL;
    LeaveCriticalSection(&g_async_task_lock);
    if (thread != NULL) {
        done = WaitForSingleObject(thread, timeout) == WAIT_OBJECT_0;
    }
    return make_bool(done);
}

static Value builtin_task_error(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    Value handle_value = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    int64_t handle = 0;
    if (!try_get_async_task_handle(handle_value, diagnostic, expr->token, &handle)) {
        free_runtime_value(handle_value);
        *ok = false;
        return make_nothing();
    }
    free_runtime_value(handle_value);
    Value result = make_nothing();
    result.kind = VALUE_STRING;
    result.as.string = duplicate_cstring("");
    if (result.as.string == NULL) {
        *ok = fail_builtin(diagnostic, expr->token, "task_error", "failed to allocate text");
        return make_nothing();
    }
    if (!g_async_task_lock_ready) {
        return result;
    }
    EnterCriticalSection(&g_async_task_lock);
    AsyncHandleTask *task = find_async_task_locked(handle, NULL);
    if (task != NULL && task->error_message != NULL) {
        free(result.as.string);
        result.as.string = duplicate_cstring(task->error_message);
        if (result.as.string == NULL) {
            LeaveCriticalSection(&g_async_task_lock);
            *ok = fail_builtin(diagnostic, expr->token, "task_error", "failed to allocate text");
            return make_nothing();
        }
    }
    LeaveCriticalSection(&g_async_task_lock);
    return result;
}

static void wait_for_async_tasks(void) {
    for (;;) {
        HANDLE *threads = NULL;
        size_t count = 0;
        if (!g_async_task_lock_ready) {
            return;
        }
        EnterCriticalSection(&g_async_task_lock);
        if (g_async_task_count > 0) {
            count = g_async_task_count;
            threads = (HANDLE *)malloc(count * sizeof(HANDLE));
            if (threads != NULL) {
                for (size_t index = 0; index < count; ++index) {
                    threads[index] = g_async_tasks[index] != NULL ? g_async_tasks[index]->thread : NULL;
                }
            } else {
                count = 0;
            }
        }
        LeaveCriticalSection(&g_async_task_lock);
        if (threads == NULL || count == 0) {
            free(threads);
            return;
        }
        for (size_t index = 0; index < count; ++index) {
            if (threads[index] != NULL) {
                WaitForSingleObject(threads[index], INFINITE);
            }
        }
        free(threads);

        AsyncHandleTask **items = NULL;
        EnterCriticalSection(&g_async_task_lock);
        if (g_async_task_count > 0) {
            count = g_async_task_count;
            items = (AsyncHandleTask **)malloc(count * sizeof(AsyncHandleTask *));
            if (items != NULL) {
                memcpy(items, g_async_tasks, count * sizeof(AsyncHandleTask *));
                g_async_task_count = 0;
            } else {
                count = 0;
            }
        } else {
            count = 0;
        }
        LeaveCriticalSection(&g_async_task_lock);
        if (items == NULL || count == 0) {
            free(items);
            return;
        }
        for (size_t index = 0; index < count; ++index) {
            AsyncHandleTask *task = items[index];
            if (task == NULL) {
                continue;
            }
            if (!task->ok && task->error_message != NULL) {
                fprintf(stderr, "async task error");
                if (task->function != NULL && task->function->name != NULL) {
                    fprintf(stderr, " in task '%s'", task->function->name);
                }
                fprintf(stderr, ": %s\n", task->error_message);
            }
            free_async_task_contents(task, true);
            free(task);
        }
        free(items);
    }
}
#endif

static bool read_all_text_file(const char *path, char **out_text) {
    *out_text = NULL;
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return false;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        return false;
    }
    long size = ftell(file);
    if (size < 0) {
        fclose(file);
        return false;
    }
    if (fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        return false;
    }
    char *buffer = (char *)malloc((size_t)size + 1);
    if (buffer == NULL) {
        fclose(file);
        return false;
    }
    size_t read = fread(buffer, 1, (size_t)size, file);
    fclose(file);
    if (read != (size_t)size) {
        free(buffer);
        return false;
    }
    buffer[read] = '\0';
    *out_text = buffer;
    return true;
}

static bool write_all_text_file(const char *path, const char *text, bool append) {
    FILE *file = fopen(path, append ? "ab" : "wb");
    if (file == NULL) {
        return false;
    }
    size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, file) == length;
    fclose(file);
    return ok;
}

static bool path_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file != NULL) {
        fclose(file);
        return true;
    }
    return false;
}

static char *read_input_line(void) {
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        char chunk[256];
        if (fgets(chunk, sizeof(chunk), stdin) == NULL) {
            if (buffer.items == NULL) {
                return duplicate_cstring("");
            }
            break;
        }
        size_t length = strlen(chunk);
        bool done = false;
        if (length > 0 && chunk[length - 1] == '\n') {
            chunk[--length] = '\0';
            done = true;
        }
        if (length > 0 && chunk[length - 1] == '\r') {
            chunk[--length] = '\0';
        }
        if (!append_buffer_data(&buffer, chunk, length)) {
            free(buffer.items);
            return NULL;
        }
        if (done) {
            break;
        }
    }
    if (buffer.items == NULL) {
        return duplicate_cstring("");
    }
    return buffer.items;
}

static char *make_upper_lower_copy(const char *text, bool upper) {
    size_t length = strlen(text);
    char *copy = duplicate_cstring(text);
    if (copy == NULL) {
        return NULL;
    }
    for (size_t index = 0; index < length; ++index) {
        unsigned char ch = (unsigned char)copy[index];
        copy[index] = (char)(upper ? toupper(ch) : tolower(ch));
    }
    return copy;
}

static char *copy_range(const char *start, size_t length) {
    char *copy = (char *)malloc(length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, start, length);
    copy[length] = '\0';
    return copy;
}

static char *trimmed_copy(const char *text) {
    const char *start = text != NULL ? text : "";
    while (*start != '\0' && isspace((unsigned char)*start)) {
        start += 1;
    }
    const char *end = start + strlen(start);
    while (end > start && isspace((unsigned char)end[-1])) {
        end -= 1;
    }
    return copy_range(start, (size_t)(end - start));
}

static char *text_before_copy(const char *text, const char *piece) {
    const char *safe_text = text != NULL ? text : "";
    const char *safe_piece = piece != NULL ? piece : "";
    if (*safe_piece == '\0') {
        return duplicate_cstring(safe_text);
    }
    const char *found = strstr(safe_text, safe_piece);
    if (found == NULL) {
        return duplicate_cstring(safe_text);
    }
    return copy_range(safe_text, (size_t)(found - safe_text));
}

static char *text_after_copy(const char *text, const char *piece) {
    const char *safe_text = text != NULL ? text : "";
    const char *safe_piece = piece != NULL ? piece : "";
    if (*safe_piece == '\0') {
        return duplicate_cstring(safe_text);
    }
    const char *found = strstr(safe_text, safe_piece);
    if (found == NULL) {
        return duplicate_cstring("");
    }
    return duplicate_cstring(found + strlen(safe_piece));
}

static char *text_replace_copy(const char *text, const char *from, const char *to) {
    const char *safe_text = text != NULL ? text : "";
    const char *safe_from = from != NULL ? from : "";
    const char *safe_to = to != NULL ? to : "";
    if (*safe_from == '\0') {
        return duplicate_cstring(safe_text);
    }

    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    const char *cursor = safe_text;
    size_t from_length = strlen(safe_from);
    size_t to_length = strlen(safe_to);
    while (*cursor != '\0') {
        const char *found = strstr(cursor, safe_from);
        if (found == NULL) {
            if (!append_buffer_data(&buffer, cursor, strlen(cursor))) {
                free(buffer.items);
                return NULL;
            }
            break;
        }
        if (!append_buffer_data(&buffer, cursor, (size_t)(found - cursor)) ||
            !append_buffer_data(&buffer, safe_to, to_length)) {
            free(buffer.items);
            return NULL;
        }
        cursor = found + from_length;
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

static char *url_encode_copy(const char *text) {
    const char *safe_text = text != NULL ? text : "";
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (size_t index = 0; safe_text[index] != '\0'; ++index) {
        unsigned char ch = (unsigned char)safe_text[index];
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            if (!append_buffer_data(&buffer, (const char *)&safe_text[index], 1)) {
                free(buffer.items);
                return NULL;
            }
        } else {
            char encoded[4];
            int written = snprintf(encoded, sizeof(encoded), "%%%02X", ch);
            if (written != 3 || !append_buffer_data(&buffer, encoded, 3)) {
                free(buffer.items);
                return NULL;
            }
        }
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

static char *header_lookup_copy(const char *headers, const char *name) {
    const char *safe_headers = headers != NULL ? headers : "";
    const char *safe_name = name != NULL ? name : "";
    size_t name_length = strlen(safe_name);
    const char *cursor = safe_headers;

    if (name_length == 0) {
        return duplicate_cstring("");
    }

    while (*cursor != '\0') {
        const char *line_end = strstr(cursor, "\r\n");
        size_t line_length = line_end != NULL ? (size_t)(line_end - cursor) : strlen(cursor);
        const char *colon = memchr(cursor, ':', line_length);
        if (colon != NULL) {
            size_t candidate_length = (size_t)(colon - cursor);
            if (candidate_length == name_length && _strnicmp(cursor, safe_name, name_length) == 0) {
                const char *value = colon + 1;
                const char *value_end = cursor + line_length;
                while (value < value_end && (*value == ' ' || *value == '\t')) {
                    value += 1;
                }
                while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) {
                    value_end -= 1;
                }
                return copy_range(value, (size_t)(value_end - value));
            }
        }
        if (line_end == NULL) {
            break;
        }
        cursor = line_end + 2;
    }

    return duplicate_cstring("");
}

#ifdef _WIN32
static bool ensure_winsock(void) {
    static bool initialized = false;
    static bool ok = false;
    if (!initialized) {
        WSADATA data;
        ok = WSAStartup(MAKEWORD(2, 2), &data) == 0;
        initialized = true;
    }
    return ok;
}

static wchar_t *utf8_to_wide(const char *text) {
    int needed = MultiByteToWideChar(CP_UTF8, 0, text, -1, NULL, 0);
    if (needed <= 0) {
        return NULL;
    }
    wchar_t *wide = (wchar_t *)calloc((size_t)needed, sizeof(wchar_t));
    if (wide == NULL) {
        return NULL;
    }
    if (MultiByteToWideChar(CP_UTF8, 0, text, -1, wide, needed) <= 0) {
        free(wide);
        return NULL;
    }
    return wide;
}

static char *normalize_url_scheme(const char *url, bool *secure) {
    *secure = strncmp(url, "https://", 8) == 0 || strncmp(url, "wss://", 6) == 0;
    if (strncmp(url, "ws://", 5) == 0) {
        char *copy = (char *)malloc(strlen(url) + 3);
        if (copy == NULL) {
            return NULL;
        }
        strcpy(copy, "http://");
        strcat(copy, url + 5);
        return copy;
    }
    if (strncmp(url, "wss://", 6) == 0) {
        char *copy = (char *)malloc(strlen(url) + 3);
        if (copy == NULL) {
            return NULL;
        }
        strcpy(copy, "https://");
        strcat(copy, url + 6);
        return copy;
    }
    return NULL;
}

static void store_winhttp_header_text(HINTERNET request, DWORD query, char **slot) {
    DWORD size = 0;
    if (WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX, WINHTTP_NO_OUTPUT_BUFFER, &size, WINHTTP_NO_HEADER_INDEX) ||
        GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
        replace_cstring(slot, "");
        return;
    }

    wchar_t *wide_text = (wchar_t *)malloc(size);
    if (wide_text == NULL) {
        replace_cstring(slot, "");
        return;
    }
    if (!WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX, wide_text, &size, WINHTTP_NO_HEADER_INDEX)) {
        free(wide_text);
        replace_cstring(slot, "");
        return;
    }

    int needed = WideCharToMultiByte(CP_UTF8, 0, wide_text, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) {
        free(wide_text);
        replace_cstring(slot, "");
        return;
    }
    char *utf8 = (char *)malloc((size_t)needed);
    if (utf8 == NULL) {
        free(wide_text);
        replace_cstring(slot, "");
        return;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide_text, -1, utf8, needed, NULL, NULL) <= 0) {
        free(utf8);
        free(wide_text);
        replace_cstring(slot, "");
        return;
    }

    free(wide_text);
    free(*slot);
    *slot = utf8;
}

static char *shell_capture_text(const char *command) {
    FILE *pipe = _popen(command, "r");
    if (pipe == NULL) {
        return NULL;
    }
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    char chunk[256];
    while (fgets(chunk, sizeof(chunk), pipe) != NULL) {
        size_t length = strlen(chunk);
        if (!append_buffer_data(&buffer, chunk, length)) {
            _pclose(pipe);
            free(buffer.items);
            return NULL;
        }
    }
    _pclose(pipe);
    if (buffer.items == NULL) {
        return duplicate_cstring("");
    }
    return buffer.items;
}

static char *wide_to_utf8_length(const wchar_t *text, size_t length) {
    int needed;
    char *utf8;
    if (text == NULL) {
        return duplicate_cstring("");
    }
    needed = WideCharToMultiByte(CP_UTF8, 0, text, (int)length, NULL, 0, NULL, NULL);
    if (needed <= 0) {
        return duplicate_cstring("");
    }
    utf8 = (char *)malloc((size_t)needed + 1);
    if (utf8 == NULL) {
        return duplicate_cstring("");
    }
    if (WideCharToMultiByte(CP_UTF8, 0, text, (int)length, utf8, needed, NULL, NULL) <= 0) {
        free(utf8);
        return duplicate_cstring("");
    }
    utf8[needed] = '\0';
    return utf8;
}

static bool ensure_http_api_server(void) {
    if (!g_http_api_initialized) {
        HTTPAPI_VERSION version = HTTPAPI_VERSION_2;
        if (HttpInitialize(version, HTTP_INITIALIZE_SERVER, NULL) != NO_ERROR) {
            return false;
        }
        g_http_api_initialized = true;
    }
    return true;
}

static bool ensure_persistent_server_capacity(size_t needed) {
    if (g_persistent_server_capacity >= needed) {
        return true;
    }
    size_t next = g_persistent_server_capacity == 0 ? 4 : g_persistent_server_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    PersistentWebServer *items = (PersistentWebServer *)realloc(g_persistent_servers, next * sizeof(PersistentWebServer));
    if (items == NULL) {
        return false;
    }
    for (size_t index = g_persistent_server_capacity; index < next; ++index) {
        memset(&items[index], 0, sizeof(items[index]));
    }
    g_persistent_servers = items;
    g_persistent_server_capacity = next;
    return true;
}

static PersistentWebServer *find_persistent_server(int64_t handle) {
    if (handle <= 0 || (size_t)handle > g_persistent_server_count) {
        return NULL;
    }
    PersistentWebServer *server = &g_persistent_servers[(size_t)handle - 1];
    return server->active ? server : NULL;
}

static void reset_persistent_request_state(PersistentWebServer *server) {
    server->pending_request_id = 0;
    server->has_pending_request = false;
    replace_cstring(&server->last_method, "");
    replace_cstring(&server->last_path, "");
    replace_cstring(&server->last_query, "");
    replace_cstring(&server->last_body, "");
    replace_cstring(&server->last_headers, "");
    replace_cstring(&server->last_remote_address, "");
}

static void reset_persistent_response_state(PersistentWebServer *server) {
    server->status_code = 200;
    replace_cstring(&server->status_text, "OK");
    clear_string_buffer(&server->response_headers);
}

static void free_rate_limit_entries(PersistentWebServer *server) {
    for (size_t index = 0; index < server->rate_entry_count; ++index) {
        free(server->rate_entries[index].remote_address);
    }
    free(server->rate_entries);
    server->rate_entries = NULL;
    server->rate_entry_count = 0;
    server->rate_entry_capacity = 0;
}

static void close_persistent_server(PersistentWebServer *server) {
    if (server == NULL) {
        return;
    }
    if (g_last_active_server == server) {
        g_last_active_server = NULL;
    }
    if (g_persistent_servers != NULL) {
        size_t index = (size_t)(server - g_persistent_servers);
        if ((int64_t)(index + 1) == g_last_one_shot_server) {
            g_last_one_shot_server = 0;
        }
    }
    if (server->url_group_id != 0) {
        HttpCloseUrlGroup(server->url_group_id);
        server->url_group_id = 0;
    }
    if (server->request_queue != NULL) {
        CloseHandle(server->request_queue);
        server->request_queue = NULL;
    }
    if (server->session_id != 0) {
        HttpCloseServerSession(server->session_id);
        server->session_id = 0;
    }
    free(server->prefix);
    free(server->last_method);
    free(server->last_path);
    free(server->last_query);
    free(server->last_body);
    free(server->last_headers);
    free(server->last_remote_address);
    free(server->status_text);
    free(server->response_headers.items);
    free_rate_limit_entries(server);
    memset(server, 0, sizeof(*server));
}

static const char *http_known_header_name(HTTP_HEADER_ID id) {
    switch (id) {
        case HttpHeaderCacheControl: return "Cache-Control";
        case HttpHeaderConnection: return "Connection";
        case HttpHeaderDate: return "Date";
        case HttpHeaderKeepAlive: return "Keep-Alive";
        case HttpHeaderPragma: return "Pragma";
        case HttpHeaderTrailer: return "Trailer";
        case HttpHeaderTransferEncoding: return "Transfer-Encoding";
        case HttpHeaderUpgrade: return "Upgrade";
        case HttpHeaderVia: return "Via";
        case HttpHeaderWarning: return "Warning";
        case HttpHeaderAllow: return "Allow";
        case HttpHeaderContentLength: return "Content-Length";
        case HttpHeaderContentType: return "Content-Type";
        case HttpHeaderContentEncoding: return "Content-Encoding";
        case HttpHeaderContentLanguage: return "Content-Language";
        case HttpHeaderContentLocation: return "Content-Location";
        case HttpHeaderContentMd5: return "Content-MD5";
        case HttpHeaderContentRange: return "Content-Range";
        case HttpHeaderExpires: return "Expires";
        case HttpHeaderLastModified: return "Last-Modified";
        case HttpHeaderAccept: return "Accept";
        case HttpHeaderAcceptCharset: return "Accept-Charset";
        case HttpHeaderAcceptEncoding: return "Accept-Encoding";
        case HttpHeaderAcceptLanguage: return "Accept-Language";
        case HttpHeaderAuthorization: return "Authorization";
        case HttpHeaderCookie: return "Cookie";
        case HttpHeaderExpect: return "Expect";
        case HttpHeaderFrom: return "From";
        case HttpHeaderHost: return "Host";
        case HttpHeaderIfMatch: return "If-Match";
        case HttpHeaderIfModifiedSince: return "If-Modified-Since";
        case HttpHeaderIfNoneMatch: return "If-None-Match";
        case HttpHeaderIfRange: return "If-Range";
        case HttpHeaderIfUnmodifiedSince: return "If-Unmodified-Since";
        case HttpHeaderMaxForwards: return "Max-Forwards";
        case HttpHeaderProxyAuthorization: return "Proxy-Authorization";
        case HttpHeaderReferer: return "Referer";
        case HttpHeaderRange: return "Range";
        case HttpHeaderTe: return "TE";
        case HttpHeaderTranslate: return "Translate";
        case HttpHeaderUserAgent: return "User-Agent";
        default: return NULL;
    }
}

static char *collect_http_request_headers_text(const HTTP_REQUEST *request) {
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));

    for (int index = 0; index < HttpHeaderRequestMaximum; ++index) {
        const HTTP_KNOWN_HEADER *header = &request->Headers.KnownHeaders[index];
        const char *name = http_known_header_name((HTTP_HEADER_ID)index);
        if (name == NULL || header->pRawValue == NULL || header->RawValueLength == 0) {
            continue;
        }
        if (!append_buffer_data(&buffer, name, strlen(name)) ||
            !append_buffer_data(&buffer, ": ", 2) ||
            !append_buffer_data(&buffer, header->pRawValue, header->RawValueLength) ||
            !append_buffer_data(&buffer, "\r\n", 2)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
    }

    for (USHORT index = 0; index < request->Headers.UnknownHeaderCount; ++index) {
        const HTTP_UNKNOWN_HEADER *header = &request->Headers.pUnknownHeaders[index];
        if (!append_buffer_data(&buffer, header->pName, header->NameLength) ||
            !append_buffer_data(&buffer, ": ", 2) ||
            !append_buffer_data(&buffer, header->pRawValue, header->RawValueLength) ||
            !append_buffer_data(&buffer, "\r\n", 2)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
    }

    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

static char *sockaddr_to_text(const SOCKADDR *address) {
    char host[INET6_ADDRSTRLEN];
    DWORD host_length = sizeof(host);
    if (address == NULL) {
        return duplicate_cstring("");
    }
    if (WSAAddressToStringA((LPSOCKADDR)address,
                            (DWORD)((address->sa_family == AF_INET6) ? sizeof(SOCKADDR_IN6) : sizeof(SOCKADDR_IN)),
                            NULL,
                            host,
                            &host_length) != 0) {
        return duplicate_cstring("");
    }
    return duplicate_cstring(host);
}

static char *http_verb_to_text(const HTTP_REQUEST *request) {
    switch (request->Verb) {
        case HttpVerbGET: return duplicate_cstring("GET");
        case HttpVerbPOST: return duplicate_cstring("POST");
        case HttpVerbPUT: return duplicate_cstring("PUT");
        case HttpVerbDELETE: return duplicate_cstring("DELETE");
        case HttpVerbHEAD: return duplicate_cstring("HEAD");
        case HttpVerbOPTIONS: return duplicate_cstring("OPTIONS");
        case HttpVerbTRACE: return duplicate_cstring("TRACE");
        case HttpVerbCONNECT: return duplicate_cstring("CONNECT");
        default:
            if (request->Verb == HttpVerbUnknown && request->pUnknownVerb != NULL && request->UnknownVerbLength > 0) {
                return copy_range(request->pUnknownVerb, request->UnknownVerbLength);
            }
            return duplicate_cstring("GET");
    }
}

static char *read_http_request_body(HANDLE queue, HTTP_REQUEST_ID request_id) {
    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        char chunk[4096];
        ULONG read = 0;
        ULONG status = HttpReceiveRequestEntityBody(queue, request_id, 0, chunk, sizeof(chunk), &read, NULL);
        if (status == NO_ERROR) {
            if (read == 0) {
                break;
            }
            if (!append_buffer_data(&buffer, chunk, read)) {
                free(buffer.items);
                return duplicate_cstring("");
            }
        } else if (status == ERROR_HANDLE_EOF) {
            break;
        } else if (status == ERROR_MORE_DATA) {
            if (!append_buffer_data(&buffer, chunk, read)) {
                free(buffer.items);
                return duplicate_cstring("");
            }
        } else {
            free(buffer.items);
            return duplicate_cstring("");
        }
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

static bool ensure_rate_limit_entries(PersistentWebServer *server, size_t needed) {
    if (server->rate_entry_capacity >= needed) {
        return true;
    }
    size_t next = server->rate_entry_capacity == 0 ? 16 : server->rate_entry_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    RateLimitEntry *items = (RateLimitEntry *)realloc(server->rate_entries, next * sizeof(RateLimitEntry));
    if (items == NULL) {
        return false;
    }
    for (size_t index = server->rate_entry_capacity; index < next; ++index) {
        memset(&items[index], 0, sizeof(items[index]));
    }
    server->rate_entries = items;
    server->rate_entry_capacity = next;
    return true;
}

static bool rate_limit_allows(PersistentWebServer *server, const char *remote_address) {
    if (!server->rate_limit_enabled || remote_address == NULL || remote_address[0] == '\0') {
        return true;
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG window_ms = (ULONGLONG)(server->rate_limit_window_seconds <= 0 ? 1 : server->rate_limit_window_seconds) * 1000ULL;

    for (size_t index = 0; index < server->rate_entry_count; ++index) {
        RateLimitEntry *entry = &server->rate_entries[index];
        if (entry->remote_address != NULL && strcmp(entry->remote_address, remote_address) == 0) {
            if (now - entry->window_started_ms >= window_ms) {
                entry->window_started_ms = now;
                entry->count = 0;
            }
            if (entry->count >= server->rate_limit_max_requests) {
                return false;
            }
            entry->count += 1;
            return true;
        }
    }

    if (!ensure_rate_limit_entries(server, server->rate_entry_count + 1)) {
        return false;
    }
    server->rate_entries[server->rate_entry_count].remote_address = duplicate_cstring(remote_address);
    server->rate_entries[server->rate_entry_count].window_started_ms = now;
    server->rate_entries[server->rate_entry_count].count = 1;
    server->rate_entry_count += 1;
    return true;
}

static bool http_send_simple_response(HANDLE queue,
                                      HTTP_REQUEST_ID request_id,
                                      USHORT status_code,
                                      const char *reason,
                                      const char *content_type,
                                      const char *body) {
    HTTP_RESPONSE response;
    HTTP_DATA_CHUNK chunk;
    char content_length[32];
    const char *safe_body = body != NULL ? body : "";
    const char *safe_reason = reason != NULL ? reason : "OK";
    const char *safe_type = content_type != NULL ? content_type : "text/plain; charset=utf-8";
    ULONG bytes_sent = 0;
    memset(&response, 0, sizeof(response));
    memset(&chunk, 0, sizeof(chunk));
    snprintf(content_length, sizeof(content_length), "%zu", strlen(safe_body));
    response.StatusCode = status_code;
    response.pReason = safe_reason;
    response.ReasonLength = (USHORT)strlen(safe_reason);
    response.Headers.KnownHeaders[HttpHeaderContentType].pRawValue = safe_type;
    response.Headers.KnownHeaders[HttpHeaderContentType].RawValueLength = (USHORT)strlen(safe_type);
    response.Headers.KnownHeaders[HttpHeaderContentLength].pRawValue = content_length;
    response.Headers.KnownHeaders[HttpHeaderContentLength].RawValueLength = (USHORT)strlen(content_length);
    if (safe_body[0] != '\0') {
        chunk.DataChunkType = HttpDataChunkFromMemory;
        chunk.FromMemory.pBuffer = (PVOID)safe_body;
        chunk.FromMemory.BufferLength = (ULONG)strlen(safe_body);
        response.EntityChunkCount = 1;
        response.pEntityChunks = &chunk;
    }
    return HttpSendHttpResponse(queue, request_id, 0, &response, NULL, &bytes_sent, NULL, 0, NULL, NULL) == NO_ERROR;
}

static bool http_send_bound_response(PersistentWebServer *server, HTTP_REQUEST_ID request_id, const char *body) {
    HTTP_RESPONSE response;
    HTTP_DATA_CHUNK chunk;
    char content_length[32];
    const char *safe_body = body != NULL ? body : "";
    const char *reason = (server->status_text != NULL && server->status_text[0] != '\0') ? server->status_text : "OK";
    HTTP_UNKNOWN_HEADER *unknown_headers = NULL;
    USHORT unknown_count = 0;
    char *headers_copy = duplicate_cstring(server->response_headers.items != NULL ? server->response_headers.items : "");
    char *content_type = NULL;
    char *cursor;
    ULONG bytes_sent = 0;

    memset(&response, 0, sizeof(response));
    memset(&chunk, 0, sizeof(chunk));
    snprintf(content_length, sizeof(content_length), "%zu", strlen(safe_body));

    if (headers_copy != NULL && headers_copy[0] != '\0') {
        size_t line_count = 0;
        size_t headers_length = strlen(headers_copy);
        for (size_t index = 0; index + 1 < headers_length; ++index) {
            if (headers_copy[index] == '\r' && headers_copy[index + 1] == '\n') {
                line_count += 1;
            }
        }
        if (line_count > 0) {
            unknown_headers = (HTTP_UNKNOWN_HEADER *)calloc(line_count, sizeof(HTTP_UNKNOWN_HEADER));
            if (unknown_headers == NULL) {
                free(headers_copy);
                return false;
            }
        }
        cursor = headers_copy;
        while (cursor != NULL && *cursor != '\0') {
            char *line_end = strstr(cursor, "\r\n");
            char *colon;
            if (line_end == NULL) {
                break;
            }
            *line_end = '\0';
            colon = strchr(cursor, ':');
            if (colon != NULL) {
                *colon = '\0';
                char *value = colon + 1;
                while (*value == ' ' || *value == '\t') {
                    value += 1;
                }
                if (_stricmp(cursor, "Content-Type") == 0) {
                    content_type = value;
                } else {
                    unknown_headers[unknown_count].pName = cursor;
                    unknown_headers[unknown_count].NameLength = (USHORT)strlen(cursor);
                    unknown_headers[unknown_count].pRawValue = value;
                    unknown_headers[unknown_count].RawValueLength = (USHORT)strlen(value);
                    unknown_count += 1;
                }
            }
            cursor = line_end + 2;
        }
    }

    response.StatusCode = (USHORT)(server->status_code <= 0 ? 200 : server->status_code);
    response.pReason = reason;
    response.ReasonLength = (USHORT)strlen(reason);
    response.Headers.KnownHeaders[HttpHeaderContentType].pRawValue = content_type != NULL ? content_type : "text/plain; charset=utf-8";
    response.Headers.KnownHeaders[HttpHeaderContentType].RawValueLength = (USHORT)strlen(response.Headers.KnownHeaders[HttpHeaderContentType].pRawValue);
    response.Headers.KnownHeaders[HttpHeaderContentLength].pRawValue = content_length;
    response.Headers.KnownHeaders[HttpHeaderContentLength].RawValueLength = (USHORT)strlen(content_length);
    response.Headers.UnknownHeaderCount = unknown_count;
    response.Headers.pUnknownHeaders = unknown_headers;

    if (safe_body[0] != '\0') {
        chunk.DataChunkType = HttpDataChunkFromMemory;
        chunk.FromMemory.pBuffer = (PVOID)safe_body;
        chunk.FromMemory.BufferLength = (ULONG)strlen(safe_body);
        response.EntityChunkCount = 1;
        response.pEntityChunks = &chunk;
    }

    bool ok = HttpSendHttpResponse(server->request_queue, request_id, 0, &response, NULL, &bytes_sent, NULL, 0, NULL, NULL) == NO_ERROR;
    free(headers_copy);
    free(unknown_headers);
    return ok;
}

static int64_t bind_persistent_web_server(const char *prefix) {
    HTTPAPI_VERSION version = HTTPAPI_VERSION_2;
    PersistentWebServer *server;
    wchar_t *wide_prefix = NULL;
    ULONG status;
    HANDLE queue = NULL;
    HTTP_BINDING_INFO binding;

    if (!ensure_http_api_server() || !ensure_persistent_server_capacity(g_persistent_server_count + 1)) {
        return 0;
    }

    server = &g_persistent_servers[g_persistent_server_count];
    memset(server, 0, sizeof(*server));
    server->status_code = 200;
    server->status_text = duplicate_cstring("OK");
    server->prefix = duplicate_cstring(prefix != NULL ? prefix : "");
    if (server->status_text == NULL || server->prefix == NULL) {
        close_persistent_server(server);
        return 0;
    }

    wide_prefix = utf8_to_wide(prefix != NULL ? prefix : "");
    if (wide_prefix == NULL) {
        close_persistent_server(server);
        return 0;
    }

    status = HttpCreateServerSession(version, &server->session_id, 0);
    if (status != NO_ERROR) {
        free(wide_prefix);
        close_persistent_server(server);
        return 0;
    }
    status = HttpCreateUrlGroup(server->session_id, &server->url_group_id, 0);
    if (status != NO_ERROR) {
        free(wide_prefix);
        close_persistent_server(server);
        return 0;
    }
    status = HttpCreateRequestQueue(version, NULL, NULL, 0, &queue);
    if (status != NO_ERROR) {
        free(wide_prefix);
        close_persistent_server(server);
        return 0;
    }
    server->request_queue = queue;
    status = HttpAddUrlToUrlGroup(server->url_group_id, wide_prefix, 0, 0);
    free(wide_prefix);
    if (status != NO_ERROR) {
        close_persistent_server(server);
        return 0;
    }
    memset(&binding, 0, sizeof(binding));
    binding.Flags.Present = 1;
    binding.RequestQueueHandle = server->request_queue;
    status = HttpSetUrlGroupProperty(server->url_group_id, HttpServerBindingProperty, &binding, sizeof(binding));
    if (status != NO_ERROR) {
        close_persistent_server(server);
        return 0;
    }

    reset_persistent_request_state(server);
    reset_persistent_response_state(server);
    server->active = true;
    g_persistent_server_count += 1;
    return (int64_t)g_persistent_server_count;
}

static int64_t accept_persistent_web_once(int64_t port) {
    char prefix[128];
    snprintf(prefix, sizeof(prefix), "http://*:%lld/", (long long)port);
    int64_t handle = bind_persistent_web_server(prefix);
    if (handle == 0) {
        return 0;
    }
    PersistentWebServer *server = find_persistent_server(handle);
    if (server == NULL || !receive_persistent_web_request(server)) {
        close_persistent_server(server);
        return 0;
    }
    g_last_one_shot_server = handle;
    return handle;
}

static bool receive_persistent_web_request(PersistentWebServer *server) {
    ULONG size = 65536;
    HTTP_REQUEST *request = NULL;
    ULONG received = 0;

    if (server == NULL || !server->active) {
        return false;
    }

    for (;;) {
        request = (HTTP_REQUEST *)malloc(size);
        if (request == NULL) {
            return false;
        }
        memset(request, 0, size);
        ULONG status = HttpReceiveHttpRequest(server->request_queue, HTTP_NULL_ID, 0, request, size, &received, NULL);
        if (status == ERROR_MORE_DATA) {
            free(request);
            request = NULL;
            size = received;
            continue;
        }
        if (status != NO_ERROR) {
            free(request);
            return false;
        }

        char *method = http_verb_to_text(request);
        char *path = wide_to_utf8_length(request->CookedUrl.pAbsPath, request->CookedUrl.AbsPathLength / sizeof(WCHAR));
        char *query = wide_to_utf8_length(request->CookedUrl.pQueryString, request->CookedUrl.QueryStringLength / sizeof(WCHAR));
        char *headers = collect_http_request_headers_text(request);
        char *body = read_http_request_body(server->request_queue, request->RequestId);
        char *remote = sockaddr_to_text(request->Address.pRemoteAddress);

        if (remote != NULL && remote[0] == '\0') {
            free(remote);
            remote = duplicate_cstring("global");
        }

        if (method == NULL || path == NULL || query == NULL || headers == NULL || body == NULL || remote == NULL) {
            free(method);
            free(path);
            free(query);
            free(headers);
            free(body);
            free(remote);
            free(request);
            return false;
        }

        if (!rate_limit_allows(server, remote)) {
            http_send_simple_response(server->request_queue, request->RequestId, 429, "Too Many Requests", "text/plain; charset=utf-8", "Too Many Requests");
            free(method);
            free(path);
            free(query);
            free(headers);
            free(body);
            free(remote);
            free(request);
            continue;
        }

        reset_persistent_request_state(server);
        reset_persistent_response_state(server);
        replace_cstring(&server->last_method, method);
        replace_cstring(&server->last_path, path);
        replace_cstring(&server->last_query, query);
        replace_cstring(&server->last_headers, headers);
        replace_cstring(&server->last_body, body);
        replace_cstring(&server->last_remote_address, remote);
        server->pending_request_id = request->RequestId;
        server->has_pending_request = true;
        g_last_active_server = server;

        free(method);
        free(path);
        free(query);
        free(headers);
        free(body);
        free(remote);
        clear_string_buffer(&server->response_headers);
        free(request);
        return true;
    }
}

static bool reply_persistent_web_request(PersistentWebServer *server, const char *body) {
    bool ok;
    if (server == NULL || !server->active || !server->has_pending_request) {
        return false;
    }
    ok = http_send_bound_response(server, server->pending_request_id, body);
    server->pending_request_id = 0;
    server->has_pending_request = false;
    return ok;
}

static char *last_error_text_windows(void) {
    DWORD code = GetLastError();
    if (code == 0) {
        return duplicate_cstring("");
    }
    LPSTR message = NULL;
    DWORD flags = FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS;
    DWORD length = FormatMessageA(flags,
                                  NULL,
                                  code,
                                  MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
                                  (LPSTR)&message,
                                  0,
                                  NULL);
    if (length == 0 || message == NULL) {
        return duplicate_cstring("");
    }
    while (length > 0 && (message[length - 1] == '\r' || message[length - 1] == '\n')) {
        message[length - 1] = '\0';
        length -= 1;
    }
    char *copy = duplicate_cstring(message);
    LocalFree(message);
    return copy != NULL ? copy : duplicate_cstring("");
}

static char *crypto_hash_hex_windows(const wchar_t *algorithm_name, const char *text, size_t expected_size) {
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    DWORD object_length = 0;
    DWORD hash_length = 0;
    DWORD bytes_done = 0;
    PUCHAR object_buffer = NULL;
    unsigned char hash_buffer[64];
    char *result_text = NULL;

    if (BCryptOpenAlgorithmProvider(&algorithm, algorithm_name, NULL, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&object_length, sizeof(object_length), &bytes_done, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_length, sizeof(hash_length), &bytes_done, 0) < 0 ||
        hash_length != expected_size || hash_length > sizeof(hash_buffer)) {
        goto cleanup_crypto;
    }
    object_buffer = (PUCHAR)malloc(object_length);
    if (object_buffer == NULL ||
        BCryptCreateHash(algorithm, &hash, object_buffer, object_length, NULL, 0, 0) < 0 ||
        BCryptHashData(hash, (PUCHAR)text, (ULONG)strlen(text), 0) < 0 ||
        BCryptFinishHash(hash, hash_buffer, hash_length, 0) < 0) {
        goto cleanup_crypto;
    }
    result_text = bytes_to_hex_string(hash_buffer, hash_length);

cleanup_crypto:
    if (hash != NULL) {
        BCryptDestroyHash(hash);
    }
    if (algorithm != NULL) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    free(object_buffer);
    return result_text;
}

static char *http_request_windows(const char *method, const char *url, const char *body) {
    char *result_text = duplicate_cstring("");
    bool secure = false;
    char *normalized_url = normalize_url_scheme(url, &secure);
    const char *request_url = normalized_url != NULL ? normalized_url : url;

    reset_http_result_state();

    if (normalized_url == NULL) {
        secure = strncmp(url, "https://", 8) == 0;
    }

    wchar_t *wide_url = utf8_to_wide(request_url);
    wchar_t *wide_method = utf8_to_wide(method != NULL ? method : "GET");
    if (wide_url == NULL || wide_method == NULL) {
        free(result_text);
        free(wide_url);
        free(wide_method);
        free(normalized_url);
        return NULL;
    }

    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = (DWORD)-1;
    parts.dwHostNameLength = (DWORD)-1;
    parts.dwUrlPathLength = (DWORD)-1;
    parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts)) {
        free(result_text);
        free(wide_url);
        free(wide_method);
        free(normalized_url);
        return NULL;
    }

    wchar_t host[512];
    wchar_t path[2048];
    DWORD host_length = parts.dwHostNameLength;
    DWORD path_length = parts.dwUrlPathLength + parts.dwExtraInfoLength;
    if (host_length >= (DWORD)(sizeof(host) / sizeof(host[0])) ||
        path_length + 1 >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
        free(result_text);
        free(wide_url);
        free(wide_method);
        free(normalized_url);
        return NULL;
    }

    wmemcpy(host, parts.lpszHostName, host_length);
    host[host_length] = L'\0';
    wmemcpy(path, parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength > 0) {
        wmemcpy(path + parts.dwUrlPathLength, parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    path[path_length] = L'\0';

    HINTERNET session = WinHttpOpen(L"Abenojur/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    HINTERNET connect = NULL;
    HINTERNET request = NULL;
    wchar_t *wide_headers = NULL;
    if (session == NULL) {
        goto cleanup_http_request;
    }

    connect = WinHttpConnect(session, host, parts.nPort, 0);
    if (connect == NULL) {
        goto cleanup_http_request;
    }

    request = WinHttpOpenRequest(connect,
                                 wide_method,
                                 path,
                                 NULL,
                                 WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == NULL) {
        goto cleanup_http_request;
    }

    const char *header_text = g_http_request_headers.length > 0 ? g_http_request_headers.items : "Content-Type: text/plain; charset=utf-8\r\n";
    wide_headers = utf8_to_wide(header_text);
    if (wide_headers == NULL) {
        goto cleanup_http_request;
    }

    DWORD body_length = body != NULL ? (DWORD)strlen(body) : 0;
    if (!WinHttpSendRequest(request,
                            wide_headers,
                            (DWORD)-1,
                            body_length > 0 ? (LPVOID)body : WINHTTP_NO_REQUEST_DATA,
                            body_length,
                            body_length,
                            0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        goto cleanup_http_request;
    }

    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    WinHttpQueryHeaders(request,
                        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        &status_code,
                        &status_size,
                        WINHTTP_NO_HEADER_INDEX);
    g_last_http_status = (int64_t)status_code;
    store_winhttp_header_text(request, WINHTTP_QUERY_RAW_HEADERS_CRLF, &g_last_http_headers);
    store_winhttp_header_text(request, WINHTTP_QUERY_STATUS_TEXT, &g_last_http_status_text);

    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            free(buffer.items);
            goto cleanup_http_request;
        }
        if (available == 0) {
            free(result_text);
            result_text = buffer.items != NULL ? buffer.items : duplicate_cstring("");
            break;
        }
        char *chunk = (char *)malloc((size_t)available);
        if (chunk == NULL) {
            free(buffer.items);
            goto cleanup_http_request;
        }
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk, available, &read) || !append_buffer_data(&buffer, chunk, read)) {
            free(chunk);
            free(buffer.items);
            goto cleanup_http_request;
        }
        free(chunk);
    }

cleanup_http_request:
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connect != NULL) {
        WinHttpCloseHandle(connect);
    }
    if (session != NULL) {
        WinHttpCloseHandle(session);
    }
    free(wide_headers);
    free(wide_method);
    free(wide_url);
    free(normalized_url);
    return result_text;
}

static char *http_get_text_windows(const char *url, bool websocket, const char *send_text) {
    if (!websocket) {
        return http_request_windows("GET", url, NULL);
    }

    char *result_text = NULL;
    bool secure = false;
    char *normalized_url = normalize_url_scheme(url, &secure);
    const char *crack_url = normalized_url != NULL ? normalized_url : url;
    wchar_t *wide_url = utf8_to_wide(crack_url);
    if (wide_url == NULL) {
        free(normalized_url);
        return NULL;
    }

    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.dwSchemeLength = (DWORD)-1;
    parts.dwHostNameLength = (DWORD)-1;
    parts.dwUrlPathLength = (DWORD)-1;
    parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts)) {
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    HINTERNET session = WinHttpOpen(L"Abenojur/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    if (session == NULL) {
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    wchar_t host[512];
    wchar_t path[2048];
    DWORD host_length = parts.dwHostNameLength;
    DWORD path_length = parts.dwUrlPathLength + parts.dwExtraInfoLength;
    if (host_length >= (DWORD)(sizeof(host) / sizeof(host[0])) ||
        path_length + 1 >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }
    wcsncpy(host, parts.lpszHostName, host_length);
    host[host_length] = L'\0';
    wcsncpy(path, parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength > 0) {
        wcsncpy(path + parts.dwUrlPathLength, parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    path[path_length] = L'\0';

    HINTERNET connect = WinHttpConnect(session, host, parts.nPort, 0);
    if (connect == NULL) {
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    DWORD flags = secure ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request == NULL) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    HINTERNET socket = WinHttpWebSocketCompleteUpgrade(request, 0);
    WinHttpCloseHandle(request);
    if (socket == NULL) {
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    DWORD send_length = (DWORD)strlen(send_text != NULL ? send_text : "");
    if (WinHttpWebSocketSend(socket,
                             WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                             (PVOID)(send_text != NULL ? send_text : ""),
                             send_length) != ERROR_SUCCESS) {
        WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
        WinHttpCloseHandle(socket);
        WinHttpCloseHandle(connect);
        WinHttpCloseHandle(session);
        free(wide_url);
        free(normalized_url);
        return NULL;
    }

    StringBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        char chunk[512];
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE buffer_type = WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
        DWORD status = WinHttpWebSocketReceive(socket, chunk, sizeof(chunk), &read, &buffer_type);
        if (status != ERROR_SUCCESS) {
            free(buffer.items);
            WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
            WinHttpCloseHandle(socket);
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            free(wide_url);
            free(normalized_url);
            return NULL;
        }
        if (buffer_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            break;
        }
        if (!append_buffer_data(&buffer, chunk, read)) {
            free(buffer.items);
            WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
            WinHttpCloseHandle(socket);
            WinHttpCloseHandle(connect);
            WinHttpCloseHandle(session);
            free(wide_url);
            free(normalized_url);
            return NULL;
        }
        if (buffer_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            buffer_type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            break;
        }
    }

    if (buffer.items == NULL) {
        buffer.items = duplicate_cstring("");
    }
    result_text = buffer.items;
    WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
    WinHttpCloseHandle(socket);
    WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    free(wide_url);
    free(normalized_url);
    return result_text;
}

static bool serve_text_once_windows(int64_t port, const char *body) {
    if (!ensure_winsock()) {
        return false;
    }
    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        return false;
    }

    BOOL reuse = 1;
    setsockopt(listener, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof(reuse));

    struct sockaddr_in address;
    memset(&address, 0, sizeof(address));
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_ANY);
    address.sin_port = htons((u_short)port);

    if (bind(listener, (struct sockaddr *)&address, sizeof(address)) == SOCKET_ERROR ||
        listen(listener, 1) == SOCKET_ERROR) {
        closesocket(listener);
        return false;
    }

    SOCKET client = accept(listener, NULL, NULL);
    if (client == INVALID_SOCKET) {
        closesocket(listener);
        return false;
    }

    char request[1024];
    recv(client, request, sizeof(request), 0);

    char header[256];
    int header_length = snprintf(header,
                                 sizeof(header),
                                 "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                                 strlen(body));
    bool ok = header_length > 0 &&
              send(client, header, header_length, 0) != SOCKET_ERROR &&
              send(client, body, (int)strlen(body), 0) != SOCKET_ERROR;

    closesocket(client);
    closesocket(listener);
    return ok;
}
#endif

static bool require_kind(Value value, ValueKind kind, Diagnostic *diagnostic, Token token, const char *message) {
    if (value.kind == kind) {
        return true;
    }
    return fail_at(diagnostic, token, message);
}

static int find_record_field_index(const RecordType *record_type, Token name) {
    for (size_t index = 0; index < record_type->field_count; ++index) {
        if (strlen(record_type->field_names[index]) == name.length &&
            strncmp(record_type->field_names[index], name.start, name.length) == 0) {
            return (int)index;
        }
    }
    return -1;
}

static int find_choice_variant_index(const ChoiceType *choice_type, Token name) {
    for (size_t index = 0; index < choice_type->variant_count; ++index) {
        if (strlen(choice_type->variant_names[index]) == name.length &&
            strncmp(choice_type->variant_names[index], name.start, name.length) == 0) {
            return (int)index;
        }
    }
    return -1;
}

static ChoiceType *create_choice_type(Token name, ChoiceVariant *variants, size_t variant_count) {
    ChoiceType *choice_type = (ChoiceType *)calloc(1, sizeof(ChoiceType));
    if (choice_type == NULL) {
        return NULL;
    }
    choice_type->name = duplicate_token(name);
    choice_type->variant_count = variant_count;
    if (variant_count > 0) {
        choice_type->variant_names = (char **)calloc(variant_count, sizeof(char *));
        choice_type->variant_values = (int64_t *)calloc(variant_count, sizeof(int64_t));
        if (choice_type->variant_names == NULL || choice_type->variant_values == NULL) {
            free(choice_type->variant_names);
            free(choice_type->variant_values);
            free(choice_type->name);
            free(choice_type);
            return NULL;
        }
        for (size_t index = 0; index < variant_count; ++index) {
            choice_type->variant_names[index] = duplicate_token(variants[index].name);
            choice_type->variant_values[index] = variants[index].value;
            if (choice_type->variant_names[index] == NULL) {
                for (size_t inner = 0; inner < index; ++inner) {
                    free(choice_type->variant_names[inner]);
                }
                free(choice_type->variant_names);
                free(choice_type->variant_values);
                free(choice_type->name);
                free(choice_type);
                return NULL;
            }
        }
    }
    return choice_type;
}

static RecordType *create_record_type(Token name, Token *fields, size_t field_count) {
    RecordType *record_type = (RecordType *)calloc(1, sizeof(RecordType));
    if (record_type == NULL) {
        return NULL;
    }
    record_type->name = duplicate_token(name);
    record_type->field_count = field_count;
    if (field_count > 0) {
        record_type->field_names = (char **)calloc(field_count, sizeof(char *));
        if (record_type->field_names == NULL) {
            free(record_type->name);
            free(record_type);
            return NULL;
        }
        for (size_t index = 0; index < field_count; ++index) {
            record_type->field_names[index] = duplicate_token(fields[index]);
            if (record_type->field_names[index] == NULL) {
                for (size_t inner = 0; inner < index; ++inner) {
                    free(record_type->field_names[inner]);
                }
                free(record_type->field_names);
                free(record_type->name);
                free(record_type);
                return NULL;
            }
        }
    }
    return record_type;
}

static Value *resolve_lvalue(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    if (expr->kind == EXPR_VARIABLE) {
        char *name = duplicate_token(expr->as.variable.name);
        if (name == NULL) {
            *ok = fail_at(diagnostic, expr->token, "failed to read name");
            return NULL;
        }
        Binding *binding = find_binding(environment, name);
        free(name);
        if (binding == NULL) {
            *ok = fail_at(diagnostic, expr->token, "unknown name");
            return NULL;
        }
        if (binding->locked) {
            *ok = fail_at(diagnostic, expr->token, "locked variable cannot be changed");
            return NULL;
        }
        return &binding->value;
    }
    if (expr->kind == EXPR_FIELD) {
        Value *target = resolve_lvalue(environment, expr->as.field.target, diagnostic, ok);
        if (!*ok) {
            return NULL;
        }
        if (target->kind != VALUE_RECORD_INSTANCE) {
            *ok = fail_at(diagnostic, expr->token, "field target is not a record");
            return NULL;
        }
        int field_index = find_record_field_index(target->as.record_instance->type, expr->as.field.name);
        if (field_index < 0) {
            *ok = fail_at(diagnostic, expr->token, "unknown record field");
            return NULL;
        }
        return &target->as.record_instance->fields[field_index];
    }
    *ok = fail_at(diagnostic, expr->token, "invalid change target");
    return NULL;
}

static Value evaluate_expr(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok);
static ExecResult execute_stmt(Environment *environment, Stmt *stmt, Diagnostic *diagnostic);

static bool argument_count_is(Expr *expr, size_t expected, Diagnostic *diagnostic, bool *ok, const char *name) {
    if (expr->as.call.arguments.count == expected) {
        return true;
    }
    *ok = fail_builtin(diagnostic, expr->token, name, "wrong number of arguments");
    return false;
}

static Value evaluate_builtin_call(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok, bool *handled) {
    *handled = false;
    if (expr->as.call.callee->kind != EXPR_VARIABLE) {
        return make_nothing();
    }

    Token name = expr->as.call.callee->as.variable.name;

    if (token_matches(name, "size_of")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "size_of")) {
            return make_nothing();
        }
        Value input = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value result = make_nothing();
        if (input.kind == VALUE_ARRAY) {
            result = make_number((int64_t)input.as.array.count);
        } else if (input.kind == VALUE_STRING) {
            result = make_number((int64_t)strlen(input.as.string));
        } else if (input.kind == VALUE_RECORD_INSTANCE) {
            result = make_number((int64_t)input.as.record_instance->type->field_count);
        } else {
            free_runtime_value(input);
            *ok = fail_builtin(diagnostic, expr->token, "size_of", "supports arrays, strings, and records");
            return make_nothing();
        }
        free_runtime_value(input);
        return result;
    }

    if (token_matches(name, "input")) {
        *handled = true;
        if (!argument_count_is(expr, 0, diagnostic, ok, "input")) {
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = read_input_line();
        if (result.as.string == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "input", "failed to read stdin");
            return make_nothing();
        }
        return result;
    }

    if (token_matches(name, "args_count")) {
        *handled = true;
        if (!argument_count_is(expr, 0, diagnostic, ok, "args_count")) {
            return make_nothing();
        }
        return make_number(g_process_argc > 0 ? g_process_argc - 1 : 0);
    }

    if (token_matches(name, "arg_at")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "arg_at")) {
            return make_nothing();
        }
        Value index = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (index.kind != VALUE_NUMBER) {
            free_runtime_value(index);
            *ok = fail_builtin(diagnostic, expr->token, "arg_at", "needs a numeric argument index");
            return make_nothing();
        }

        Value result = make_nothing();
        result.kind = VALUE_STRING;
        if (index.as.number >= 0 &&
            g_process_argv != NULL &&
            g_process_argc > 0 &&
            index.as.number < (g_process_argc - 1) &&
            g_process_argv[index.as.number + 1] != NULL) {
            result.as.string = duplicate_cstring(g_process_argv[index.as.number + 1]);
        } else {
            result.as.string = duplicate_cstring("");
        }
        free_runtime_value(index);
        if (result.as.string == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "arg_at", "failed to copy program argument text");
            return make_nothing();
        }
        return result;
    }

    if (token_matches(name, "task_done")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "task_done")) {
            return make_nothing();
        }
        return builtin_task_done(environment, expr, diagnostic, ok);
    }

    if (token_matches(name, "task_wait")) {
        *handled = true;
        if (!argument_count_is(expr, 2, diagnostic, ok, "task_wait")) {
            return make_nothing();
        }
        return builtin_task_wait(environment, expr, diagnostic, ok);
    }

    if (token_matches(name, "task_error")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "task_error")) {
            return make_nothing();
        }
        return builtin_task_error(environment, expr, diagnostic, ok);
    }

    if (token_matches(name, "await_number")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "await_number")) {
            return make_nothing();
        }
        return await_async_task(environment, expr, "await_number", VALUE_NUMBER, diagnostic, ok);
    }

    if (token_matches(name, "await_bool")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "await_bool")) {
            return make_nothing();
        }
        return await_async_task(environment, expr, "await_bool", VALUE_BOOL, diagnostic, ok);
    }

    if (token_matches(name, "await_text")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "await_text")) {
            return make_nothing();
        }
        return await_async_task(environment, expr, "await_text", VALUE_STRING, diagnostic, ok);
    }

    if (token_matches(name, "await_done")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "await_done")) {
            return make_nothing();
        }
        return await_async_task(environment, expr, "await_done", VALUE_NOTHING, diagnostic, ok);
    }

    if (token_matches(name, "to_text")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "to_text")) {
            return make_nothing();
        }
        Value input = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        char *text = value_to_text(input);
        free_runtime_value(input);
        if (text == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "to_text", "failed to format value");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = text;
        return result;
    }

    if (token_matches(name, "file_exists")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "file_exists")) {
            return make_nothing();
        }
        Value path = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(path, VALUE_STRING, diagnostic, expr->token, "file_exists needs a text path")) {
            free_runtime_value(path);
            *ok = false;
            return make_nothing();
        }
        bool exists = path_exists(path.as.string);
        free_runtime_value(path);
        return make_bool(exists);
    }

    if (token_matches(name, "read_text")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "read_text")) {
            return make_nothing();
        }
        Value path = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(path, VALUE_STRING, diagnostic, expr->token, "read_text needs a text path")) {
            free_runtime_value(path);
            *ok = false;
            return make_nothing();
        }
        char *text = NULL;
        bool read_ok = read_all_text_file(path.as.string, &text);
        free_runtime_value(path);
        if (!read_ok || text == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "read_text", "failed to read file");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = text;
        return result;
    }

    if (token_matches(name, "write_text") || token_matches(name, "append_text")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "write_text") ? "write_text" : "append_text";
        if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value path = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(path);
            return make_nothing();
        }
        if (!require_kind(path, VALUE_STRING, diagnostic, expr->token, "path must be text") ||
            !require_kind(text, VALUE_STRING, diagnostic, expr->token, "text must be text")) {
            free_runtime_value(path);
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
        bool write_ok = write_all_text_file(path.as.string, text.as.string, token_matches(name, "append_text"));
        free_runtime_value(path);
        free_runtime_value(text);
        return make_bool(write_ok);
    }

    if (token_matches(name, "delete_file") || token_matches(name, "make_dir") ||
        token_matches(name, "dir_exists") || token_matches(name, "file_size") ||
        token_matches(name, "set_current_dir")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "delete_file") ? "delete_file"
                                   : token_matches(name, "make_dir") ? "make_dir"
                                   : token_matches(name, "dir_exists") ? "dir_exists"
                                   : token_matches(name, "file_size") ? "file_size"
                                                                      : "set_current_dir";
        if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value path = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(path, VALUE_STRING, diagnostic, expr->token, "filesystem builtin needs a text path")) {
            free_runtime_value(path);
            *ok = false;
            return make_nothing();
        }
#ifdef _WIN32
        Value result = make_nothing();
        if (token_matches(name, "delete_file")) {
            result = make_bool(DeleteFileA(path.as.string) ? true : false);
        } else if (token_matches(name, "make_dir")) {
            result = make_bool(CreateDirectoryA(path.as.string, NULL) || GetLastError() == ERROR_ALREADY_EXISTS);
        } else if (token_matches(name, "dir_exists")) {
            DWORD attributes = GetFileAttributesA(path.as.string);
            result = make_bool(attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0);
        } else if (token_matches(name, "file_size")) {
            WIN32_FILE_ATTRIBUTE_DATA info;
            if (!GetFileAttributesExA(path.as.string, GetFileExInfoStandard, &info) ||
                (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
                result = make_number(-1);
            } else {
                ULARGE_INTEGER size;
                size.LowPart = info.nFileSizeLow;
                size.HighPart = info.nFileSizeHigh;
                result = make_number((int64_t)size.QuadPart);
            }
        } else {
            result = make_bool(SetCurrentDirectoryA(path.as.string) ? true : false);
        }
        free_runtime_value(path);
        return result;
#else
        free_runtime_value(path);
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "copy_file") || token_matches(name, "move_file")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "copy_file") ? "copy_file" : "move_file";
        if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value source = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value target = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(source);
            return make_nothing();
        }
        if (!require_kind(source, VALUE_STRING, diagnostic, expr->token, "copy/move source needs a text path") ||
            !require_kind(target, VALUE_STRING, diagnostic, expr->token, "copy/move target needs a text path")) {
            free_runtime_value(source);
            free_runtime_value(target);
            *ok = false;
            return make_nothing();
        }
#ifdef _WIN32
        bool file_ok = token_matches(name, "copy_file")
                           ? (CopyFileA(source.as.string, target.as.string, FALSE) ? true : false)
                           : (MoveFileExA(source.as.string, target.as.string, MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) ? true : false);
        free_runtime_value(source);
        free_runtime_value(target);
        return make_bool(file_ok);
#else
        free_runtime_value(source);
        free_runtime_value(target);
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "current_dir")) {
        *handled = true;
        if (!argument_count_is(expr, 0, diagnostic, ok, "current_dir")) {
            return make_nothing();
        }
#ifdef _WIN32
        DWORD needed = GetCurrentDirectoryA(0, NULL);
        if (needed == 0) {
            *ok = fail_builtin(diagnostic, expr->token, "current_dir", "failed to read current directory");
            return make_nothing();
        }
        char *buffer = (char *)malloc((size_t)needed);
        if (buffer == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "current_dir", "allocation failed");
            return make_nothing();
        }
        if (GetCurrentDirectoryA(needed, buffer) == 0) {
            free(buffer);
            *ok = fail_builtin(diagnostic, expr->token, "current_dir", "failed to read current directory");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = buffer;
        return result;
#else
        *ok = fail_builtin(diagnostic, expr->token, "current_dir", "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "text_upper") || token_matches(name, "text_lower")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "text_upper") ? "text_upper" : "text_lower";
        if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "text conversion needs a text value")) {
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
        char *converted = make_upper_lower_copy(text.as.string, token_matches(name, "text_upper"));
        free_runtime_value(text);
        if (converted == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = converted;
        return result;
    }

    if (token_matches(name, "text_contains") || token_matches(name, "text_starts_with") ||
        token_matches(name, "text_ends_with") || token_matches(name, "text_find")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "text_contains")   ? "text_contains"
                                   : token_matches(name, "text_starts_with") ? "text_starts_with"
                                   : token_matches(name, "text_ends_with")   ? "text_ends_with"
                                                                              : "text_find";
        if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value piece = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(text);
            return make_nothing();
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "text operation needs text") ||
            !require_kind(piece, VALUE_STRING, diagnostic, expr->token, "text operation needs text")) {
            free_runtime_value(text);
            free_runtime_value(piece);
            *ok = false;
            return make_nothing();
        }
        char *found = strstr(text.as.string, piece.as.string);
        Value result = make_nothing();
        if (token_matches(name, "text_find")) {
            result = make_number(found != NULL ? (int64_t)(found - text.as.string) : -1);
        } else if (token_matches(name, "text_contains")) {
            result = make_bool(found != NULL);
        } else if (token_matches(name, "text_starts_with")) {
            result = make_bool(strncmp(text.as.string, piece.as.string, strlen(piece.as.string)) == 0);
        } else {
            size_t text_length = strlen(text.as.string);
            size_t piece_length = strlen(piece.as.string);
            result = make_bool(text_length >= piece_length &&
                               memcmp(text.as.string + text_length - piece_length, piece.as.string, piece_length) == 0);
        }
        free_runtime_value(text);
        free_runtime_value(piece);
        return result;
    }

    if (token_matches(name, "text_trim")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "text_trim")) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "text_trim needs text")) {
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
        char *trimmed = trimmed_copy(text.as.string);
        free_runtime_value(text);
        if (trimmed == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "text_trim", "failed to allocate text");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = trimmed;
        return result;
    }

    if (token_matches(name, "text_before") || token_matches(name, "text_after") || token_matches(name, "text_replace")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "text_before") ? "text_before"
                                   : token_matches(name, "text_after") ? "text_after"
                                                                       : "text_replace";
        size_t expected = token_matches(name, "text_replace") ? 3 : 2;
        if (!argument_count_is(expr, expected, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value piece = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(text);
            return make_nothing();
        }
        Value extra = make_nothing();
        if (expected == 3) {
            extra = evaluate_expr(environment, expr->as.call.arguments.items[2], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(text);
                free_runtime_value(piece);
                return make_nothing();
            }
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "text helper needs text") ||
            !require_kind(piece, VALUE_STRING, diagnostic, expr->token, "text helper needs text") ||
            (expected == 3 && !require_kind(extra, VALUE_STRING, diagnostic, expr->token, "text helper needs text"))) {
            free_runtime_value(text);
            free_runtime_value(piece);
            free_runtime_value(extra);
            *ok = false;
            return make_nothing();
        }
        char *result_text = token_matches(name, "text_before") ? text_before_copy(text.as.string, piece.as.string)
                           : token_matches(name, "text_after") ? text_after_copy(text.as.string, piece.as.string)
                                                               : text_replace_copy(text.as.string, piece.as.string, extra.as.string);
        free_runtime_value(text);
        free_runtime_value(piece);
        free_runtime_value(extra);
        if (result_text == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = result_text;
        return result;
    }

    if (token_matches(name, "math_pow") || token_matches(name, "math_max") ||
        token_matches(name, "math_min") || token_matches(name, "math_clamp") ||
        token_matches(name, "math_sqrt_floor")) {
        *handled = true;
        size_t expected = token_matches(name, "math_clamp") ? 3 : (token_matches(name, "math_sqrt_floor") ? 1 : 2);
        const char *builtin_name = token_matches(name, "math_pow") ? "math_pow"
                                   : token_matches(name, "math_max") ? "math_max"
                                   : token_matches(name, "math_min") ? "math_min"
                                   : token_matches(name, "math_clamp") ? "math_clamp"
                                                                        : "math_sqrt_floor";
        if (!argument_count_is(expr, expected, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value values[3];
        memset(values, 0, sizeof(values));
        for (size_t index = 0; index < expected; ++index) {
            values[index] = evaluate_expr(environment, expr->as.call.arguments.items[index], diagnostic, ok);
            if (!*ok) {
                for (size_t inner = 0; inner <= index; ++inner) {
                    free_runtime_value(values[inner]);
                }
                return make_nothing();
            }
            if (!require_kind(values[index], VALUE_NUMBER, diagnostic, expr->token, "math builtin needs numbers")) {
                for (size_t inner = 0; inner <= index; ++inner) {
                    free_runtime_value(values[inner]);
                }
                *ok = false;
                return make_nothing();
            }
        }
        Value result = make_nothing();
        if (token_matches(name, "math_pow")) {
            if (values[1].as.number < 0) {
                *ok = fail_builtin(diagnostic, expr->token, "math_pow", "exponent must be zero or positive");
            } else {
                int64_t total = 1;
                for (int64_t index = 0; index < values[1].as.number; ++index) {
                    total *= values[0].as.number;
                }
                result = make_number(total);
            }
        } else if (token_matches(name, "math_max")) {
            result = make_number(values[0].as.number > values[1].as.number ? values[0].as.number : values[1].as.number);
        } else if (token_matches(name, "math_min")) {
            result = make_number(values[0].as.number < values[1].as.number ? values[0].as.number : values[1].as.number);
        } else if (token_matches(name, "math_clamp")) {
            int64_t clamped = values[0].as.number;
            if (clamped < values[1].as.number) {
                clamped = values[1].as.number;
            }
            if (clamped > values[2].as.number) {
                clamped = values[2].as.number;
            }
            result = make_number(clamped);
        } else {
            if (values[0].as.number < 0) {
                *ok = fail_builtin(diagnostic, expr->token, "math_sqrt_floor", "value must be zero or positive");
            } else {
                result = make_number((int64_t)floor(sqrt((double)values[0].as.number)));
            }
        }
        for (size_t index = 0; index < expected; ++index) {
            free_runtime_value(values[index]);
        }
        return *ok ? result : make_nothing();
    }

    if (token_matches(name, "crypto_random_number") ||
        token_matches(name, "crypto_random_between") ||
        token_matches(name, "crypto_random_hex") ||
        token_matches(name, "crypto_uuid_v4") ||
        token_matches(name, "crypto_sha1") ||
        token_matches(name, "crypto_sha256") ||
        token_matches(name, "crypto_sha512") ||
        token_matches(name, "crypto_md5")) {
        *handled = true;
        if (token_matches(name, "crypto_random_number")) {
#ifdef _WIN32
            uint64_t value = 0;
            if (BCryptGenRandom(NULL, (PUCHAR)&value, (ULONG)sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
                *ok = fail_builtin(diagnostic, expr->token, "crypto_random_number", "random generation failed");
                return make_nothing();
            }
            return make_number((int64_t)(value & 0x7FFFFFFFFFFFFFFFULL));
#else
            *ok = fail_builtin(diagnostic, expr->token, "crypto_random_number", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "crypto_random_between")) {
            if (!argument_count_is(expr, 2, diagnostic, ok, "crypto_random_between")) {
                return make_nothing();
            }
            Value low = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value high = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(low);
                return make_nothing();
            }
            if (!require_kind(low, VALUE_NUMBER, diagnostic, expr->token, "crypto_random_between needs a number low") ||
                !require_kind(high, VALUE_NUMBER, diagnostic, expr->token, "crypto_random_between needs a number high")) {
                free_runtime_value(low);
                free_runtime_value(high);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            int64_t low_number = low.as.number;
            int64_t high_number = high.as.number;
            if (high_number < low_number) {
                int64_t swap = low_number;
                low_number = high_number;
                high_number = swap;
            }
            uint64_t value = 0;
            int64_t result_number = low_number;
            if (low_number != high_number &&
                BCryptGenRandom(NULL, (PUCHAR)&value, (ULONG)sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0) {
                uint64_t span = (uint64_t)(high_number - low_number) + 1ULL;
                result_number = low_number + (int64_t)(value % span);
            }
            free_runtime_value(low);
            free_runtime_value(high);
            return make_number(result_number);
#else
            free_runtime_value(low);
            free_runtime_value(high);
            *ok = fail_builtin(diagnostic, expr->token, "crypto_random_between", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "crypto_random_hex")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, "crypto_random_hex")) {
                return make_nothing();
            }
            Value size = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(size, VALUE_NUMBER, diagnostic, expr->token, "crypto_random_hex needs a number size")) {
                free_runtime_value(size);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            if (size.as.number < 0) {
                free_runtime_value(size);
                *ok = fail_builtin(diagnostic, expr->token, "crypto_random_hex", "size cannot be negative");
                return make_nothing();
            }
            unsigned char *buffer = size.as.number > 0 ? (unsigned char *)malloc((size_t)size.as.number) : NULL;
            if (size.as.number > 0 && buffer == NULL) {
                free_runtime_value(size);
                *ok = fail_builtin(diagnostic, expr->token, "crypto_random_hex", "allocation failed");
                return make_nothing();
            }
            if (size.as.number > 0 &&
                BCryptGenRandom(NULL, buffer, (ULONG)size.as.number, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
                free(buffer);
                free_runtime_value(size);
                *ok = fail_builtin(diagnostic, expr->token, "crypto_random_hex", "random generation failed");
                return make_nothing();
            }
            char *text = bytes_to_hex_string(buffer != NULL ? buffer : (const unsigned char *)"", (size_t)size.as.number);
            free(buffer);
            free_runtime_value(size);
            if (text == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "crypto_random_hex", "hex conversion failed");
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = text;
            return result;
#else
            free_runtime_value(size);
            *ok = fail_builtin(diagnostic, expr->token, "crypto_random_hex", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "crypto_uuid_v4")) {
            if (!argument_count_is(expr, 0, diagnostic, ok, "crypto_uuid_v4")) {
                return make_nothing();
            }
#ifdef _WIN32
            unsigned char buffer[16];
            if (BCryptGenRandom(NULL, buffer, (ULONG)sizeof(buffer), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
                *ok = fail_builtin(diagnostic, expr->token, "crypto_uuid_v4", "random generation failed");
                return make_nothing();
            }
            buffer[6] = (unsigned char)((buffer[6] & 0x0F) | 0x40);
            buffer[8] = (unsigned char)((buffer[8] & 0x3F) | 0x80);
            char *text = (char *)malloc(37);
            if (text == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "crypto_uuid_v4", "allocation failed");
                return make_nothing();
            }
            int written = snprintf(text,
                                   37,
                                   "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                                   buffer[0], buffer[1], buffer[2], buffer[3],
                                   buffer[4], buffer[5],
                                   buffer[6], buffer[7],
                                   buffer[8], buffer[9],
                                   buffer[10], buffer[11], buffer[12], buffer[13], buffer[14], buffer[15]);
            if (written != 36) {
                free(text);
                *ok = fail_builtin(diagnostic, expr->token, "crypto_uuid_v4", "uuid formatting failed");
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = text;
            return result;
#else
            *ok = fail_builtin(diagnostic, expr->token, "crypto_uuid_v4", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (!argument_count_is(expr, 1, diagnostic, ok,
                               token_matches(name, "crypto_sha1") ? "crypto_sha1"
                               : token_matches(name, "crypto_sha512") ? "crypto_sha512"
                               : token_matches(name, "crypto_md5") ? "crypto_md5"
                                                                   : "crypto_sha256")) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "crypto hash builtin needs text")) {
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
#ifdef _WIN32
        const wchar_t *algorithm_name = token_matches(name, "crypto_sha1") ? BCRYPT_SHA1_ALGORITHM
                                       : token_matches(name, "crypto_sha512") ? BCRYPT_SHA512_ALGORITHM
                                       : token_matches(name, "crypto_md5") ? BCRYPT_MD5_ALGORITHM
                                                                           : BCRYPT_SHA256_ALGORITHM;
        size_t hash_size = token_matches(name, "crypto_sha1") ? 20
                           : token_matches(name, "crypto_sha512") ? 64
                           : token_matches(name, "crypto_md5") ? 16
                                                               : 32;
        char *result_text = crypto_hash_hex_windows(algorithm_name, text.as.string, hash_size);
        free_runtime_value(text);
        if (result_text == NULL) {
            *ok = fail_builtin(diagnostic,
                               expr->token,
                               token_matches(name, "crypto_sha1") ? "crypto_sha1"
                               : token_matches(name, "crypto_sha512") ? "crypto_sha512"
                               : token_matches(name, "crypto_md5") ? "crypto_md5"
                                                                   : "crypto_sha256",
                               "hash computation failed");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = result_text;
        return result;
#else
        free_runtime_value(text);
        *ok = fail_builtin(diagnostic,
                           expr->token,
                           token_matches(name, "crypto_sha1") ? "crypto_sha1"
                           : token_matches(name, "crypto_sha512") ? "crypto_sha512"
                           : token_matches(name, "crypto_md5") ? "crypto_md5"
                                                               : "crypto_sha256",
                           "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "memory_alloc") || token_matches(name, "memory_free") ||
        token_matches(name, "memory_fill") || token_matches(name, "memory_copy") ||
        token_matches(name, "memory_read8") || token_matches(name, "memory_write8") ||
        token_matches(name, "memory_read32") || token_matches(name, "memory_write32") ||
        token_matches(name, "memory_read64") || token_matches(name, "memory_write64") ||
        token_matches(name, "text_address") || token_matches(name, "memory_read_cstring") ||
        token_matches(name, "ffi_load_library") || token_matches(name, "ffi_free_library") ||
        token_matches(name, "ffi_get_symbol") || token_matches(name, "ffi_last_error") ||
        token_matches(name, "ffi_last_error_text") ||
        token_matches(name, "ffi_call0") || token_matches(name, "ffi_call1") ||
        token_matches(name, "ffi_call2") || token_matches(name, "ffi_call3") ||
        token_matches(name, "ffi_call4") || token_matches(name, "ffi_call5") ||
        token_matches(name, "ffi_call6")) {
        *handled = true;
        if (!require_unsafe(expr->token, diagnostic, "memory/ffi", ok)) {
            return make_nothing();
        }

        if (token_matches(name, "text_address")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, "text_address")) {
                return make_nothing();
            }
            Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "text_address needs text")) {
                free_runtime_value(text);
                *ok = false;
                return make_nothing();
            }
            int64_t address = (int64_t)(intptr_t)text.as.string;
            return make_number(address);
        }

        if (token_matches(name, "memory_read_cstring")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, "memory_read_cstring")) {
                return make_nothing();
            }
            Value address = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(address, VALUE_NUMBER, diagnostic, expr->token, "memory_read_cstring needs a number address")) {
                free_runtime_value(address);
                *ok = false;
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = address.as.number == 0 ? duplicate_cstring("") : duplicate_cstring((const char *)address_to_pointer(address.as.number));
            free_runtime_value(address);
            if (result.as.string == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "memory_read_cstring", "failed to allocate text");
                return make_nothing();
            }
            return result;
        }

        if (token_matches(name, "memory_alloc") || token_matches(name, "memory_free") ||
            token_matches(name, "memory_read8") || token_matches(name, "memory_write8") ||
            token_matches(name, "memory_read32") || token_matches(name, "memory_write32") ||
            token_matches(name, "memory_read64") || token_matches(name, "memory_write64") ||
            token_matches(name, "memory_fill") || token_matches(name, "memory_copy") ||
            token_matches(name, "ffi_free_library") || token_matches(name, "ffi_get_symbol") ||
            token_matches(name, "ffi_call0") || token_matches(name, "ffi_call1") ||
            token_matches(name, "ffi_call2") || token_matches(name, "ffi_call3") ||
            token_matches(name, "ffi_call4") || token_matches(name, "ffi_call5") ||
            token_matches(name, "ffi_call6")) {
            size_t expected = token_matches(name, "memory_alloc") || token_matches(name, "memory_free") ||
                              token_matches(name, "memory_read8") || token_matches(name, "memory_read32") ||
                              token_matches(name, "memory_read64") || token_matches(name, "ffi_free_library")
                                  ? 1
                                  : token_matches(name, "memory_write8") || token_matches(name, "memory_write32") ||
                                            token_matches(name, "memory_write64") || token_matches(name, "ffi_get_symbol") ||
                                            token_matches(name, "ffi_call1")
                                        ? 2
                                        : token_matches(name, "memory_fill") || token_matches(name, "memory_copy") ||
                                                  token_matches(name, "ffi_call2")
                                              ? 3
                                              : token_matches(name, "ffi_call3") ? 4
                                              : token_matches(name, "ffi_call4") ? 5
                                              : token_matches(name, "ffi_call5") ? 6
                                              : token_matches(name, "ffi_call6") ? 7
                                                                               : 1;
            if (!argument_count_is(expr, expected, diagnostic, ok, "memory/ffi")) {
                return make_nothing();
            }
            Value values[7];
            memset(values, 0, sizeof(values));
            for (size_t index = 0; index < expected; ++index) {
                values[index] = evaluate_expr(environment, expr->as.call.arguments.items[index], diagnostic, ok);
                if (!*ok) {
                    for (size_t inner = 0; inner <= index; ++inner) {
                        free_runtime_value(values[inner]);
                    }
                    return make_nothing();
                }
                if (index == 1 && token_matches(name, "ffi_get_symbol")) {
                    if (!require_kind(values[index], VALUE_STRING, diagnostic, expr->token, "ffi_get_symbol needs a text symbol name")) {
                        for (size_t inner = 0; inner <= index; ++inner) {
                            free_runtime_value(values[inner]);
                        }
                        *ok = false;
                        return make_nothing();
                    }
                } else if (!require_kind(values[index], VALUE_NUMBER, diagnostic, expr->token, "memory/ffi numeric builtin needs number arguments")) {
                    for (size_t inner = 0; inner <= index; ++inner) {
                        free_runtime_value(values[inner]);
                    }
                    *ok = false;
                    return make_nothing();
                }
            }

            Value result = make_nothing();
            if (token_matches(name, "memory_alloc")) {
                result = make_number(values[0].as.number > 0 ? (int64_t)(intptr_t)calloc(1, (size_t)values[0].as.number) : 0);
            } else if (token_matches(name, "memory_free")) {
                if (values[0].as.number != 0) {
                    free(address_to_pointer(values[0].as.number));
                }
                result = make_bool(true);
            } else if (token_matches(name, "memory_fill")) {
                if (values[0].as.number != 0 && values[2].as.number >= 0) {
                    memset(address_to_pointer(values[0].as.number), (unsigned char)values[1].as.number, (size_t)values[2].as.number);
                }
                result = make_bool(values[0].as.number != 0 && values[2].as.number >= 0);
            } else if (token_matches(name, "memory_copy")) {
                if (values[0].as.number != 0 && values[1].as.number != 0 && values[2].as.number >= 0) {
                    memmove(address_to_pointer(values[0].as.number), address_to_pointer(values[1].as.number), (size_t)values[2].as.number);
                }
                result = make_bool(values[0].as.number != 0 && values[1].as.number != 0 && values[2].as.number >= 0);
            } else if (token_matches(name, "memory_read8")) {
                result = make_number(values[0].as.number != 0 ? *(const uint8_t *)address_to_pointer(values[0].as.number) : 0);
            } else if (token_matches(name, "memory_write8")) {
                if (values[0].as.number != 0) {
                    *(uint8_t *)address_to_pointer(values[0].as.number) = (uint8_t)values[1].as.number;
                }
                result = make_bool(values[0].as.number != 0);
            } else if (token_matches(name, "memory_read32")) {
                result = make_number(values[0].as.number != 0 ? *(const uint32_t *)address_to_pointer(values[0].as.number) : 0);
            } else if (token_matches(name, "memory_write32")) {
                if (values[0].as.number != 0) {
                    *(uint32_t *)address_to_pointer(values[0].as.number) = (uint32_t)values[1].as.number;
                }
                result = make_bool(values[0].as.number != 0);
            } else if (token_matches(name, "memory_read64")) {
                result = make_number(values[0].as.number != 0 ? *(const int64_t *)address_to_pointer(values[0].as.number) : 0);
            } else if (token_matches(name, "memory_write64")) {
                if (values[0].as.number != 0) {
                    *(int64_t *)address_to_pointer(values[0].as.number) = values[1].as.number;
                }
                result = make_bool(values[0].as.number != 0);
            } else if (token_matches(name, "ffi_free_library")) {
#ifdef _WIN32
                result = make_bool(values[0].as.number != 0 && FreeLibrary((HMODULE)address_to_pointer(values[0].as.number)));
#else
                result = make_bool(false);
#endif
            } else if (token_matches(name, "ffi_get_symbol")) {
#ifdef _WIN32
                HMODULE module = values[0].as.number != 0 ? (HMODULE)address_to_pointer(values[0].as.number) : GetModuleHandleA(NULL);
                result = make_number(module != NULL ? (int64_t)(intptr_t)GetProcAddress(module, values[1].as.string) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call0")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall0)address_to_pointer(values[0].as.number))() : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call1")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall1)address_to_pointer(values[0].as.number))(values[1].as.number) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call2")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall2)address_to_pointer(values[0].as.number))(values[1].as.number, values[2].as.number) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call3")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall3)address_to_pointer(values[0].as.number))(values[1].as.number, values[2].as.number, values[3].as.number) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call4")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall4)address_to_pointer(values[0].as.number))(values[1].as.number, values[2].as.number, values[3].as.number, values[4].as.number) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call5")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall5)address_to_pointer(values[0].as.number))(values[1].as.number, values[2].as.number, values[3].as.number, values[4].as.number, values[5].as.number) : 0);
#else
                result = make_number(0);
#endif
            } else if (token_matches(name, "ffi_call6")) {
#ifdef _WIN32
                result = make_number(values[0].as.number != 0 ? ((AbenFfiCall6)address_to_pointer(values[0].as.number))(values[1].as.number, values[2].as.number, values[3].as.number, values[4].as.number, values[5].as.number, values[6].as.number) : 0);
#else
                result = make_number(0);
#endif
            }
            for (size_t index = 0; index < expected; ++index) {
                free_runtime_value(values[index]);
            }
            return result;
        }

        if (token_matches(name, "ffi_last_error")) {
#ifdef _WIN32
            return make_number((int64_t)GetLastError());
#else
            return make_number(0);
#endif
        }

        if (token_matches(name, "ffi_last_error_text")) {
            if (!argument_count_is(expr, 0, diagnostic, ok, "ffi_last_error_text")) {
                return make_nothing();
            }
#ifdef _WIN32
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = last_error_text_windows();
            if (result.as.string == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "ffi_last_error_text", "failed to read system error text");
                return make_nothing();
            }
            return result;
#else
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = duplicate_cstring("");
            return result;
#endif
        }

        if (token_matches(name, "ffi_load_library")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, "ffi_load_library")) {
                return make_nothing();
            }
            Value path = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(path, VALUE_STRING, diagnostic, expr->token, "ffi_load_library needs a text path")) {
                free_runtime_value(path);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            Value result = make_number((int64_t)(intptr_t)LoadLibraryA(path.as.string));
#else
            Value result = make_number(0);
#endif
            free_runtime_value(path);
            return result;
        }
    }

    if (token_matches(name, "http_clear_headers")) {
        *handled = true;
        if (!argument_count_is(expr, 0, diagnostic, ok, "http_clear_headers")) {
            return make_nothing();
        }
        clear_string_buffer(&g_http_request_headers);
        return make_bool(true);
    }

    if (token_matches(name, "http_add_header")) {
        *handled = true;
        if (!argument_count_is(expr, 2, diagnostic, ok, "http_add_header")) {
            return make_nothing();
        }
        Value header_name = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value header_value = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(header_name);
            return make_nothing();
        }
        if (!require_kind(header_name, VALUE_STRING, diagnostic, expr->token, "http_add_header needs a text header name") ||
            !require_kind(header_value, VALUE_STRING, diagnostic, expr->token, "http_add_header needs a text header value")) {
            free_runtime_value(header_name);
            free_runtime_value(header_value);
            *ok = false;
            return make_nothing();
        }
        bool appended = append_buffer_data(&g_http_request_headers, header_name.as.string, strlen(header_name.as.string)) &&
                        append_buffer_data(&g_http_request_headers, ": ", 2) &&
                        append_buffer_data(&g_http_request_headers, header_value.as.string, strlen(header_value.as.string)) &&
                        append_buffer_data(&g_http_request_headers, "\r\n", 2);
        free_runtime_value(header_name);
        free_runtime_value(header_value);
        return make_bool(appended);
    }

    if (token_matches(name, "http_status")) {
        *handled = true;
        if (!argument_count_is(expr, 0, diagnostic, ok, "http_status")) {
            return make_nothing();
        }
        return make_number(g_last_http_status);
    }

    if (token_matches(name, "http_status_text") || token_matches(name, "http_response_headers")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "http_status_text") ? "http_status_text" : "http_response_headers";
        if (!argument_count_is(expr, 0, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = duplicate_cstring(token_matches(name, "http_status_text")
                                                 ? (g_last_http_status_text != NULL ? g_last_http_status_text : "")
                                                 : (g_last_http_headers != NULL ? g_last_http_headers : ""));
        if (result.as.string == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
            return make_nothing();
        }
        return result;
    }

    if (token_matches(name, "http_last_header")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "http_last_header")) {
            return make_nothing();
        }
        Value header_name = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(header_name, VALUE_STRING, diagnostic, expr->token, "http_last_header needs a text header name")) {
            free_runtime_value(header_name);
            *ok = false;
            return make_nothing();
        }
        char *header_value = header_lookup_copy(g_last_http_headers, header_name.as.string);
        free_runtime_value(header_name);
        if (header_value == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "http_last_header", "failed to allocate text");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = header_value;
        return result;
    }

    if (token_matches(name, "http_get") || token_matches(name, "http_post") || token_matches(name, "http_send")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "http_get") ? "http_get"
                                   : token_matches(name, "http_post") ? "http_post"
                                                                       : "http_send";
        size_t expected = token_matches(name, "http_get") ? 1 : 2;
        if (token_matches(name, "http_send")) {
            expected = 3;
        }
        if (!argument_count_is(expr, expected, diagnostic, ok, builtin_name)) {
            return make_nothing();
        }
        Value method = make_nothing();
        Value url = evaluate_expr(environment, expr->as.call.arguments.items[token_matches(name, "http_send") ? 1 : 0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value body = make_nothing();
        if (token_matches(name, "http_send")) {
            method = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(url);
                return make_nothing();
            }
            body = evaluate_expr(environment, expr->as.call.arguments.items[2], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(method);
                free_runtime_value(url);
                return make_nothing();
            }
        } else if (token_matches(name, "http_post")) {
            body = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(url);
                return make_nothing();
            }
        }

        bool bad_types = !require_kind(url, VALUE_STRING, diagnostic, expr->token, "http builtin needs a text url");
        if (!bad_types && token_matches(name, "http_send")) {
            bad_types = !require_kind(method, VALUE_STRING, diagnostic, expr->token, "http_send needs a text method");
        }
        if (!bad_types && (token_matches(name, "http_post") || token_matches(name, "http_send"))) {
            bad_types = !require_kind(body, VALUE_STRING, diagnostic, expr->token, "http builtin body needs text");
        }
        if (bad_types) {
            free_runtime_value(method);
            free_runtime_value(url);
            free_runtime_value(body);
            *ok = false;
            return make_nothing();
        }
#ifdef _WIN32
        char *text = http_request_windows(token_matches(name, "http_send") ? method.as.string
                                       : token_matches(name, "http_post") ? "POST"
                                                                          : "GET",
                                          url.as.string,
                                          (token_matches(name, "http_post") || token_matches(name, "http_send")) ? body.as.string : NULL);
        free_runtime_value(method);
        free_runtime_value(url);
        free_runtime_value(body);
        if (text == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "request failed");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = text;
        return result;
#else
        free_runtime_value(method);
        free_runtime_value(url);
        free_runtime_value(body);
        *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "http_url_encode")) {
        *handled = true;
        if (!argument_count_is(expr, 1, diagnostic, ok, "http_url_encode")) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "http_url_encode needs a text value")) {
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
        char *encoded = url_encode_copy(text.as.string);
        free_runtime_value(text);
        if (encoded == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "http_url_encode", "failed to encode text");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = encoded;
        return result;
    }

    if (token_matches(name, "websocket_roundtrip")) {
        *handled = true;
        if (!argument_count_is(expr, 2, diagnostic, ok, "websocket_roundtrip")) {
            return make_nothing();
        }
        Value url = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
        if (!*ok) {
            return make_nothing();
        }
        Value text = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
        if (!*ok) {
            free_runtime_value(url);
            return make_nothing();
        }
        if (!require_kind(url, VALUE_STRING, diagnostic, expr->token, "websocket_roundtrip needs a text url") ||
            !require_kind(text, VALUE_STRING, diagnostic, expr->token, "websocket_roundtrip needs a text payload")) {
            free_runtime_value(url);
            free_runtime_value(text);
            *ok = false;
            return make_nothing();
        }
#ifdef _WIN32
        char *reply = http_get_text_windows(url.as.string, true, text.as.string);
        free_runtime_value(url);
        free_runtime_value(text);
        if (reply == NULL) {
            *ok = fail_builtin(diagnostic, expr->token, "websocket_roundtrip", "connection failed");
            return make_nothing();
        }
        Value result = make_nothing();
        result.kind = VALUE_STRING;
        result.as.string = reply;
        return result;
#else
        free_runtime_value(url);
        free_runtime_value(text);
        *ok = fail_builtin(diagnostic, expr->token, "websocket_roundtrip", "is only available on Windows in this runtime");
        return make_nothing();
#endif
    }

    if (token_matches(name, "webserver_reply_once") || token_matches(name, "webserver_accept_once") ||
        token_matches(name, "webserver_reply_last") || token_matches(name, "webserver_last_method") ||
        token_matches(name, "webserver_last_path") || token_matches(name, "webserver_last_query") ||
        token_matches(name, "webserver_last_body") || token_matches(name, "webserver_all_headers") ||
        token_matches(name, "webserver_last_header") || token_matches(name, "webserver_last_remote_address") ||
        token_matches(name, "webserver_set_status") || token_matches(name, "webserver_set_status_text") ||
        token_matches(name, "webserver_clear_headers") || token_matches(name, "webserver_add_header") ||
        token_matches(name, "webserver_bind") || token_matches(name, "webserver_receive") ||
        token_matches(name, "webserver_reply") || token_matches(name, "webserver_close") ||
        token_matches(name, "webserver_set_rate_limit") || token_matches(name, "webserver_clear_rate_limit") ||
        token_matches(name, "winapi_sleep") || token_matches(name, "winapi_message") ||
        token_matches(name, "winapi_shell") || token_matches(name, "winapi_open") ||
        token_matches(name, "unsafe_shell_capture")) {
        *handled = true;
        const char *builtin_name = token_matches(name, "webserver_reply_once") ? "webserver_reply_once"
                                   : token_matches(name, "webserver_accept_once") ? "webserver_accept_once"
                                   : token_matches(name, "webserver_reply_last") ? "webserver_reply_last"
                                   : token_matches(name, "webserver_last_method") ? "webserver_last_method"
                                   : token_matches(name, "webserver_last_path") ? "webserver_last_path"
                                   : token_matches(name, "webserver_last_query") ? "webserver_last_query"
                                   : token_matches(name, "webserver_last_body") ? "webserver_last_body"
                                   : token_matches(name, "webserver_all_headers") ? "webserver_all_headers"
                                   : token_matches(name, "webserver_last_header") ? "webserver_last_header"
                                   : token_matches(name, "webserver_last_remote_address") ? "webserver_last_remote_address"
                                   : token_matches(name, "webserver_set_status") ? "webserver_set_status"
                                   : token_matches(name, "webserver_set_status_text") ? "webserver_set_status_text"
                                   : token_matches(name, "webserver_clear_headers") ? "webserver_clear_headers"
                                   : token_matches(name, "webserver_add_header") ? "webserver_add_header"
                                   : token_matches(name, "webserver_bind") ? "webserver_bind"
                                   : token_matches(name, "webserver_receive") ? "webserver_receive"
                                   : token_matches(name, "webserver_reply") ? "webserver_reply"
                                   : token_matches(name, "webserver_close") ? "webserver_close"
                                   : token_matches(name, "webserver_set_rate_limit") ? "webserver_set_rate_limit"
                                   : token_matches(name, "webserver_clear_rate_limit") ? "webserver_clear_rate_limit"
                                   : token_matches(name, "winapi_sleep") ? "winapi_sleep"
                                   : token_matches(name, "winapi_message") ? "winapi_message"
                                   : token_matches(name, "winapi_shell") ? "winapi_shell"
                                   : token_matches(name, "winapi_open") ? "winapi_open"
                                                                         : "unsafe_shell_capture";
        if (!require_unsafe(expr->token, diagnostic, builtin_name, ok)) {
            return make_nothing();
        }
        if (token_matches(name, "webserver_last_method") || token_matches(name, "webserver_last_path") ||
            token_matches(name, "webserver_last_query") || token_matches(name, "webserver_last_body") ||
            token_matches(name, "webserver_all_headers") || token_matches(name, "webserver_last_remote_address")) {
            if (!argument_count_is(expr, 0, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            const char *text = "";
#ifdef _WIN32
            if (g_last_active_server != NULL) {
                text = token_matches(name, "webserver_last_method") ? (g_last_active_server->last_method != NULL ? g_last_active_server->last_method : "")
                     : token_matches(name, "webserver_last_path") ? (g_last_active_server->last_path != NULL ? g_last_active_server->last_path : "")
                     : token_matches(name, "webserver_last_query") ? (g_last_active_server->last_query != NULL ? g_last_active_server->last_query : "")
                     : token_matches(name, "webserver_last_body") ? (g_last_active_server->last_body != NULL ? g_last_active_server->last_body : "")
                     : token_matches(name, "webserver_last_remote_address") ? (g_last_active_server->last_remote_address != NULL ? g_last_active_server->last_remote_address : "")
                     : (g_last_active_server->last_headers != NULL ? g_last_active_server->last_headers : "");
            }
#endif
            result.as.string = duplicate_cstring(text);
            if (result.as.string == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
                return make_nothing();
            }
            return result;
        }
        if (token_matches(name, "webserver_last_header")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value header_name = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(header_name, VALUE_STRING, diagnostic, expr->token, "webserver_last_header needs a text header name")) {
                free_runtime_value(header_name);
                *ok = false;
                return make_nothing();
            }
            char *header_value = header_lookup_copy(g_last_active_server != NULL ? g_last_active_server->last_headers : "", header_name.as.string);
            free_runtime_value(header_name);
            if (header_value == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = header_value;
            return result;
        }
        if (token_matches(name, "webserver_set_status")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value code = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(code, VALUE_NUMBER, diagnostic, expr->token, "webserver_set_status needs a number code")) {
                free_runtime_value(code);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            if (g_last_active_server != NULL) {
                g_last_active_server->status_code = code.as.number;
            }
#endif
            free_runtime_value(code);
            return make_bool(true);
        }
        if (token_matches(name, "webserver_set_status_text")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value text = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(text, VALUE_STRING, diagnostic, expr->token, "webserver_set_status_text needs a text value")) {
                free_runtime_value(text);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            if (g_last_active_server != NULL) {
                replace_cstring(&g_last_active_server->status_text, text.as.string);
            }
#endif
            free_runtime_value(text);
            return make_bool(true);
        }
        if (token_matches(name, "webserver_clear_headers")) {
            if (!argument_count_is(expr, 0, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
#ifdef _WIN32
            if (g_last_active_server != NULL) {
                clear_string_buffer(&g_last_active_server->response_headers);
            }
#endif
            return make_bool(true);
        }
        if (token_matches(name, "webserver_add_header")) {
            if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value header_name = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value header_value = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(header_name);
                return make_nothing();
            }
            if (!require_kind(header_name, VALUE_STRING, diagnostic, expr->token, "webserver_add_header needs a text header name") ||
                !require_kind(header_value, VALUE_STRING, diagnostic, expr->token, "webserver_add_header needs a text header value")) {
                free_runtime_value(header_name);
                free_runtime_value(header_value);
                *ok = false;
                return make_nothing();
            }
            bool appended = false;
#ifdef _WIN32
            if (g_last_active_server != NULL) {
                appended = append_buffer_data(&g_last_active_server->response_headers, header_name.as.string, strlen(header_name.as.string)) &&
                           append_buffer_data(&g_last_active_server->response_headers, ": ", 2) &&
                           append_buffer_data(&g_last_active_server->response_headers, header_value.as.string, strlen(header_value.as.string)) &&
                           append_buffer_data(&g_last_active_server->response_headers, "\r\n", 2);
            }
#endif
            free_runtime_value(header_name);
            free_runtime_value(header_value);
            return make_bool(appended);
        }
        if (token_matches(name, "webserver_bind")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value prefix = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(prefix, VALUE_STRING, diagnostic, expr->token, "webserver_bind needs a text prefix")) {
                free_runtime_value(prefix);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            int64_t handle = bind_persistent_web_server(prefix.as.string);
            free_runtime_value(prefix);
            return make_number(handle);
#else
            free_runtime_value(prefix);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_receive")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value handle = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(handle, VALUE_NUMBER, diagnostic, expr->token, "webserver_receive needs a number handle")) {
                free_runtime_value(handle);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            PersistentWebServer *server = find_persistent_server(handle.as.number);
            bool received = receive_persistent_web_request(server);
            free_runtime_value(handle);
            return make_bool(received);
#else
            free_runtime_value(handle);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_reply")) {
            if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value handle = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value body = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(handle);
                return make_nothing();
            }
            if (!require_kind(handle, VALUE_NUMBER, diagnostic, expr->token, "webserver_reply needs a number handle") ||
                !require_kind(body, VALUE_STRING, diagnostic, expr->token, "webserver_reply needs a text body")) {
                free_runtime_value(handle);
                free_runtime_value(body);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            PersistentWebServer *server = find_persistent_server(handle.as.number);
            bool replied = reply_persistent_web_request(server, body.as.string);
            free_runtime_value(handle);
            free_runtime_value(body);
            return make_bool(replied);
#else
            free_runtime_value(handle);
            free_runtime_value(body);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_close")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value handle = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(handle, VALUE_NUMBER, diagnostic, expr->token, "webserver_close needs a number handle")) {
                free_runtime_value(handle);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            PersistentWebServer *server = find_persistent_server(handle.as.number);
            bool closed = server != NULL;
            close_persistent_server(server);
            free_runtime_value(handle);
            return make_bool(closed);
#else
            free_runtime_value(handle);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_set_rate_limit")) {
            if (!argument_count_is(expr, 3, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value handle = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value max_requests = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(handle);
                return make_nothing();
            }
            Value window_seconds = evaluate_expr(environment, expr->as.call.arguments.items[2], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(handle);
                free_runtime_value(max_requests);
                return make_nothing();
            }
            if (!require_kind(handle, VALUE_NUMBER, diagnostic, expr->token, "webserver_set_rate_limit needs a number handle") ||
                !require_kind(max_requests, VALUE_NUMBER, diagnostic, expr->token, "webserver_set_rate_limit needs a number max_requests") ||
                !require_kind(window_seconds, VALUE_NUMBER, diagnostic, expr->token, "webserver_set_rate_limit needs a number window_seconds")) {
                free_runtime_value(handle);
                free_runtime_value(max_requests);
                free_runtime_value(window_seconds);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            PersistentWebServer *server = find_persistent_server(handle.as.number);
            bool updated = server != NULL;
            if (server != NULL) {
                server->rate_limit_enabled = max_requests.as.number > 0 && window_seconds.as.number > 0;
                server->rate_limit_max_requests = max_requests.as.number;
                server->rate_limit_window_seconds = window_seconds.as.number;
                free_rate_limit_entries(server);
            }
            free_runtime_value(handle);
            free_runtime_value(max_requests);
            free_runtime_value(window_seconds);
            return make_bool(updated);
#else
            free_runtime_value(handle);
            free_runtime_value(max_requests);
            free_runtime_value(window_seconds);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_clear_rate_limit")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value handle = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(handle, VALUE_NUMBER, diagnostic, expr->token, "webserver_clear_rate_limit needs a number handle")) {
                free_runtime_value(handle);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            PersistentWebServer *server = find_persistent_server(handle.as.number);
            bool updated = server != NULL;
            if (server != NULL) {
                server->rate_limit_enabled = false;
                server->rate_limit_max_requests = 0;
                server->rate_limit_window_seconds = 0;
                free_rate_limit_entries(server);
            }
            free_runtime_value(handle);
            return make_bool(updated);
#else
            free_runtime_value(handle);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_accept_once")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value port = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(port, VALUE_NUMBER, diagnostic, expr->token, "webserver_accept_once needs a number port")) {
                free_runtime_value(port);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            int64_t handle = accept_persistent_web_once(port.as.number);
            free_runtime_value(port);
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = duplicate_cstring((handle != 0 && g_last_active_server != NULL && g_last_active_server->last_path != NULL)
                                                     ? g_last_active_server->last_path
                                                     : "");
            if (result.as.string == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, builtin_name, "failed to allocate text");
                return make_nothing();
            }
            return result;
#else
            free_runtime_value(port);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_reply_last")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value body = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(body, VALUE_STRING, diagnostic, expr->token, "webserver_reply_last needs a text body")) {
                free_runtime_value(body);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            bool replied = reply_persistent_web_request(g_last_active_server, body.as.string);
            if (g_last_one_shot_server != 0) {
                PersistentWebServer *one_shot = find_persistent_server(g_last_one_shot_server);
                close_persistent_server(one_shot);
            }
            free_runtime_value(body);
            return make_bool(replied);
#else
            free_runtime_value(body);
            *ok = fail_builtin(diagnostic, expr->token, builtin_name, "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "winapi_sleep")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value ms = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(ms, VALUE_NUMBER, diagnostic, expr->token, "winapi_sleep needs a number")) {
                free_runtime_value(ms);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            Sleep((DWORD)(ms.as.number < 0 ? 0 : ms.as.number));
#endif
            free_runtime_value(ms);
            return make_nothing();
        }
        if (token_matches(name, "winapi_shell")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value command = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(command, VALUE_STRING, diagnostic, expr->token, "winapi_shell needs a text command")) {
                free_runtime_value(command);
                *ok = false;
                return make_nothing();
            }
            int exit_code = system(command.as.string);
            free_runtime_value(command);
            return make_number(exit_code);
        }
        if (token_matches(name, "unsafe_shell_capture")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value command = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(command, VALUE_STRING, diagnostic, expr->token, "unsafe_shell_capture needs a text command")) {
                free_runtime_value(command);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            char *output = shell_capture_text(command.as.string);
            free_runtime_value(command);
            if (output == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "unsafe_shell_capture", "failed to capture command output");
                return make_nothing();
            }
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = output;
            return result;
#else
            free_runtime_value(command);
            *ok = fail_builtin(diagnostic, expr->token, "unsafe_shell_capture", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "winapi_open")) {
            if (!argument_count_is(expr, 1, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value target = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (!require_kind(target, VALUE_STRING, diagnostic, expr->token, "winapi_open needs a text target")) {
                free_runtime_value(target);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            intptr_t code = (intptr_t)ShellExecuteA(NULL, "open", target.as.string, NULL, NULL, SW_SHOWNORMAL);
            free_runtime_value(target);
            return make_bool(code > 32);
#else
            free_runtime_value(target);
            *ok = fail_builtin(diagnostic, expr->token, "winapi_open", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "winapi_message")) {
            if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value title = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value text = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(title);
                return make_nothing();
            }
            if (!require_kind(title, VALUE_STRING, diagnostic, expr->token, "winapi_message needs a text title") ||
                !require_kind(text, VALUE_STRING, diagnostic, expr->token, "winapi_message needs a text body")) {
                free_runtime_value(title);
                free_runtime_value(text);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            int code = MessageBoxA(NULL, text.as.string, title.as.string, MB_OK | MB_ICONINFORMATION);
            free_runtime_value(title);
            free_runtime_value(text);
            return make_number(code);
#else
            free_runtime_value(title);
            free_runtime_value(text);
            *ok = fail_builtin(diagnostic, expr->token, "winapi_message", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
        if (token_matches(name, "webserver_reply_once")) {
            if (!argument_count_is(expr, 2, diagnostic, ok, builtin_name)) {
                return make_nothing();
            }
            Value port = evaluate_expr(environment, expr->as.call.arguments.items[0], diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value body = evaluate_expr(environment, expr->as.call.arguments.items[1], diagnostic, ok);
            if (!*ok) {
                free_runtime_value(port);
                return make_nothing();
            }
            if (!require_kind(port, VALUE_NUMBER, diagnostic, expr->token, "webserver_reply_once needs a number port") ||
                !require_kind(body, VALUE_STRING, diagnostic, expr->token, "webserver_reply_once needs a text body")) {
                free_runtime_value(port);
                free_runtime_value(body);
                *ok = false;
                return make_nothing();
            }
#ifdef _WIN32
            bool served = serve_text_once_windows(port.as.number, body.as.string);
            free_runtime_value(port);
            free_runtime_value(body);
            return make_bool(served);
#else
            free_runtime_value(port);
            free_runtime_value(body);
            *ok = fail_builtin(diagnostic, expr->token, "webserver_reply_once", "is only available on Windows in this runtime");
            return make_nothing();
#endif
        }
    }

    return make_nothing();
}

static ExecResult exec_ok(void) {
    ExecResult result;
    result.ok = true;
    result.returned = false;
    result.broke = false;
    result.continued = false;
    result.value = make_nothing();
    return result;
}

static ExecResult exec_fail(Diagnostic *diagnostic, Token token, const char *message) {
    ExecResult result = exec_ok();
    result.ok = false;
    fail_at(diagnostic, token, message);
    return result;
}

static bool join_strings(Value left, Value right, Value *result) {
    size_t left_length = strlen(left.as.string);
    size_t right_length = strlen(right.as.string);
    char *buffer = (char *)malloc(left_length + right_length + 1);
    if (buffer == NULL) {
        return false;
    }
    memcpy(buffer, left.as.string, left_length);
    memcpy(buffer + left_length, right.as.string, right_length + 1);
    result->kind = VALUE_STRING;
    result->as.string = buffer;
    return true;
}

static ExecResult execute_block(Environment *parent, StmtList statements, Diagnostic *diagnostic) {
    Environment *environment = new_environment(parent);
    if (environment == NULL) {
        return exec_fail(diagnostic, statements.count > 0 ? statements.items[0]->token : (Token){0}, "failed to create scope");
    }

    ExecResult result = exec_ok();
    for (size_t index = 0; index < statements.count; ++index) {
        result = execute_stmt(environment, statements.items[index], diagnostic);
        if (!result.ok || result.returned || result.broke || result.continued) {
            break;
        }
    }

    free_environment(environment);
    return result;
}

static Value evaluate_extern_call(Environment *environment, Function *function, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    if (!require_unsafe(expr->token, diagnostic, "extern task", ok)) {
        return make_nothing();
    }
#ifndef _WIN32
    ABEN_UNUSED(environment);
    ABEN_UNUSED(function);
    *ok = fail_builtin(diagnostic, expr->token, "extern task", "is only available on Windows in this runtime");
    return make_nothing();
#else
    Stmt *declaration = function->extern_stmt;
    if (declaration == NULL || declaration->kind != STMT_EXTERN_TASK) {
        *ok = fail_at(diagnostic, expr->token, "invalid extern task");
        return make_nothing();
    }

    const char *library_path = declaration->as.extern_task.library_path;
    Value library_value = make_nothing();
    if (library_path == NULL) {
        char *library_name = duplicate_token(declaration->as.extern_task.library_name);
        bool found = false;
        if (library_name == NULL) {
            *ok = fail_at(diagnostic, expr->token, "failed to resolve extern library");
            return make_nothing();
        }
        library_value = lookup_binding(function->closure, library_name, &found);
        free(library_name);
        if (!found || library_value.kind != VALUE_STRING) {
            free_runtime_value(library_value);
            *ok = fail_at(diagnostic, expr->token, "unknown extern library alias");
            return make_nothing();
        }
        library_path = library_value.as.string;
    }

    HMODULE library = LoadLibraryA(library_path != NULL ? library_path : "");
    if (library == NULL) {
        free_runtime_value(library_value);
        *ok = fail_builtin(diagnostic, expr->token, "extern task", "failed to load library");
        return make_nothing();
    }

    FARPROC symbol = GetProcAddress(library, declaration->as.extern_task.symbol_name);
    if (symbol == NULL) {
        FreeLibrary(library);
        free_runtime_value(library_value);
        *ok = fail_builtin(diagnostic, expr->token, "extern task", "failed to resolve symbol");
        return make_nothing();
    }

    int64_t raw_args[6] = {0, 0, 0, 0, 0, 0};
    Value values[6];
    memset(values, 0, sizeof(values));
    for (size_t index = 0; index < declaration->as.extern_task.parameter_count; ++index) {
        values[index] = evaluate_expr(environment, expr->as.call.arguments.items[index], diagnostic, ok);
        if (!*ok) {
            for (size_t inner = 0; inner <= index; ++inner) {
                free_runtime_value(values[inner]);
            }
            FreeLibrary(library);
            free_runtime_value(library_value);
            return make_nothing();
        }
        switch (declaration->as.extern_task.parameter_types[index]) {
            case FFI_TYPE_CSTRING:
                if (values[index].kind == VALUE_STRING) {
                    raw_args[index] = (int64_t)(intptr_t)values[index].as.string;
                } else if (values[index].kind == VALUE_NUMBER) {
                    raw_args[index] = values[index].as.number;
                } else {
                    for (size_t inner = 0; inner <= index; ++inner) {
                        free_runtime_value(values[inner]);
                    }
                    FreeLibrary(library);
                    free_runtime_value(library_value);
                    *ok = fail_builtin(diagnostic, expr->token, "extern task", "cstring argument needs text or pointer number");
                    return make_nothing();
                }
                break;
            case FFI_TYPE_BOOL:
                if (values[index].kind == VALUE_BOOL) {
                    raw_args[index] = values[index].as.boolean ? 1 : 0;
                } else if (values[index].kind == VALUE_NUMBER) {
                    raw_args[index] = values[index].as.number;
                } else {
                    for (size_t inner = 0; inner <= index; ++inner) {
                        free_runtime_value(values[inner]);
                    }
                    FreeLibrary(library);
                    free_runtime_value(library_value);
                    *ok = fail_builtin(diagnostic, expr->token, "extern task", "bool argument needs yes/no or number");
                    return make_nothing();
                }
                break;
            case FFI_TYPE_PTR:
            case FFI_TYPE_NUMBER:
            default:
                if (values[index].kind != VALUE_NUMBER) {
                    for (size_t inner = 0; inner <= index; ++inner) {
                        free_runtime_value(values[inner]);
                    }
                    FreeLibrary(library);
                    free_runtime_value(library_value);
                    *ok = fail_builtin(diagnostic, expr->token, "extern task", "numeric ffi arguments need number values");
                    return make_nothing();
                }
                raw_args[index] = values[index].as.number;
                break;
        }
    }

    int64_t raw_result = 0;
    switch (declaration->as.extern_task.parameter_count) {
        case 0: raw_result = ((AbenFfiCall0)address_to_pointer((int64_t)(intptr_t)symbol))(); break;
        case 1: raw_result = ((AbenFfiCall1)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0]); break;
        case 2: raw_result = ((AbenFfiCall2)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0], raw_args[1]); break;
        case 3: raw_result = ((AbenFfiCall3)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0], raw_args[1], raw_args[2]); break;
        case 4: raw_result = ((AbenFfiCall4)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0], raw_args[1], raw_args[2], raw_args[3]); break;
        case 5: raw_result = ((AbenFfiCall5)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0], raw_args[1], raw_args[2], raw_args[3], raw_args[4]); break;
        case 6: raw_result = ((AbenFfiCall6)address_to_pointer((int64_t)(intptr_t)symbol))(raw_args[0], raw_args[1], raw_args[2], raw_args[3], raw_args[4], raw_args[5]); break;
        default:
            *ok = fail_builtin(diagnostic, expr->token, "extern task", "interpreter supports up to 6 ffi arguments");
            raw_result = 0;
            break;
    }

    for (size_t index = 0; index < declaration->as.extern_task.parameter_count; ++index) {
        free_runtime_value(values[index]);
    }
    free_runtime_value(library_value);
    if (!*ok) {
        FreeLibrary(library);
        return make_nothing();
    }

    switch (declaration->as.extern_task.return_type) {
        case FFI_TYPE_CSTRING: {
            FARPROC maybe_free = GetProcAddress(library, "aben_free_text");
            Value result = make_nothing();
            result.kind = VALUE_STRING;
            result.as.string = raw_result == 0 ? duplicate_cstring("") : duplicate_cstring((const char *)address_to_pointer(raw_result));
            if (maybe_free != NULL && raw_result != 0) {
                ((AbenFfiCall1)maybe_free)(raw_result);
            }
            FreeLibrary(library);
            if (result.as.string == NULL) {
                *ok = fail_builtin(diagnostic, expr->token, "extern task", "failed to copy cstring result");
                return make_nothing();
            }
            return result;
        }
        case FFI_TYPE_BOOL:
            FreeLibrary(library);
            return make_bool(raw_result != 0);
        case FFI_TYPE_VOID:
            FreeLibrary(library);
            return make_nothing();
        case FFI_TYPE_PTR:
        case FFI_TYPE_NUMBER:
        default:
            FreeLibrary(library);
            return make_number(raw_result);
    }
#endif
}

static Value evaluate_call(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    bool handled = false;
    Value builtin = evaluate_builtin_call(environment, expr, diagnostic, ok, &handled);
    if (handled) {
        return builtin;
    }

    Value callee = evaluate_expr(environment, expr->as.call.callee, diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }
    if (callee.kind != VALUE_FUNCTION) {
        *ok = fail_at(diagnostic, expr->token, "can only call a task");
        free_runtime_value(callee);
        return make_nothing();
    }

    Function *function = callee.as.function;
    if (function->parameter_count != expr->as.call.arguments.count) {
        *ok = fail_at(diagnostic, expr->token, "wrong number of arguments for task call");
        free_runtime_value(callee);
        return make_nothing();
    }

    if (function->is_extern) {
        Value value = evaluate_extern_call(environment, function, expr, diagnostic, ok);
        free_runtime_value(callee);
        return value;
    }

    Value *arguments = function->parameter_count == 0 ? NULL : (Value *)calloc(function->parameter_count, sizeof(Value));
    if (function->parameter_count > 0 && arguments == NULL) {
        *ok = fail_at(diagnostic, expr->token, "failed to allocate task arguments");
        free_runtime_value(callee);
        return make_nothing();
    }
    for (size_t index = 0; index < function->parameter_count; ++index) {
        arguments[index] = evaluate_expr(environment, expr->as.call.arguments.items[index], diagnostic, ok);
        if (!*ok) {
            free_value_array(arguments, function->parameter_count);
            free(arguments);
            free_runtime_value(callee);
            return make_nothing();
        }
    }

    Value value = make_nothing();
    *ok = invoke_aben_task_with_values(function, arguments, function->parameter_count, diagnostic, &value);
    free_value_array(arguments, function->parameter_count);
    free(arguments);
    free_runtime_value(callee);
    return value;
}

static Value evaluate_expr(Environment *environment, Expr *expr, Diagnostic *diagnostic, bool *ok) {
    switch (expr->kind) {
        case EXPR_LITERAL:
            switch (expr->as.literal.kind) {
                case LITERAL_NUMBER:
                    return make_number(expr->as.literal.number);
                case LITERAL_STRING: {
                    Value value = make_nothing();
                    value.kind = VALUE_STRING;
                    value.as.string = duplicate_cstring(expr->as.literal.string);
                    if (value.as.string == NULL) {
                        *ok = fail_at(diagnostic, expr->token, "failed to allocate string");
                        return make_nothing();
                    }
                    return value;
                }
                case LITERAL_BOOL:
                    return make_bool(expr->as.literal.boolean);
                case LITERAL_NOTHING:
                    return make_nothing();
            }
            break;
        case EXPR_VARIABLE: {
            char *name = duplicate_token(expr->as.variable.name);
            if (name == NULL) {
                *ok = fail_at(diagnostic, expr->token, "failed to read variable name");
                return make_nothing();
            }
            bool found = false;
            Value value = lookup_binding(environment, name, &found);
            free(name);
            if (!found) {
                *ok = fail_at(diagnostic, expr->token, "unknown name");
                return make_nothing();
            }
            return value;
        }
        case EXPR_ASSIGN:
            *ok = fail_at(diagnostic, expr->token, "assignment expressions are not supported");
            return make_nothing();
        case EXPR_GROUPING:
            return evaluate_expr(environment, expr->as.grouping.expression, diagnostic, ok);
        case EXPR_LAUNCH:
#ifdef _WIN32
            return spawn_launch_task(environment, expr, diagnostic, ok);
#else
            *ok = fail_at(diagnostic, expr->token, "launch is only available on Windows in this runtime");
            return make_nothing();
#endif
        case EXPR_ARRAY: {
            Value value = make_nothing();
            value.kind = VALUE_ARRAY;
            value.as.array.count = expr->as.array.elements.count;
            value.as.array.items = value.as.array.count == 0 ? NULL : (Value *)calloc(value.as.array.count, sizeof(Value));
            if (value.as.array.count > 0 && value.as.array.items == NULL) {
                *ok = fail_at(diagnostic, expr->token, "failed to allocate array");
                return make_nothing();
            }
            for (size_t index = 0; index < value.as.array.count; ++index) {
                value.as.array.items[index] = evaluate_expr(environment, expr->as.array.elements.items[index], diagnostic, ok);
                if (!*ok) {
                    free_runtime_value(value);
                    return make_nothing();
                }
            }
            return value;
        }
        case EXPR_RECORD_INIT: {
            char *name = duplicate_token(expr->as.record_init.name);
            if (name == NULL) {
                *ok = fail_at(diagnostic, expr->token, "failed to read record name");
                return make_nothing();
            }
            bool found = false;
            Value record_type_value = lookup_binding(environment, name, &found);
            free(name);
            if (!found || record_type_value.kind != VALUE_RECORD_TYPE) {
                free_runtime_value(record_type_value);
                *ok = fail_at(diagnostic, expr->token, "unknown record type");
                return make_nothing();
            }

            RecordInstance *instance = (RecordInstance *)calloc(1, sizeof(RecordInstance));
            if (instance == NULL) {
                free_runtime_value(record_type_value);
                *ok = fail_at(diagnostic, expr->token, "failed to create record");
                return make_nothing();
            }
            instance->type = record_type_value.as.record_type;
            if (instance->type->field_count > 0) {
                instance->fields = (Value *)calloc(instance->type->field_count, sizeof(Value));
                if (instance->fields == NULL) {
                    free(instance);
                    free_runtime_value(record_type_value);
                    *ok = fail_at(diagnostic, expr->token, "failed to allocate record fields");
                    return make_nothing();
                }
                for (size_t index = 0; index < instance->type->field_count; ++index) {
                    instance->fields[index] = make_nothing();
                }
            }

            for (size_t index = 0; index < expr->as.record_init.fields.count; ++index) {
                FieldInit field = expr->as.record_init.fields.items[index];
                int field_index = find_record_field_index(instance->type, field.name);
                if (field_index < 0) {
                    free_runtime_value(make_record_instance(instance));
                    free_runtime_value(record_type_value);
                    *ok = fail_at(diagnostic, expr->token, "unknown record field in make");
                    return make_nothing();
                }
                Value field_value = evaluate_expr(environment, field.value, diagnostic, ok);
                if (!*ok) {
                    free_runtime_value(field_value);
                    free_runtime_value(make_record_instance(instance));
                    free_runtime_value(record_type_value);
                    return make_nothing();
                }
                free_runtime_value(instance->fields[field_index]);
                instance->fields[field_index] = field_value;
            }

            free_runtime_value(record_type_value);
            return make_record_instance(instance);
        }
        case EXPR_INDEX: {
            Value target = evaluate_expr(environment, expr->as.index.target, diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            Value index = evaluate_expr(environment, expr->as.index.index, diagnostic, ok);
            if (!*ok) {
                free_runtime_value(target);
                return make_nothing();
            }
            if (target.kind != VALUE_ARRAY || index.kind != VALUE_NUMBER) {
                free_runtime_value(target);
                free_runtime_value(index);
                *ok = fail_at(diagnostic, expr->token, "indexing needs an array and a number");
                return make_nothing();
            }
            if (index.as.number < 0 || (size_t)index.as.number >= target.as.array.count) {
                free_runtime_value(target);
                free_runtime_value(index);
                *ok = fail_at(diagnostic, expr->token, "array index is out of range");
                return make_nothing();
            }
            Value result = copy_value(target.as.array.items[index.as.number]);
            free_runtime_value(target);
            free_runtime_value(index);
            return result;
        }
        case EXPR_FIELD: {
            Value target = evaluate_expr(environment, expr->as.field.target, diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (target.kind == VALUE_CHOICE_TYPE) {
                int variant_index = find_choice_variant_index(target.as.choice_type, expr->as.field.name);
                if (variant_index < 0) {
                    free_runtime_value(target);
                    *ok = fail_at(diagnostic, expr->token, "unknown choice variant");
                    return make_nothing();
                }
                Value result = make_number(target.as.choice_type->variant_values[variant_index]);
                free_runtime_value(target);
                return result;
            }
            if (target.kind != VALUE_RECORD_INSTANCE) {
                free_runtime_value(target);
                *ok = fail_at(diagnostic, expr->token, "field target is not a structure or choice");
                return make_nothing();
            }
            int field_index = find_record_field_index(target.as.record_instance->type, expr->as.field.name);
            if (field_index < 0) {
                free_runtime_value(target);
                *ok = fail_at(diagnostic, expr->token, "unknown record field");
                return make_nothing();
            }
            Value result = copy_value(target.as.record_instance->fields[field_index]);
            free_runtime_value(target);
            return result;
        }
        case EXPR_CALL:
            return evaluate_call(environment, expr, diagnostic, ok);
        case EXPR_UNARY: {
            Value right = evaluate_expr(environment, expr->as.unary.right, diagnostic, ok);
            if (!*ok) {
                return make_nothing();
            }
            if (expr->as.unary.op.type == TOKEN_MINUS) {
                if (!require_kind(right, VALUE_NUMBER, diagnostic, expr->as.unary.op, "expected a number")) {
                    free_runtime_value(right);
                    *ok = false;
                    return make_nothing();
                }
                int64_t result = -right.as.number;
                free_runtime_value(right);
                return make_number(result);
            }
            if (expr->as.unary.op.type == TOKEN_BANG) {
                if (!require_kind(right, VALUE_BOOL, diagnostic, expr->as.unary.op, "expected yes or no")) {
                    free_runtime_value(right);
                    *ok = false;
                    return make_nothing();
                }
                bool result = !right.as.boolean;
                free_runtime_value(right);
                return make_bool(result);
            }
            free_runtime_value(right);
            *ok = fail_at(diagnostic, expr->token, "unsupported unary operator");
            return make_nothing();
        }
        case EXPR_BINARY:
            break;
    }

    Value left = evaluate_expr(environment, expr->as.binary.left, diagnostic, ok);
    if (!*ok) {
        return make_nothing();
    }

    if (expr->as.binary.op.type == TOKEN_AND || expr->as.binary.op.type == TOKEN_OR) {
        if (!require_kind(left, VALUE_BOOL, diagnostic, expr->as.binary.op, "expected yes or no")) {
            free_runtime_value(left);
            *ok = false;
            return make_nothing();
        }
        if (expr->as.binary.op.type == TOKEN_AND && !left.as.boolean) {
            return left;
        }
        if (expr->as.binary.op.type == TOKEN_OR && left.as.boolean) {
            return left;
        }
    }

    Value right = evaluate_expr(environment, expr->as.binary.right, diagnostic, ok);
    if (!*ok) {
        free_runtime_value(left);
        return make_nothing();
    }

    switch (expr->as.binary.op.type) {
        case TOKEN_PLUS:
            if (left.kind == VALUE_NUMBER && right.kind == VALUE_NUMBER) {
                int64_t result = left.as.number + right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_number(result);
            }
            if (left.kind == VALUE_STRING && right.kind == VALUE_STRING) {
                Value result = make_nothing();
                if (!join_strings(left, right, &result)) {
                    free_runtime_value(left);
                    free_runtime_value(right);
                    *ok = fail_at(diagnostic, expr->token, "failed to join strings");
                    return make_nothing();
                }
                free_runtime_value(left);
                free_runtime_value(right);
                return result;
            }
            *ok = fail_at(diagnostic, expr->token, "operator '+' needs two numbers or two strings");
            break;
        case TOKEN_MINUS:
        case TOKEN_STAR:
        case TOKEN_SLASH:
        case TOKEN_PERCENT:
        case TOKEN_GREATER:
        case TOKEN_GREATER_EQUAL:
        case TOKEN_LESS:
        case TOKEN_LESS_EQUAL:
            if (!require_kind(left, VALUE_NUMBER, diagnostic, expr->as.binary.op, "expected a number") ||
                !require_kind(right, VALUE_NUMBER, diagnostic, expr->as.binary.op, "expected a number")) {
                *ok = false;
                break;
            }
            if (expr->as.binary.op.type == TOKEN_MINUS) {
                int64_t result = left.as.number - right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_number(result);
            }
            if (expr->as.binary.op.type == TOKEN_STAR) {
                int64_t result = left.as.number * right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_number(result);
            }
            if (expr->as.binary.op.type == TOKEN_SLASH) {
                if (right.as.number == 0) {
                    *ok = fail_at(diagnostic, expr->token, "cannot divide by zero");
                    break;
                }
                int64_t result = left.as.number / right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_number(result);
            }
            if (expr->as.binary.op.type == TOKEN_PERCENT) {
                if (right.as.number == 0) {
                    *ok = fail_at(diagnostic, expr->token, "cannot mod by zero");
                    break;
                }
                int64_t result = left.as.number % right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_number(result);
            }
            if (expr->as.binary.op.type == TOKEN_GREATER) {
                bool result = left.as.number > right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_bool(result);
            }
            if (expr->as.binary.op.type == TOKEN_GREATER_EQUAL) {
                bool result = left.as.number >= right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_bool(result);
            }
            if (expr->as.binary.op.type == TOKEN_LESS) {
                bool result = left.as.number < right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_bool(result);
            }
            {
                bool result = left.as.number <= right.as.number;
                free_runtime_value(left);
                free_runtime_value(right);
                return make_bool(result);
            }
        case TOKEN_EQUAL_EQUAL: {
            bool result = value_equals(left, right);
            free_runtime_value(left);
            free_runtime_value(right);
            return make_bool(result);
        }
        case TOKEN_BANG_EQUAL: {
            bool result = !value_equals(left, right);
            free_runtime_value(left);
            free_runtime_value(right);
            return make_bool(result);
        }
        case TOKEN_AND:
        case TOKEN_OR:
            if (!require_kind(right, VALUE_BOOL, diagnostic, expr->as.binary.op, "expected yes or no")) {
                *ok = false;
                break;
            }
            {
                bool result = expr->as.binary.op.type == TOKEN_AND ? (left.as.boolean && right.as.boolean)
                                                                   : (left.as.boolean || right.as.boolean);
                free_runtime_value(left);
                free_runtime_value(right);
                return make_bool(result);
            }
        default:
            *ok = fail_at(diagnostic, expr->token, "unsupported operator");
            break;
    }

    free_runtime_value(left);
    free_runtime_value(right);
    return make_nothing();
}

static ExecResult execute_stmt(Environment *environment, Stmt *stmt, Diagnostic *diagnostic) {
    switch (stmt->kind) {
        case STMT_EXPR: {
            bool ok = true;
            Value value = evaluate_expr(environment, stmt->as.expr.expression, diagnostic, &ok);
            free_runtime_value(value);
            return ok ? exec_ok() : exec_fail(diagnostic, stmt->token, diagnostic->message);
        }
        case STMT_IMPORT:
            return exec_fail(diagnostic, stmt->token, "imports must be resolved before execution");
        case STMT_EXTERN_LIBRARY: {
            char *name = duplicate_token(stmt->as.extern_library.name);
            Value value = make_nothing();
            value.kind = VALUE_STRING;
            value.as.string = duplicate_cstring(stmt->as.extern_library.path);
            if (name == NULL || value.as.string == NULL || !define_binding_with_lock(environment, name, value, true)) {
                free(name);
                free_runtime_value(value);
                return exec_fail(diagnostic, stmt->token, "failed to store extern library");
            }
            free(name);
            return exec_ok();
        }
        case STMT_EXTERN_TASK: {
            Function *function = (Function *)calloc(1, sizeof(Function));
            if (function == NULL) {
                return exec_fail(diagnostic, stmt->token, "failed to create extern task");
            }
            function->name = duplicate_token(stmt->as.extern_task.name);
            function->parameter_count = stmt->as.extern_task.parameter_count;
            function->parameters = stmt->as.extern_task.parameters;
            function->closure = environment;
            function->is_extern = true;
            function->extern_stmt = stmt;

            Value value = make_nothing();
            value.kind = VALUE_FUNCTION;
            value.as.function = function;
            if (function->name == NULL || !define_binding_with_lock(environment, function->name, value, true)) {
                free(function->name);
                free(function);
                return exec_fail(diagnostic, stmt->token, "failed to store extern task");
            }
            return exec_ok();
        }
        case STMT_RECORD: {
            RecordType *record_type = create_record_type(stmt->as.record_stmt.name, stmt->as.record_stmt.fields, stmt->as.record_stmt.field_count);
            if (record_type == NULL) {
                return exec_fail(diagnostic, stmt->token, "failed to create record");
            }
            Value value = make_record_type(record_type);
            if (!define_binding_with_lock(environment, record_type->name, value, true)) {
                free_runtime_value(value);
                return exec_fail(diagnostic, stmt->token, "failed to store record");
            }
            return exec_ok();
        }
        case STMT_CHOICE: {
            ChoiceType *choice_type = create_choice_type(stmt->as.choice_stmt.name,
                                                         stmt->as.choice_stmt.variants,
                                                         stmt->as.choice_stmt.variant_count);
            if (choice_type == NULL) {
                return exec_fail(diagnostic, stmt->token, "failed to create choice");
            }
            Value value = make_choice_type(choice_type);
            if (!define_binding_with_lock(environment, choice_type->name, value, true)) {
                return exec_fail(diagnostic, stmt->token, "failed to store choice");
            }
            return exec_ok();
        }
        case STMT_HOLD: {
            bool ok = true;
            Value value = evaluate_expr(environment, stmt->as.hold.initializer, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            char *name = duplicate_token(stmt->as.hold.name);
            if (name == NULL || !define_binding_with_lock(environment, name, value, stmt->as.hold.is_locked)) {
                free(name);
                free_runtime_value(value);
                return exec_fail(diagnostic, stmt->token, "failed to create variable");
            }
            free(name);
            return exec_ok();
        }
        case STMT_CHANGE: {
            bool ok = true;
            Value *slot = resolve_lvalue(environment, stmt->as.change.target, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            Value value = evaluate_expr(environment, stmt->as.change.value, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            free_runtime_value(*slot);
            *slot = value;
            return exec_ok();
        }
        case STMT_SHOW: {
            bool ok = true;
            Value value = evaluate_expr(environment, stmt->as.show.expression, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            print_value_with_mode(value, stmt->as.show.newline);
            free_runtime_value(value);
            return exec_ok();
        }
        case STMT_BLOCK:
            return execute_block(environment, stmt->as.block.statements, diagnostic);
        case STMT_SAFETYDISABLED: {
            g_unsafe_depth += 1;
            ExecResult result = execute_block(environment, stmt->as.block.statements, diagnostic);
            g_unsafe_depth -= 1;
            return result;
        }
        case STMT_IF: {
            bool ok = true;
            Value condition = evaluate_expr(environment, stmt->as.if_stmt.condition, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            if (!require_kind(condition, VALUE_BOOL, diagnostic, stmt->token, "if needs yes or no")) {
                free_runtime_value(condition);
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            bool run_then = condition.as.boolean;
            free_runtime_value(condition);
            if (run_then) {
                return execute_stmt(environment, stmt->as.if_stmt.then_branch, diagnostic);
            }
            if (stmt->as.if_stmt.else_branch != NULL) {
                return execute_stmt(environment, stmt->as.if_stmt.else_branch, diagnostic);
            }
            return exec_ok();
        }
        case STMT_WHILE: {
            for (;;) {
                bool ok = true;
                Value condition = evaluate_expr(environment, stmt->as.while_stmt.condition, diagnostic, &ok);
                if (!ok) {
                    return exec_fail(diagnostic, stmt->token, diagnostic->message);
                }
                if (!require_kind(condition, VALUE_BOOL, diagnostic, stmt->token, "loop while needs yes or no")) {
                    free_runtime_value(condition);
                    return exec_fail(diagnostic, stmt->token, diagnostic->message);
                }
                bool should_continue = condition.as.boolean;
                free_runtime_value(condition);
                if (!should_continue) {
                    return exec_ok();
                }
                ExecResult body = execute_stmt(environment, stmt->as.while_stmt.body, diagnostic);
                if (!body.ok || body.returned) {
                    return body;
                }
                if (body.broke) {
                    return exec_ok();
                }
                if (body.continued) {
                    continue;
                }
            }
        }
        case STMT_REPEAT: {
            bool ok = true;
            Value count = evaluate_expr(environment, stmt->as.repeat_stmt.count, diagnostic, &ok);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            if (!require_kind(count, VALUE_NUMBER, diagnostic, stmt->token, "loop times needs a number")) {
                free_runtime_value(count);
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
            if (count.as.number < 0) {
                free_runtime_value(count);
                return exec_fail(diagnostic, stmt->token, "loop times count cannot be negative");
            }
            int64_t iterations = count.as.number;
            free_runtime_value(count);
            for (int64_t index = 0; index < iterations; ++index) {
                ExecResult body = execute_stmt(environment, stmt->as.repeat_stmt.body, diagnostic);
                if (!body.ok || body.returned) {
                    return body;
                }
                if (body.broke) {
                    return exec_ok();
                }
                if (body.continued) {
                    continue;
                }
            }
            return exec_ok();
        }
        case STMT_TASK: {
            Function *function = (Function *)calloc(1, sizeof(Function));
            if (function == NULL) {
                return exec_fail(diagnostic, stmt->token, "failed to create task");
            }
            function->name = duplicate_token(stmt->as.task.name);
            function->parameter_count = stmt->as.task.parameter_count;
            function->parameters = stmt->as.task.parameters;
            function->body = stmt->as.task.body;
            function->closure = environment;
            function->is_extern = false;
            function->extern_stmt = NULL;

            Value value = make_nothing();
            value.kind = VALUE_FUNCTION;
            value.as.function = function;
            if (function->name == NULL || !define_binding_with_lock(environment, function->name, value, true)) {
                free(function->name);
                free(function);
                return exec_fail(diagnostic, stmt->token, "failed to store task");
            }
            return exec_ok();
        }
        case STMT_GIVE: {
            ExecResult result = exec_ok();
            result.returned = true;
            if (stmt->as.give.value != NULL) {
                bool ok = true;
                result.value = evaluate_expr(environment, stmt->as.give.value, diagnostic, &ok);
                result.ok = ok;
            }
            return result;
        }
        case STMT_BREAK: {
            ExecResult result = exec_ok();
            result.broke = true;
            return result;
        }
        case STMT_CONTINUE: {
            ExecResult result = exec_ok();
            result.continued = true;
            return result;
        }
        case STMT_MEANWHILE: {
            bool ok = true;
            if (stmt->as.meanwhile_stmt.call == NULL ||
                stmt->as.meanwhile_stmt.call->kind != EXPR_CALL) {
                return exec_fail(diagnostic, stmt->token, "meanwhile needs a task call");
            }
#ifdef _WIN32
            if (!spawn_meanwhile_task(environment, stmt->as.meanwhile_stmt.call, diagnostic, &ok)) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
#else
            Value value = evaluate_expr(environment, stmt->as.meanwhile_stmt.call, diagnostic, &ok);
            free_runtime_value(value);
            if (!ok) {
                return exec_fail(diagnostic, stmt->token, diagnostic->message);
            }
#endif
            return exec_ok();
        }
    }

    return exec_fail(diagnostic, stmt->token, "unsupported statement");
}

static Environment *build_program_environment(const Program *program, Diagnostic *diagnostic, bool *ok) {
    Environment *global = new_environment(NULL);
    if (global == NULL) {
        diagnostic->message = "failed to create global environment";
        diagnostic->line = 1;
        diagnostic->column = 1;
        *ok = false;
        return NULL;
    }

    for (size_t index = 0; index < program->statements.count; ++index) {
        ExecResult result = execute_stmt(global, program->statements.items[index], diagnostic);
        if (!result.ok) {
            *ok = false;
            free_environment(global);
            return NULL;
        }
        if (result.returned) {
            free_runtime_value(result.value);
            *ok = fail_at(diagnostic, program->statements.items[index]->token, "give can only be used inside a task");
            free_environment(global);
            return NULL;
        }
        if (result.broke || result.continued) {
            *ok = fail_at(diagnostic, program->statements.items[index]->token, "break/continue can only be used inside a loop");
            free_environment(global);
            return NULL;
        }
    }

    *ok = true;
    return global;
}

static Stmt *find_shared_task_by_index(const Program *program, size_t export_index) {
    size_t current = 0;
    for (size_t index = 0; index < program->statements.count; ++index) {
        Stmt *stmt = program->statements.items[index];
        if (stmt->kind != STMT_TASK || !stmt->as.task.is_shared) {
            continue;
        }
        if (current == export_index) {
            return stmt;
        }
        current += 1;
    }
    return NULL;
}

static bool marshal_export_argument(FfiType type, int64_t raw, Value *out_value, Diagnostic *diagnostic) {
    *out_value = make_nothing();
    switch (type) {
        case FFI_TYPE_NUMBER:
        case FFI_TYPE_PTR:
            *out_value = make_number(raw);
            return true;
        case FFI_TYPE_BOOL:
            *out_value = make_bool(raw != 0);
            return true;
        case FFI_TYPE_CSTRING:
            out_value->kind = VALUE_STRING;
            out_value->as.string = duplicate_cstring(raw != 0 ? (const char *)(intptr_t)raw : "");
            if (out_value->as.string == NULL) {
                diagnostic->message = "failed to copy cstring export argument";
                diagnostic->line = 1;
                diagnostic->column = 1;
                return false;
            }
            return true;
        case FFI_TYPE_VOID:
            diagnostic->message = "shared task parameters cannot use void";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
    }
    return false;
}

static bool convert_export_result(Value value, FfiType return_type, int64_t *out_result, Diagnostic *diagnostic) {
    *out_result = 0;
    switch (return_type) {
        case FFI_TYPE_VOID:
            return true;
        case FFI_TYPE_NUMBER:
        case FFI_TYPE_PTR:
            if (value.kind == VALUE_NUMBER) {
                *out_result = value.as.number;
                return true;
            }
            if (value.kind == VALUE_BOOL) {
                *out_result = value.as.boolean ? 1 : 0;
                return true;
            }
            diagnostic->message = "shared task return type mismatch";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        case FFI_TYPE_BOOL:
            if (value.kind == VALUE_BOOL) {
                *out_result = value.as.boolean ? 1 : 0;
                return true;
            }
            if (value.kind == VALUE_NUMBER) {
                *out_result = value.as.number != 0 ? 1 : 0;
                return true;
            }
            diagnostic->message = "shared task return type mismatch";
            diagnostic->line = 1;
            diagnostic->column = 1;
            return false;
        case FFI_TYPE_CSTRING: {
            if (value.kind != VALUE_STRING) {
                diagnostic->message = "shared task return type mismatch";
                diagnostic->line = 1;
                diagnostic->column = 1;
                return false;
            }
            char *copy = duplicate_cstring(value.as.string != NULL ? value.as.string : "");
            if (copy == NULL) {
                diagnostic->message = "failed to allocate shared task return text";
                diagnostic->line = 1;
                diagnostic->column = 1;
                return false;
            }
            *out_result = (int64_t)(intptr_t)copy;
            return true;
        }
    }
    return false;
}

bool interpret_program(const Program *program, Diagnostic *diagnostic) {
    memset(diagnostic, 0, sizeof(*diagnostic));
    g_unsafe_depth = 0;

    bool ok = true;
    Environment *global = build_program_environment(program, diagnostic, &ok);

    if (ok && global != NULL) {
        bool found = false;
        Value start = lookup_binding(global, "start", &found);
        if (found && start.kind == VALUE_FUNCTION && start.as.function->parameter_count == 0) {
            Environment *call_environment = new_environment(start.as.function->closure);
            if (call_environment == NULL) {
                ok = fail_at(diagnostic, (Token){.line = 1, .column = 1}, "failed to enter start task");
            } else {
                ExecResult result = execute_stmt(call_environment, start.as.function->body, diagnostic);
                if (!result.ok) {
                    ok = false;
                }
                if (result.returned) {
                    free_runtime_value(result.value);
                }
                if (result.broke || result.continued) {
                    ok = fail_at(diagnostic, start.as.function->body->token, "break/continue can only be used inside a loop");
                }
                free_environment(call_environment);
            }
        }
        free_runtime_value(start);
    }

#ifdef _WIN32
    wait_for_meanwhile_threads();
    wait_for_async_tasks();
#endif

    if (global != NULL) {
        free_environment(global);
    }
    return ok;
}

bool interpret_exported_task(const Program *program,
                             size_t export_index,
                             const int64_t *arguments,
                             size_t argument_count,
                             int64_t *out_result,
                             Diagnostic *diagnostic) {
    memset(diagnostic, 0, sizeof(*diagnostic));
    g_unsafe_depth = 0;

    bool ok = true;
    Environment *global = build_program_environment(program, diagnostic, &ok);
    if (!ok || global == NULL) {
        return false;
    }

    Stmt *task_stmt = find_shared_task_by_index(program, export_index);
    if (task_stmt == NULL) {
        free_environment(global);
        diagnostic->message = "unknown shared task export";
        diagnostic->line = 1;
        diagnostic->column = 1;
        return false;
    }

    char *task_name = duplicate_token(task_stmt->as.task.name);
    bool found = false;
    Value function_value = task_name != NULL ? lookup_binding(global, task_name, &found) : make_nothing();
    free(task_name);
    if (!found || function_value.kind != VALUE_FUNCTION) {
        free_runtime_value(function_value);
        free_environment(global);
        diagnostic->message = "shared task binding not available";
        diagnostic->line = task_stmt->token.line;
        diagnostic->column = task_stmt->token.column;
        return false;
    }

    if (task_stmt->as.task.parameter_count > argument_count) {
        free_runtime_value(function_value);
        free_environment(global);
        diagnostic->message = "shared task received too few arguments";
        diagnostic->line = task_stmt->token.line;
        diagnostic->column = task_stmt->token.column;
        return false;
    }

    Environment *call_environment = new_environment(function_value.as.function->closure);
    if (call_environment == NULL) {
        free_runtime_value(function_value);
        free_environment(global);
        diagnostic->message = "failed to enter shared task";
        diagnostic->line = task_stmt->token.line;
        diagnostic->column = task_stmt->token.column;
        return false;
    }

    for (size_t index = 0; index < function_value.as.function->parameter_count; ++index) {
        Value argument_value;
        if (!marshal_export_argument(task_stmt->as.task.ffi_parameter_types[index], arguments[index], &argument_value, diagnostic)) {
            free_environment(call_environment);
            free_runtime_value(function_value);
            free_environment(global);
            return false;
        }
        char *parameter_name = duplicate_token(function_value.as.function->parameters[index]);
        if (parameter_name == NULL || !define_binding(call_environment, parameter_name, argument_value)) {
            free(parameter_name);
            free_runtime_value(argument_value);
            free_environment(call_environment);
            free_runtime_value(function_value);
            free_environment(global);
            diagnostic->message = "failed to bind shared task parameter";
            diagnostic->line = task_stmt->token.line;
            diagnostic->column = task_stmt->token.column;
            return false;
        }
        free(parameter_name);
    }

    ExecResult result = execute_stmt(call_environment, function_value.as.function->body, diagnostic);
    free_environment(call_environment);
    free_runtime_value(function_value);
    free_environment(global);
    if (!result.ok) {
        return false;
    }
    if (result.broke || result.continued) {
        free_runtime_value(result.value);
        diagnostic->message = "break/continue can only be used inside a loop";
        diagnostic->line = task_stmt->token.line;
        diagnostic->column = task_stmt->token.column;
        return false;
    }

    bool converted = convert_export_result(result.value, task_stmt->as.task.ffi_return_type, out_result, diagnostic);
    free_runtime_value(result.value);
    return converted;
}
