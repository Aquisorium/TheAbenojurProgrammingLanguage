#include "native_runtime_shared.h"

int64_t aben_ffi_load_library(const char *path) {
#ifdef _WIN32
    const char *safe_path = safe_text_pointer(path);
    for (size_t index = 0; index < g_loaded_library_count; ++index) {
        if (strcmp(g_loaded_libraries[index].path, safe_path) == 0) {
            return (int64_t)(intptr_t)g_loaded_libraries[index].handle;
        }
    }
    HMODULE library = LoadLibraryA(safe_path);
    if (library == NULL) {
        return 0;
    }
    if (!ensure_loaded_libraries(g_loaded_library_count + 1)) {
        FreeLibrary(library);
        return 0;
    }
    g_loaded_libraries[g_loaded_library_count].path = duplicate_cstring(safe_path);
    if (g_loaded_libraries[g_loaded_library_count].path == NULL) {
        FreeLibrary(library);
        return 0;
    }
    g_loaded_libraries[g_loaded_library_count].handle = library;
    g_loaded_library_count += 1;
    return (int64_t)(intptr_t)library;
#else
    ABEN_UNUSED(path);
    return 0;
#endif
}

int64_t aben_ffi_free_library(int64_t library) {
#ifdef _WIN32
    if (library == 0) {
        return 0;
    }
    HMODULE handle = (HMODULE)address_to_pointer(library);
    for (size_t index = 0; index < g_loaded_symbol_count;) {
        if (g_loaded_symbols[index].library == handle) {
            free(g_loaded_symbols[index].name);
            for (size_t move = index + 1; move < g_loaded_symbol_count; ++move) {
                g_loaded_symbols[move - 1] = g_loaded_symbols[move];
            }
            g_loaded_symbol_count -= 1;
            continue;
        }
        index += 1;
    }
    for (size_t index = 0; index < g_loaded_library_count; ++index) {
        if (g_loaded_libraries[index].handle == handle) {
            bool ok = FreeLibrary(handle) ? true : false;
            free(g_loaded_libraries[index].path);
            for (size_t move = index + 1; move < g_loaded_library_count; ++move) {
                g_loaded_libraries[move - 1] = g_loaded_libraries[move];
            }
            g_loaded_library_count -= 1;
            return ok ? 1 : 0;
        }
    }
    return FreeLibrary(handle) ? 1 : 0;
#else
    ABEN_UNUSED(library);
    return 0;
#endif
}

int64_t aben_ffi_get_symbol(int64_t library, const char *name) {
#ifdef _WIN32
    HMODULE module = library != 0 ? (HMODULE)address_to_pointer(library) : GetModuleHandleA(NULL);
    if (module == NULL) {
        return 0;
    }
    const char *safe_name = safe_text_pointer(name);
    for (size_t index = 0; index < g_loaded_symbol_count; ++index) {
        if (g_loaded_symbols[index].library == module && strcmp(g_loaded_symbols[index].name, safe_name) == 0) {
            return (int64_t)(intptr_t)g_loaded_symbols[index].symbol;
        }
    }
    FARPROC symbol = GetProcAddress(module, safe_text_pointer(name));
    if (symbol != NULL && ensure_loaded_symbols(g_loaded_symbol_count + 1)) {
        g_loaded_symbols[g_loaded_symbol_count].library = module;
        g_loaded_symbols[g_loaded_symbol_count].name = duplicate_cstring(safe_name);
        g_loaded_symbols[g_loaded_symbol_count].symbol = symbol;
        if (g_loaded_symbols[g_loaded_symbol_count].name != NULL) {
            g_loaded_symbol_count += 1;
        }
    }
    return (int64_t)(intptr_t)symbol;
#else
    ABEN_UNUSED(library);
    ABEN_UNUSED(name);
    return 0;
#endif
}

int64_t aben_ffi_last_error(void) {
#ifdef _WIN32
    return (int64_t)GetLastError();
#else
    return 0;
#endif
}

const char *aben_ffi_last_error_text(void) {
#ifdef _WIN32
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
#else
    return duplicate_cstring("");
#endif
}

int64_t aben_ffi_call0(int64_t symbol) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall0)address_to_pointer(symbol))() : 0;
#else
    ABEN_UNUSED(symbol);
    return 0;
#endif
}

int64_t aben_ffi_call1(int64_t symbol, int64_t arg0) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall1)address_to_pointer(symbol))(arg0) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    return 0;
#endif
}

int64_t aben_ffi_call2(int64_t symbol, int64_t arg0, int64_t arg1) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall2)address_to_pointer(symbol))(arg0, arg1) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    return 0;
#endif
}

int64_t aben_ffi_call3(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall3)address_to_pointer(symbol))(arg0, arg1, arg2) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    ABEN_UNUSED(arg2);
    return 0;
#endif
}

int64_t aben_ffi_call4(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall4)address_to_pointer(symbol))(arg0, arg1, arg2, arg3) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    ABEN_UNUSED(arg2);
    ABEN_UNUSED(arg3);
    return 0;
#endif
}

int64_t aben_ffi_call5(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall5)address_to_pointer(symbol))(arg0, arg1, arg2, arg3, arg4) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    ABEN_UNUSED(arg2);
    ABEN_UNUSED(arg3);
    ABEN_UNUSED(arg4);
    return 0;
#endif
}

int64_t aben_ffi_call6(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5) {
#ifdef _WIN32
    return symbol != 0 ? ((AbenFfiCall6)address_to_pointer(symbol))(arg0, arg1, arg2, arg3, arg4, arg5) : 0;
#else
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    ABEN_UNUSED(arg2);
    ABEN_UNUSED(arg3);
    ABEN_UNUSED(arg4);
    ABEN_UNUSED(arg5);
    return 0;
#endif
}

int64_t aben_ffi_invoke0(const char *library, const char *symbol) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call0(proc);
}

int64_t aben_ffi_invoke1(const char *library, const char *symbol, int64_t arg0) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call1(proc, arg0);
}

int64_t aben_ffi_invoke2(const char *library, const char *symbol, int64_t arg0, int64_t arg1) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call2(proc, arg0, arg1);
}

int64_t aben_ffi_invoke3(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call3(proc, arg0, arg1, arg2);
}

int64_t aben_ffi_invoke4(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call4(proc, arg0, arg1, arg2, arg3);
}

int64_t aben_ffi_invoke5(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4) {
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return aben_ffi_call5(proc, arg0, arg1, arg2, arg3, arg4);
}

int64_t aben_ffi_invoke6(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5) {
#ifdef _WIN32
    int64_t lib = aben_ffi_load_library(library);
    int64_t proc = aben_ffi_get_symbol(lib, symbol);
    return proc != 0 ? ((AbenFfiCall6)address_to_pointer(proc))(arg0, arg1, arg2, arg3, arg4, arg5) : 0;
#else
    ABEN_UNUSED(library);
    ABEN_UNUSED(symbol);
    ABEN_UNUSED(arg0);
    ABEN_UNUSED(arg1);
    ABEN_UNUSED(arg2);
    ABEN_UNUSED(arg3);
    ABEN_UNUSED(arg4);
    ABEN_UNUSED(arg5);
    return 0;
#endif
}

#ifdef _WIN32
static const char *aben_crypto_hash_hex_impl(const wchar_t *algorithm_name, const char *text, size_t expected_size) {
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    DWORD object_length = 0;
    DWORD hash_length = 0;
    DWORD bytes_done = 0;
    PUCHAR object_buffer = NULL;
    unsigned char hash_buffer[64];
    const char *safe_text = safe_text_pointer(text);
    char *result = duplicate_cstring("");

    if (BCryptOpenAlgorithmProvider(&algorithm, algorithm_name, NULL, 0) < 0) {
        return result;
    }
    if (BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&object_length, sizeof(object_length), &bytes_done, 0) < 0 ||
        BCryptGetProperty(algorithm, BCRYPT_HASH_LENGTH, (PUCHAR)&hash_length, sizeof(hash_length), &bytes_done, 0) < 0 ||
        hash_length != expected_size || hash_length > sizeof(hash_buffer)) {
        goto cleanup_crypto;
    }
    object_buffer = (PUCHAR)malloc(object_length);
    if (object_buffer == NULL) {
        goto cleanup_crypto;
    }
    if (BCryptCreateHash(algorithm, &hash, object_buffer, object_length, NULL, 0, 0) < 0 ||
        BCryptHashData(hash, (PUCHAR)safe_text, (ULONG)strlen(safe_text), 0) < 0 ||
        BCryptFinishHash(hash, hash_buffer, hash_length, 0) < 0) {
        goto cleanup_crypto;
    }
    free(result);
    result = bytes_to_hex_string(hash_buffer, hash_length);

cleanup_crypto:
    if (hash != NULL) {
        BCryptDestroyHash(hash);
    }
    if (algorithm != NULL) {
        BCryptCloseAlgorithmProvider(algorithm, 0);
    }
    free(object_buffer);
    return result;
}
#endif

int64_t aben_crypto_random_number(void) {
#ifdef _WIN32
    uint64_t value = 0;
    if (BCryptGenRandom(NULL, (PUCHAR)&value, (ULONG)sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        return 0;
    }
    return (int64_t)(value & 0x7FFFFFFFFFFFFFFFULL);
#else
    return 0;
#endif
}

int64_t aben_crypto_random_between(int64_t low, int64_t high) {
#ifdef _WIN32
    if (high < low) {
        int64_t swap = low;
        low = high;
        high = swap;
    }
    if (low == high) {
        return low;
    }
    uint64_t value = 0;
    if (BCryptGenRandom(NULL, (PUCHAR)&value, (ULONG)sizeof(value), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        return low;
    }
    uint64_t span = (uint64_t)(high - low) + 1ULL;
    return low + (int64_t)(value % span);
#else
    ABEN_UNUSED(low);
    ABEN_UNUSED(high);
    return 0;
#endif
}

const char *aben_crypto_random_hex(int64_t size) {
#ifdef _WIN32
    if (size <= 0) {
        return duplicate_cstring("");
    }
    unsigned char *buffer = (unsigned char *)malloc((size_t)size);
    if (buffer == NULL) {
        return duplicate_cstring("");
    }
    if (BCryptGenRandom(NULL, buffer, (ULONG)size, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        free(buffer);
        return duplicate_cstring("");
    }
    char *text = bytes_to_hex_string(buffer, (size_t)size);
    free(buffer);
    return text;
#else
    ABEN_UNUSED(size);
    return duplicate_cstring("");
#endif
}

const char *aben_crypto_uuid_v4(void) {
#ifdef _WIN32
    unsigned char buffer[16];
    if (BCryptGenRandom(NULL, buffer, (ULONG)sizeof(buffer), BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        return duplicate_cstring("");
    }
    buffer[6] = (unsigned char)((buffer[6] & 0x0F) | 0x40);
    buffer[8] = (unsigned char)((buffer[8] & 0x3F) | 0x80);
    char *text = (char *)malloc(37);
    if (text == NULL) {
        return duplicate_cstring("");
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
        return duplicate_cstring("");
    }
    return text;
#else
    return duplicate_cstring("");
#endif
}

const char *aben_crypto_sha1(const char *text) {
#ifdef _WIN32
    return aben_crypto_hash_hex_impl(BCRYPT_SHA1_ALGORITHM, text, 20);
#else
    ABEN_UNUSED(text);
    return duplicate_cstring("");
#endif
}

const char *aben_crypto_sha256(const char *text) {
#ifdef _WIN32
    return aben_crypto_hash_hex_impl(BCRYPT_SHA256_ALGORITHM, text, 32);
#else
    ABEN_UNUSED(text);
    return duplicate_cstring("");
#endif
}

const char *aben_crypto_sha512(const char *text) {
#ifdef _WIN32
    return aben_crypto_hash_hex_impl(BCRYPT_SHA512_ALGORITHM, text, 64);
#else
    ABEN_UNUSED(text);
    return duplicate_cstring("");
#endif
}

const char *aben_crypto_md5(const char *text) {
#ifdef _WIN32
    return aben_crypto_hash_hex_impl(BCRYPT_MD5_ALGORITHM, text, 16);
#else
    ABEN_UNUSED(text);
    return duplicate_cstring("");
#endif
}

#ifdef _WIN32
static DWORD WINAPI aben_meanwhile_trampoline(LPVOID parameter) {
    if (parameter != NULL) {
        ((AbenAsyncTask)parameter)();
    }
    return 0;
}

typedef struct {
    int64_t id;
    HANDLE thread;
    int64_t (*entry0)(void);
    int64_t (*entry1)(int64_t);
    int64_t (*entry2)(int64_t, int64_t);
    int64_t (*entry3)(int64_t, int64_t, int64_t);
    int64_t (*entry4)(int64_t, int64_t, int64_t, int64_t);
    int64_t (*entry5)(int64_t, int64_t, int64_t, int64_t, int64_t);
    int64_t (*entry6)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
    int64_t args[6];
    size_t arg_count;
    int64_t result;
    char *error_text;
} AbenAsyncHandle;

static AbenAsyncHandle **g_async_handles = NULL;
static size_t g_async_handle_count = 0;
static size_t g_async_handle_capacity = 0;
static int64_t g_next_async_handle_id = 1;
static CRITICAL_SECTION g_async_handle_lock;
static bool g_async_handle_lock_ready = false;

static bool ensure_async_handle_capacity(size_t needed) {
    if (!g_async_handle_lock_ready) {
        InitializeCriticalSection(&g_async_handle_lock);
        g_async_handle_lock_ready = true;
    }
    if (g_async_handle_capacity >= needed) {
        return true;
    }
    size_t next = g_async_handle_capacity == 0 ? 8 : g_async_handle_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    AbenAsyncHandle **items = (AbenAsyncHandle **)realloc(g_async_handles, next * sizeof(AbenAsyncHandle *));
    if (items == NULL) {
        return false;
    }
    memset(items + g_async_handle_capacity, 0, (next - g_async_handle_capacity) * sizeof(AbenAsyncHandle *));
    g_async_handles = items;
    g_async_handle_capacity = next;
    return true;
}

static AbenAsyncHandle *find_async_handle_locked(int64_t id, size_t *out_index) {
    for (size_t index = 0; index < g_async_handle_count; ++index) {
        if (g_async_handles[index] != NULL && g_async_handles[index]->id == id) {
            if (out_index != NULL) {
                *out_index = index;
            }
            return g_async_handles[index];
        }
    }
    return NULL;
}

static int64_t register_async_handle(AbenAsyncHandle *handle) {
    int64_t id = 0;
    if (!ensure_async_handle_capacity(g_async_handle_count + 1)) {
        return 0;
    }
    EnterCriticalSection(&g_async_handle_lock);
    if (ensure_async_handle_capacity(g_async_handle_count + 1)) {
        id = g_next_async_handle_id++;
        handle->id = id;
        g_async_handles[g_async_handle_count++] = handle;
    }
    LeaveCriticalSection(&g_async_handle_lock);
    return id;
}

static void free_async_handle_contents(AbenAsyncHandle *handle) {
    if (handle->thread != NULL) {
        CloseHandle(handle->thread);
        handle->thread = NULL;
    }
    free(handle->error_text);
    handle->error_text = NULL;
}

static bool remove_async_handle(int64_t id, AbenAsyncHandle *out_handle) {
    bool found = false;
    EnterCriticalSection(&g_async_handle_lock);
    size_t index = 0;
    AbenAsyncHandle *handle = find_async_handle_locked(id, &index);
    if (handle != NULL) {
        if (out_handle != NULL) {
            *out_handle = *handle;
        }
        if (index + 1 < g_async_handle_count) {
            memmove(&g_async_handles[index], &g_async_handles[index + 1], (g_async_handle_count - index - 1) * sizeof(AbenAsyncHandle *));
        }
        g_async_handle_count -= 1;
        free(handle);
        found = true;
    }
    LeaveCriticalSection(&g_async_handle_lock);
    return found;
}

static DWORD WINAPI aben_async_handle_trampoline(LPVOID parameter) {
    AbenAsyncHandle *handle = (AbenAsyncHandle *)parameter;
    if (handle == NULL) {
        return 0;
    }
    __try {
        switch (handle->arg_count) {
            case 0:
                handle->result = handle->entry0 != NULL ? handle->entry0() : 0;
                break;
            case 1:
                handle->result = handle->entry1 != NULL ? handle->entry1(handle->args[0]) : 0;
                break;
            case 2:
                handle->result = handle->entry2 != NULL ? handle->entry2(handle->args[0], handle->args[1]) : 0;
                break;
            case 3:
                handle->result = handle->entry3 != NULL ? handle->entry3(handle->args[0], handle->args[1], handle->args[2]) : 0;
                break;
            case 4:
                handle->result = handle->entry4 != NULL ? handle->entry4(handle->args[0], handle->args[1], handle->args[2], handle->args[3]) : 0;
                break;
            case 5:
                handle->result = handle->entry5 != NULL ? handle->entry5(handle->args[0], handle->args[1], handle->args[2], handle->args[3], handle->args[4]) : 0;
                break;
            case 6:
                handle->result = handle->entry6 != NULL ? handle->entry6(handle->args[0], handle->args[1], handle->args[2], handle->args[3], handle->args[4], handle->args[5]) : 0;
                break;
            default:
                handle->error_text = duplicate_cstring("async launch received too many arguments");
                break;
        }
    } __except(EXCEPTION_EXECUTE_HANDLER) {
        free(handle->error_text);
        handle->error_text = duplicate_cstring("async task crashed with a native exception");
        handle->result = 0;
    }
    return 0;
}

static int64_t aben_async_launch_common(int64_t function_pointer, const int64_t *args, size_t arg_count) {
    if (function_pointer == 0 || arg_count > 6) {
        return 0;
    }
    AbenAsyncHandle *handle = (AbenAsyncHandle *)calloc(1, sizeof(AbenAsyncHandle));
    if (handle == NULL) {
        return 0;
    }
    handle->arg_count = arg_count;
    for (size_t index = 0; index < arg_count; ++index) {
        handle->args[index] = args[index];
    }
    handle->entry0 = (int64_t (*)(void))address_to_pointer(function_pointer);
    handle->entry1 = (int64_t (*)(int64_t))address_to_pointer(function_pointer);
    handle->entry2 = (int64_t (*)(int64_t, int64_t))address_to_pointer(function_pointer);
    handle->entry3 = (int64_t (*)(int64_t, int64_t, int64_t))address_to_pointer(function_pointer);
    handle->entry4 = (int64_t (*)(int64_t, int64_t, int64_t, int64_t))address_to_pointer(function_pointer);
    handle->entry5 = (int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t))address_to_pointer(function_pointer);
    handle->entry6 = (int64_t (*)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t))address_to_pointer(function_pointer);
    int64_t id = register_async_handle(handle);
    if (id == 0) {
        free(handle);
        return 0;
    }
    handle->thread = CreateThread(NULL, 0, aben_async_handle_trampoline, handle, 0, NULL);
    if (handle->thread == NULL) {
        AbenAsyncHandle removed;
        memset(&removed, 0, sizeof(removed));
        if (remove_async_handle(id, &removed)) {
            free_async_handle_contents(&removed);
        }
        return 0;
    }
    return id;
}
#endif

int64_t aben_meanwhile_start(int64_t function_pointer) {
#ifdef _WIN32
    if (function_pointer == 0) {
        return 0;
    }
    HANDLE thread = CreateThread(NULL, 0, aben_meanwhile_trampoline, address_to_pointer(function_pointer), 0, NULL);
    if (thread == NULL) {
        return 0;
    }
    CloseHandle(thread);
    return 1;
#else
    ABEN_UNUSED(function_pointer);
    return 0;
#endif
}

int64_t aben_async_launch0(int64_t function_pointer) {
#ifdef _WIN32
    return aben_async_launch_common(function_pointer, NULL, 0);
#else
    ABEN_UNUSED(function_pointer);
    return 0;
#endif
}

int64_t aben_async_launch1(int64_t function_pointer, int64_t arg0) {
#ifdef _WIN32
    int64_t args[1] = {arg0};
    return aben_async_launch_common(function_pointer, args, 1);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0);
    return 0;
#endif
}

int64_t aben_async_launch2(int64_t function_pointer, int64_t arg0, int64_t arg1) {
#ifdef _WIN32
    int64_t args[2] = {arg0, arg1};
    return aben_async_launch_common(function_pointer, args, 2);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0); ABEN_UNUSED(arg1);
    return 0;
#endif
}

int64_t aben_async_launch3(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2) {
#ifdef _WIN32
    int64_t args[3] = {arg0, arg1, arg2};
    return aben_async_launch_common(function_pointer, args, 3);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0); ABEN_UNUSED(arg1); ABEN_UNUSED(arg2);
    return 0;
#endif
}

int64_t aben_async_launch4(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3) {
#ifdef _WIN32
    int64_t args[4] = {arg0, arg1, arg2, arg3};
    return aben_async_launch_common(function_pointer, args, 4);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0); ABEN_UNUSED(arg1); ABEN_UNUSED(arg2); ABEN_UNUSED(arg3);
    return 0;
#endif
}

int64_t aben_async_launch5(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4) {
#ifdef _WIN32
    int64_t args[5] = {arg0, arg1, arg2, arg3, arg4};
    return aben_async_launch_common(function_pointer, args, 5);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0); ABEN_UNUSED(arg1); ABEN_UNUSED(arg2); ABEN_UNUSED(arg3); ABEN_UNUSED(arg4);
    return 0;
#endif
}

int64_t aben_async_launch6(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5) {
#ifdef _WIN32
    int64_t args[6] = {arg0, arg1, arg2, arg3, arg4, arg5};
    return aben_async_launch_common(function_pointer, args, 6);
#else
    ABEN_UNUSED(function_pointer); ABEN_UNUSED(arg0); ABEN_UNUSED(arg1); ABEN_UNUSED(arg2); ABEN_UNUSED(arg3); ABEN_UNUSED(arg4); ABEN_UNUSED(arg5);
    return 0;
#endif
}

int64_t aben_async_done(int64_t handle) {
#ifdef _WIN32
    int64_t result = 0;
    if (!g_async_handle_lock_ready) {
        return 0;
    }
    EnterCriticalSection(&g_async_handle_lock);
    AbenAsyncHandle *entry = find_async_handle_locked(handle, NULL);
    if (entry != NULL && entry->thread != NULL) {
        result = WaitForSingleObject(entry->thread, 0) == WAIT_OBJECT_0 ? 1 : 0;
    }
    LeaveCriticalSection(&g_async_handle_lock);
    return result;
#else
    ABEN_UNUSED(handle);
    return 0;
#endif
}

int64_t aben_async_wait(int64_t handle, int64_t milliseconds) {
#ifdef _WIN32
    int64_t result = 0;
    DWORD timeout = milliseconds < 0 ? INFINITE : (DWORD)milliseconds;
    if (!g_async_handle_lock_ready) {
        return 0;
    }
    EnterCriticalSection(&g_async_handle_lock);
    AbenAsyncHandle *entry = find_async_handle_locked(handle, NULL);
    HANDLE thread = entry != NULL ? entry->thread : NULL;
    LeaveCriticalSection(&g_async_handle_lock);
    if (thread != NULL) {
        result = WaitForSingleObject(thread, timeout) == WAIT_OBJECT_0 ? 1 : 0;
    }
    return result;
#else
    ABEN_UNUSED(handle); ABEN_UNUSED(milliseconds);
    return 0;
#endif
}

int64_t aben_async_await(int64_t handle) {
#ifdef _WIN32
    if (!g_async_handle_lock_ready) {
        return 0;
    }
    EnterCriticalSection(&g_async_handle_lock);
    AbenAsyncHandle *live = find_async_handle_locked(handle, NULL);
    HANDLE thread = live != NULL ? live->thread : NULL;
    LeaveCriticalSection(&g_async_handle_lock);
    if (thread == NULL) {
        return 0;
    }
    WaitForSingleObject(thread, INFINITE);
    AbenAsyncHandle entry;
    memset(&entry, 0, sizeof(entry));
    if (!remove_async_handle(handle, &entry)) {
        return 0;
    }
    int64_t result = entry.error_text == NULL ? entry.result : 0;
    free_async_handle_contents(&entry);
    return result;
#else
    ABEN_UNUSED(handle);
    return 0;
#endif
}

const char *aben_async_error(int64_t handle) {
#ifdef _WIN32
    const char *result = "";
    if (!g_async_handle_lock_ready) {
        return result;
    }
    EnterCriticalSection(&g_async_handle_lock);
    AbenAsyncHandle *entry = find_async_handle_locked(handle, NULL);
    if (entry != NULL && entry->error_text != NULL) {
        result = entry->error_text;
    }
    LeaveCriticalSection(&g_async_handle_lock);
    return result;
#else
    ABEN_UNUSED(handle);
    return "";
#endif
}

int64_t aben_winapi_sleep(int64_t milliseconds) {
#ifdef _WIN32
    Sleep((DWORD)(milliseconds < 0 ? 0 : milliseconds));
    return 1;
#else
    ABEN_UNUSED(milliseconds);
    return 0;
#endif
}

int64_t aben_winapi_shell(const char *command) {
    return system(command != NULL ? command : "");
}

const char *aben_unsafe_shell_capture(const char *command) {
#ifdef _WIN32
    return shell_capture_text(command != NULL ? command : "");
#else
    ABEN_UNUSED(command);
    return "";
#endif
}

int64_t aben_winapi_open(const char *target) {
#ifdef _WIN32
    intptr_t code = (intptr_t)ShellExecuteA(NULL, "open", target != NULL ? target : "", NULL, NULL, SW_SHOWNORMAL);
    return code > 32 ? 1 : 0;
#else
    ABEN_UNUSED(target);
    return 0;
#endif
}

int64_t aben_winapi_message(const char *title, const char *body) {
#ifdef _WIN32
    return MessageBoxA(NULL, body != NULL ? body : "", title != NULL ? title : "", MB_OK | MB_ICONINFORMATION);
#else
    ABEN_UNUSED(title);
    ABEN_UNUSED(body);
    return 0;
#endif
}
