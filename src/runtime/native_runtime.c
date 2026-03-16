#include "native/native_runtime_shared.h"

int g_argc = 0;
char **g_argv = NULL;
int64_t g_last_http_status = 0;
char *g_last_http_headers = NULL;
char *g_last_http_status_text = NULL;

#ifdef _WIN32
SOCKET g_pending_client = INVALID_SOCKET;
#endif
char *g_server_last_method = NULL;
char *g_server_last_path = NULL;
char *g_server_last_query = NULL;
char *g_server_last_body = NULL;
char *g_server_last_headers = NULL;
int64_t g_server_status = 200;
char *g_server_status_text = NULL;

LoadedLibrary *g_loaded_libraries = NULL;
size_t g_loaded_library_count = 0;
size_t g_loaded_library_capacity = 0;
LoadedSymbol *g_loaded_symbols = NULL;
size_t g_loaded_symbol_count = 0;
size_t g_loaded_symbol_capacity = 0;

NativeBuffer g_http_headers = {0};
NativeBuffer g_server_response_headers = {0};

bool ensure_buffer(NativeBuffer *buffer, size_t needed) {
    if (buffer->capacity >= needed) {
        return true;
    }
    size_t next = buffer->capacity == 0 ? 256 : buffer->capacity * 2;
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

bool ensure_loaded_libraries(size_t needed) {
    if (g_loaded_library_capacity >= needed) {
        return true;
    }
    size_t next = g_loaded_library_capacity == 0 ? 8 : g_loaded_library_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    LoadedLibrary *items = (LoadedLibrary *)realloc(g_loaded_libraries, next * sizeof(LoadedLibrary));
    if (items == NULL) {
        return false;
    }
    g_loaded_libraries = items;
    g_loaded_library_capacity = next;
    return true;
}

bool ensure_loaded_symbols(size_t needed) {
    if (g_loaded_symbol_capacity >= needed) {
        return true;
    }
    size_t next = g_loaded_symbol_capacity == 0 ? 16 : g_loaded_symbol_capacity * 2;
    while (next < needed) {
        next *= 2;
    }
    LoadedSymbol *items = (LoadedSymbol *)realloc(g_loaded_symbols, next * sizeof(LoadedSymbol));
    if (items == NULL) {
        return false;
    }
    g_loaded_symbols = items;
    g_loaded_symbol_capacity = next;
    return true;
}

bool append_buffer(NativeBuffer *buffer, const char *data, size_t length) {
    if (!ensure_buffer(buffer, buffer->length + length + 1)) {
        return false;
    }
    memcpy(buffer->items + buffer->length, data, length);
    buffer->length += length;
    buffer->items[buffer->length] = '\0';
    return true;
}

void clear_buffer(NativeBuffer *buffer) {
    if (buffer->items != NULL) {
        buffer->items[0] = '\0';
    }
    buffer->length = 0;
}

static bool has_header_named(const char *headers, const char *name) {
    char *value = header_lookup_copy(headers, name);
    bool has_value = value != NULL && value[0] != '\0';
    free(value);
    return has_value;
}

static int64_t parse_number_text(const char *text) {
    if (text == NULL || *text == '\0') {
        return 0;
    }
    return _strtoi64(text, NULL, 10);
}

static void reset_http_result_state(void) {
    g_last_http_status = 0;
    replace_string(&g_last_http_headers, "");
    replace_string(&g_last_http_status_text, "");
}

static void reset_server_request_state(void) {
    replace_string(&g_server_last_method, "");
    replace_string(&g_server_last_path, "");
    replace_string(&g_server_last_query, "");
    replace_string(&g_server_last_body, "");
    replace_string(&g_server_last_headers, "");
}

static void reset_server_response_state(void) {
    g_server_status = 200;
    replace_string(&g_server_status_text, "OK");
    clear_buffer(&g_server_response_headers);
}

bool read_all_text_file(const char *path, char **out_text) {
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

bool write_all_text_file(const char *path, const char *text, bool append) {
    FILE *file = fopen(path, append ? "ab" : "wb");
    if (file == NULL) {
        return false;
    }
    size_t length = strlen(text);
    bool ok = fwrite(text, 1, length, file) == length;
    fclose(file);
    return ok;
}

char *read_input_line(void) {
    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        char chunk[256];
        if (fgets(chunk, sizeof(chunk), stdin) == NULL) {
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
        if (!append_buffer(&buffer, chunk, length)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
        if (done) {
            break;
        }
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

#ifdef _WIN32
char *shell_capture_text(const char *command) {
    FILE *pipe = _popen(command, "r");
    if (pipe == NULL) {
        return duplicate_cstring("");
    }
    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    char chunk[256];
    while (fgets(chunk, sizeof(chunk), pipe) != NULL) {
        size_t length = strlen(chunk);
        if (!append_buffer(&buffer, chunk, length)) {
            _pclose(pipe);
            free(buffer.items);
            return duplicate_cstring("");
        }
    }
    _pclose(pipe);
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}
#endif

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
        replace_string(slot, "");
        return;
    }

    wchar_t *wide_text = (wchar_t *)malloc(size);
    if (wide_text == NULL) {
        replace_string(slot, "");
        return;
    }
    if (!WinHttpQueryHeaders(request, query, WINHTTP_HEADER_NAME_BY_INDEX, wide_text, &size, WINHTTP_NO_HEADER_INDEX)) {
        free(wide_text);
        replace_string(slot, "");
        return;
    }

    int needed = WideCharToMultiByte(CP_UTF8, 0, wide_text, -1, NULL, 0, NULL, NULL);
    if (needed <= 0) {
        free(wide_text);
        replace_string(slot, "");
        return;
    }
    char *utf8 = (char *)malloc((size_t)needed);
    if (utf8 == NULL) {
        free(wide_text);
        replace_string(slot, "");
        return;
    }
    if (WideCharToMultiByte(CP_UTF8, 0, wide_text, -1, utf8, needed, NULL, NULL) <= 0) {
        free(utf8);
        free(wide_text);
        replace_string(slot, "");
        return;
    }
    free(wide_text);
    free(*slot);
    *slot = utf8;
}

static bool read_socket_request(SOCKET client, NativeBuffer *buffer) {
    clear_buffer(buffer);

    size_t header_end_offset = 0;
    int64_t body_length = -1;
    for (;;) {
        char chunk[2048];
        int read = recv(client, chunk, sizeof(chunk), 0);
        if (read <= 0) {
            return false;
        }
        if (!append_buffer(buffer, chunk, (size_t)read)) {
            return false;
        }

        if (body_length < 0) {
            char *header_end = strstr(buffer->items, "\r\n\r\n");
            if (header_end != NULL) {
                header_end_offset = (size_t)(header_end - buffer->items) + 4;
                char *content_length_text = header_lookup_copy(buffer->items, "Content-Length");
                body_length = parse_number_text(content_length_text);
                free(content_length_text);
                if (body_length < 0) {
                    body_length = 0;
                }
            }
        }

        if (body_length >= 0) {
            size_t body_have = buffer->length >= header_end_offset ? (buffer->length - header_end_offset) : 0;
            if (body_have >= (size_t)body_length) {
                return true;
            }
        }
    }
}

static bool parse_server_request_text(const char *request) {
    reset_server_request_state();

    const char *line_end = strstr(request, "\r\n");
    if (line_end == NULL) {
        return false;
    }
    const char *method_end = strchr(request, ' ');
    if (method_end == NULL || method_end > line_end) {
        return false;
    }
    const char *target_start = method_end + 1;
    const char *target_end = strchr(target_start, ' ');
    if (target_end == NULL || target_end > line_end) {
        return false;
    }

    const char *header_start = line_end + 2;
    const char *header_end = strstr(header_start, "\r\n\r\n");
    if (header_end == NULL) {
        return false;
    }

    char *method = copy_range(request, (size_t)(method_end - request));
    char *target = copy_range(target_start, (size_t)(target_end - target_start));
    char *headers = copy_range(header_start, (size_t)(header_end - header_start));
    char *query = duplicate_cstring("");
    char *path = NULL;

    const char *question = strchr(target, '?');
    if (question != NULL) {
        path = copy_range(target, (size_t)(question - target));
        free(query);
        query = duplicate_cstring(question + 1);
    } else {
        path = duplicate_cstring(target);
    }
    if (method == NULL || target == NULL || headers == NULL || query == NULL || path == NULL) {
        free(method);
        free(target);
        free(headers);
        free(query);
        free(path);
        return false;
    }

    const char *body_start = header_end + 4;
    replace_string(&g_server_last_method, method);
    replace_string(&g_server_last_path, path);
    replace_string(&g_server_last_query, query);
    replace_string(&g_server_last_headers, headers);
    replace_string(&g_server_last_body, body_start);

    free(method);
    free(target);
    free(headers);
    free(query);
    free(path);
    return true;
}

static int64_t send_server_response(SOCKET client, const char *body) {
    const char *safe_body = body != NULL ? body : "";
    NativeBuffer header_buffer;
    memset(&header_buffer, 0, sizeof(header_buffer));

    const char *status_text = g_server_status_text != NULL && g_server_status_text[0] != '\0' ? g_server_status_text : "OK";
    char first_line[128];
    int first_line_length = snprintf(first_line, sizeof(first_line), "HTTP/1.1 %lld %s\r\n", (long long)g_server_status, status_text);
    bool has_content_type = g_server_response_headers.items != NULL && has_header_named(g_server_response_headers.items, "Content-Type");
    if (first_line_length <= 0 ||
        !append_buffer(&header_buffer, first_line, (size_t)first_line_length) ||
        (!has_content_type && !append_buffer(&header_buffer, "Content-Type: text/plain; charset=utf-8\r\n", 41)) ||
        (g_server_response_headers.length > 0 && !append_buffer(&header_buffer, g_server_response_headers.items, g_server_response_headers.length))) {
        free(header_buffer.items);
        return 0;
    }

    char content_length[64];
    int content_length_written = snprintf(content_length, sizeof(content_length), "Content-Length: %zu\r\nConnection: close\r\n\r\n", strlen(safe_body));
    if (content_length_written <= 0 || !append_buffer(&header_buffer, content_length, (size_t)content_length_written)) {
        free(header_buffer.items);
        return 0;
    }

    int ok = send(client, header_buffer.items, (int)header_buffer.length, 0) != SOCKET_ERROR &&
             send(client, safe_body, (int)strlen(safe_body), 0) != SOCKET_ERROR;
    free(header_buffer.items);
    return ok ? 1 : 0;
}

static char *aben_http_request(const char *method, const char *url, const char *body) {
    reset_http_result_state();

    bool secure = false;
    char *normalized = normalize_url_scheme(url, &secure);
    const char *request_url = normalized != NULL ? normalized : url;
    if (normalized == NULL) {
        secure = strncmp(url, "https://", 8) == 0;
    }

    wchar_t *wide_url = utf8_to_wide(request_url);
    if (wide_url == NULL) {
        free(normalized);
        return duplicate_cstring("");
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
        free(normalized);
        return duplicate_cstring("");
    }

    wchar_t host[512];
    wchar_t path[2048];
    DWORD host_length = parts.dwHostNameLength;
    DWORD path_length = parts.dwUrlPathLength + parts.dwExtraInfoLength;
    if (host_length >= (DWORD)(sizeof(host) / sizeof(host[0])) ||
        path_length + 1 >= (DWORD)(sizeof(path) / sizeof(path[0]))) {
        free(wide_url);
        free(normalized);
        return duplicate_cstring("");
    }

    wmemcpy(host, parts.lpszHostName, host_length);
    host[host_length] = L'\0';
    wmemcpy(path, parts.lpszUrlPath, parts.dwUrlPathLength);
    if (parts.dwExtraInfoLength > 0) {
        wmemcpy(path + parts.dwUrlPathLength, parts.lpszExtraInfo, parts.dwExtraInfoLength);
    }
    path[path_length] = L'\0';

    wchar_t *wide_method = utf8_to_wide(method);
    if (wide_method == NULL) {
        free(wide_url);
        free(normalized);
        return duplicate_cstring("");
    }

    HINTERNET session = WinHttpOpen(L"Abenojur/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, NULL, NULL, 0);
    HINTERNET connect = NULL;
    HINTERNET request = NULL;
    wchar_t *wide_headers = NULL;
    char *result = duplicate_cstring("");
    if (session == NULL) {
        goto cleanup;
    }

    connect = WinHttpConnect(session, host, parts.nPort, 0);
    if (connect == NULL) {
        goto cleanup;
    }

    request = WinHttpOpenRequest(connect,
                                 wide_method,
                                 path,
                                 NULL,
                                 WINHTTP_NO_REFERER,
                                 WINHTTP_DEFAULT_ACCEPT_TYPES,
                                 secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == NULL) {
        goto cleanup;
    }

    const char *header_text = g_http_headers.length > 0 ? g_http_headers.items : "Content-Type: text/plain; charset=utf-8\r\n";
    wide_headers = utf8_to_wide(header_text);
    DWORD body_length = body != NULL ? (DWORD)strlen(body) : 0;

    if (wide_headers == NULL) {
        goto cleanup;
    }
    if (!WinHttpSendRequest(request,
                            wide_headers,
                            (DWORD)-1,
                            body_length > 0 ? (LPVOID)body : WINHTTP_NO_REQUEST_DATA,
                            body_length,
                            body_length,
                            0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        goto cleanup;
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
    ABEN_UNUSED(header_text);

    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            free(buffer.items);
            goto cleanup;
        }
        if (available == 0) {
            free(result);
            result = buffer.items != NULL ? buffer.items : duplicate_cstring("");
            break;
        }
        char *chunk = (char *)malloc((size_t)available);
        if (chunk == NULL) {
            free(buffer.items);
            goto cleanup;
        }
        DWORD read = 0;
        if (!WinHttpReadData(request, chunk, available, &read) || !append_buffer(&buffer, chunk, read)) {
            free(chunk);
            free(buffer.items);
            goto cleanup;
        }
        free(chunk);
    }

cleanup:
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connect != NULL) {
        WinHttpCloseHandle(connect);
    }
    if (session != NULL) {
        WinHttpCloseHandle(session);
    }
    free(wide_method);
    free(wide_headers);
    free(wide_url);
    free(normalized);
    if (result == NULL) {
        result = duplicate_cstring("");
    }
    return result;
}

static int64_t aben_server_reply_once_impl(int64_t port, const char *body) {
    if (!ensure_winsock()) {
        return 0;
    }

    reset_server_response_state();

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        return 0;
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
        return 0;
    }

    SOCKET client = accept(listener, NULL, NULL);
    if (client == INVALID_SOCKET) {
        closesocket(listener);
        return 0;
    }

    NativeBuffer request;
    memset(&request, 0, sizeof(request));
    read_socket_request(client, &request);
    free(request.items);

    int ok = send_server_response(client, body);

    closesocket(client);
    closesocket(listener);
    return ok ? 1 : 0;
}

static char *aben_server_accept_once_impl(int64_t port) {
    if (!ensure_winsock()) {
        return duplicate_cstring("");
    }
    reset_server_request_state();
    reset_server_response_state();
    if (g_pending_client != INVALID_SOCKET) {
        closesocket(g_pending_client);
        g_pending_client = INVALID_SOCKET;
    }

    SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        return duplicate_cstring("");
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
        return duplicate_cstring("");
    }

    SOCKET client = accept(listener, NULL, NULL);
    closesocket(listener);
    if (client == INVALID_SOCKET) {
        return duplicate_cstring("");
    }

    NativeBuffer request;
    memset(&request, 0, sizeof(request));
    if (!read_socket_request(client, &request)) {
        closesocket(client);
        free(request.items);
        return duplicate_cstring("");
    }
    if (!parse_server_request_text(request.items != NULL ? request.items : "")) {
        closesocket(client);
        free(request.items);
        return duplicate_cstring("");
    }

    free(request.items);
    g_pending_client = client;
    return duplicate_cstring(g_server_last_path != NULL ? g_server_last_path : "");
}

static int64_t aben_server_reply_last_impl(const char *body) {
    if (g_pending_client == INVALID_SOCKET) {
        return 0;
    }

    int ok = send_server_response(g_pending_client, body);

    closesocket(g_pending_client);
    g_pending_client = INVALID_SOCKET;
    reset_server_response_state();
    return ok ? 1 : 0;
}
#endif

void aben_native_runtime_state_reset(void) {
    clear_buffer(&g_http_headers);
    clear_buffer(&g_server_response_headers);
    reset_http_result_state();
    reset_server_request_state();
    reset_server_response_state();
}

int64_t aben_http_status(void) {
    return g_last_http_status;
}

int64_t aben_http_clear_headers(void) {
    clear_buffer(&g_http_headers);
    return 1;
}

int64_t aben_http_add_header(const char *name, const char *value) {
    const char *safe_name = name != NULL ? name : "";
    const char *safe_value = value != NULL ? value : "";
    return append_buffer(&g_http_headers, safe_name, strlen(safe_name)) &&
                   append_buffer(&g_http_headers, ": ", 2) &&
                   append_buffer(&g_http_headers, safe_value, strlen(safe_value)) &&
                   append_buffer(&g_http_headers, "\r\n", 2)
               ? 1
               : 0;
}

const char *aben_http_response_headers(void) {
    return g_last_http_headers != NULL ? g_last_http_headers : "";
}

const char *aben_http_status_text(void) {
    return g_last_http_status_text != NULL ? g_last_http_status_text : "";
}

const char *aben_http_last_header(const char *name) {
    return header_lookup_copy(g_last_http_headers, name != NULL ? name : "");
}

const char *aben_http_url_encode(const char *text) {
    return url_encode_copy(text != NULL ? text : "");
}

const char *aben_http_get(const char *url) {
#ifdef _WIN32
    return aben_http_request("GET", url, NULL);
#else
    ABEN_UNUSED(url);
    return "";
#endif
}

const char *aben_http_post(const char *url, const char *body) {
#ifdef _WIN32
    return aben_http_request("POST", url, body != NULL ? body : "");
#else
    ABEN_UNUSED(url);
    ABEN_UNUSED(body);
    return "";
#endif
}

const char *aben_http_send(const char *method, const char *url, const char *body) {
#ifdef _WIN32
    return aben_http_request(method != NULL ? method : "GET", url, body != NULL ? body : "");
#else
    ABEN_UNUSED(method);
    ABEN_UNUSED(url);
    ABEN_UNUSED(body);
    return "";
#endif
}

int64_t aben_webserver_reply_once(int64_t port, const char *body) {
#ifdef _WIN32
    return aben_server_reply_once_impl(port, body != NULL ? body : "");
#else
    ABEN_UNUSED(port);
    ABEN_UNUSED(body);
    return 0;
#endif
}

const char *aben_webserver_accept_once(int64_t port) {
#ifdef _WIN32
    return aben_server_accept_once_impl(port);
#else
    ABEN_UNUSED(port);
    return "";
#endif
}

int64_t aben_webserver_reply_last(const char *body) {
#ifdef _WIN32
    return aben_server_reply_last_impl(body != NULL ? body : "");
#else
    ABEN_UNUSED(body);
    return 0;
#endif
}

const char *aben_webserver_last_method(void) {
    return g_server_last_method != NULL ? g_server_last_method : "";
}

const char *aben_webserver_last_path(void) {
    return g_server_last_path != NULL ? g_server_last_path : "";
}

const char *aben_webserver_last_query(void) {
    return g_server_last_query != NULL ? g_server_last_query : "";
}

const char *aben_webserver_last_body(void) {
    return g_server_last_body != NULL ? g_server_last_body : "";
}

const char *aben_webserver_all_headers(void) {
    return g_server_last_headers != NULL ? g_server_last_headers : "";
}

const char *aben_webserver_last_header(const char *name) {
    return header_lookup_copy(g_server_last_headers, name != NULL ? name : "");
}

int64_t aben_webserver_set_status(int64_t code) {
    g_server_status = code;
    return 1;
}

int64_t aben_webserver_clear_headers(void) {
    clear_buffer(&g_server_response_headers);
    return 1;
}

int64_t aben_webserver_add_header(const char *name, const char *value) {
    const char *safe_name = name != NULL ? name : "";
    const char *safe_value = value != NULL ? value : "";
    return append_buffer(&g_server_response_headers, safe_name, strlen(safe_name)) &&
                   append_buffer(&g_server_response_headers, ": ", 2) &&
                   append_buffer(&g_server_response_headers, safe_value, strlen(safe_value)) &&
                   append_buffer(&g_server_response_headers, "\r\n", 2)
               ? 1
               : 0;
}

int64_t aben_webserver_set_status_text(const char *text) {
    replace_string(&g_server_status_text, text != NULL ? text : "OK");
    return 1;
}

#ifdef _WIN32
static char *aben_websocket_roundtrip_impl(const char *url, const char *send_text) {
    bool secure = false;
    char *normalized = normalize_url_scheme(url, &secure);
    const char *request_url = normalized != NULL ? normalized : url;
    wchar_t *wide_url = utf8_to_wide(request_url);
    if (wide_url == NULL) {
        free(normalized);
        return duplicate_cstring("");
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
        free(normalized);
        return duplicate_cstring("");
    }

    wchar_t host[512];
    wchar_t path[2048];
    DWORD host_length = parts.dwHostNameLength;
    DWORD path_length = parts.dwUrlPathLength + parts.dwExtraInfoLength;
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
    HINTERNET socket = NULL;
    char *result = duplicate_cstring("");

    if (session == NULL) {
        goto cleanup_ws;
    }
    connect = WinHttpConnect(session, host, parts.nPort, 0);
    if (connect == NULL) {
        goto cleanup_ws;
    }
    request = WinHttpOpenRequest(connect, L"GET", path, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (request == NULL) {
        goto cleanup_ws;
    }
    WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, NULL, 0);
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        goto cleanup_ws;
    }
    socket = WinHttpWebSocketCompleteUpgrade(request, 0);
    WinHttpCloseHandle(request);
    request = NULL;
    if (socket == NULL) {
        goto cleanup_ws;
    }
    if (WinHttpWebSocketSend(socket,
                             WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                             (PVOID)(send_text != NULL ? send_text : ""),
                             (DWORD)strlen(send_text != NULL ? send_text : "")) != ERROR_SUCCESS) {
        goto cleanup_ws;
    }

    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    for (;;) {
        char chunk[512];
        DWORD read = 0;
        WINHTTP_WEB_SOCKET_BUFFER_TYPE buffer_type = WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE;
        DWORD status = WinHttpWebSocketReceive(socket, chunk, sizeof(chunk), &read, &buffer_type);
        if (status != ERROR_SUCCESS) {
            free(buffer.items);
            goto cleanup_ws;
        }
        if (buffer_type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
            break;
        }
        if (!append_buffer(&buffer, chunk, read)) {
            free(buffer.items);
            goto cleanup_ws;
        }
        if (buffer_type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE ||
            buffer_type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE) {
            free(result);
            result = buffer.items != NULL ? buffer.items : duplicate_cstring("");
            break;
        }
    }

cleanup_ws:
    if (socket != NULL) {
        WinHttpWebSocketClose(socket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, NULL, 0);
        WinHttpCloseHandle(socket);
    }
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connect != NULL) {
        WinHttpCloseHandle(connect);
    }
    if (session != NULL) {
        WinHttpCloseHandle(session);
    }
    free(wide_url);
    free(normalized);
    return result != NULL ? result : duplicate_cstring("");
}
#endif

const char *aben_websocket_roundtrip(const char *url, const char *text) {
#ifdef _WIN32
    return aben_websocket_roundtrip_impl(url != NULL ? url : "", text != NULL ? text : "");
#else
    ABEN_UNUSED(url);
    ABEN_UNUSED(text);
    return "";
#endif
}
