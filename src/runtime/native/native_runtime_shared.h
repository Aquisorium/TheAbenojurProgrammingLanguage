#ifndef ABENOJUR_NATIVE_RUNTIME_SHARED_H
#define ABENOJUR_NATIVE_RUNTIME_SHARED_H

#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif

#include "native_runtime_abi.h"
#include "aben.h"

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#define TokenType WindowsTokenType
#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>
#include <bcrypt.h>
#undef TokenType
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")
#endif

typedef struct {
    char *path;
    HMODULE handle;
} LoadedLibrary;

typedef struct {
    HMODULE library;
    char *name;
    FARPROC symbol;
} LoadedSymbol;

typedef struct {
    char *items;
    size_t length;
    size_t capacity;
} NativeBuffer;

extern int g_argc;
extern char **g_argv;
extern int64_t g_last_http_status;
extern char *g_last_http_headers;
extern char *g_last_http_status_text;

#ifdef _WIN32
extern SOCKET g_pending_client;
#endif
extern char *g_server_last_method;
extern char *g_server_last_path;
extern char *g_server_last_query;
extern char *g_server_last_body;
extern char *g_server_last_headers;
extern int64_t g_server_status;
extern char *g_server_status_text;

extern LoadedLibrary *g_loaded_libraries;
extern size_t g_loaded_library_count;
extern size_t g_loaded_library_capacity;
extern LoadedSymbol *g_loaded_symbols;
extern size_t g_loaded_symbol_count;
extern size_t g_loaded_symbol_capacity;
extern NativeBuffer g_http_headers;
extern NativeBuffer g_server_response_headers;

char *duplicate_cstring(const char *text);
bool ensure_buffer(NativeBuffer *buffer, size_t needed);
bool ensure_loaded_libraries(size_t needed);
bool ensure_loaded_symbols(size_t needed);
bool append_buffer(NativeBuffer *buffer, const char *data, size_t length);
void clear_buffer(NativeBuffer *buffer);
void replace_string(char **slot, const char *text);
char *copy_range(const char *start, size_t length);
char *trimmed_copy(const char *text);
char *header_lookup_copy(const char *headers, const char *name);
char *text_before_copy(const char *text, const char *piece);
char *text_after_copy(const char *text, const char *piece);
char *text_replace_copy(const char *text, const char *from, const char *to);
char *url_encode_copy(const char *text);
bool read_all_text_file(const char *path, char **out_text);
bool write_all_text_file(const char *path, const char *text, bool append);
char *read_input_line(void);
void *address_to_pointer(int64_t address);
const char *safe_text_pointer(const char *text);
char *bytes_to_hex_string(const unsigned char *bytes, size_t length);
char *text_case_copy(const char *text, bool upper);
bool append_number_text(NativeBuffer *buffer, int64_t value);

#ifdef _WIN32
char *shell_capture_text(const char *command);
typedef int64_t (*AbenFfiCall0)(void);
typedef int64_t (*AbenFfiCall1)(int64_t);
typedef int64_t (*AbenFfiCall2)(int64_t, int64_t);
typedef int64_t (*AbenFfiCall3)(int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall4)(int64_t, int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall5)(int64_t, int64_t, int64_t, int64_t, int64_t);
typedef int64_t (*AbenFfiCall6)(int64_t, int64_t, int64_t, int64_t, int64_t, int64_t);
typedef int64_t (*AbenAsyncTask)(void);
#endif

#endif
