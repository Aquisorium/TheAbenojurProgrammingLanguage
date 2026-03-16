#ifndef ABENOJUR_NATIVE_RUNTIME_ABI_H
#define ABENOJUR_NATIVE_RUNTIME_ABI_H

#include <stdint.h>

/* bootstrap / process */
void aben_runtime_init(int64_t argc, char **argv);
int64_t aben_args_count(void);
const char *aben_arg_at(int64_t index);

/* memory / low-level text */
int64_t aben_memory_alloc(int64_t size);
int64_t aben_memory_free(int64_t address);
int64_t aben_memory_fill(int64_t address, int64_t value, int64_t size);
int64_t aben_memory_copy(int64_t destination, int64_t source, int64_t size);
int64_t aben_memory_read8(int64_t address);
int64_t aben_memory_write8(int64_t address, int64_t value);
int64_t aben_memory_read32(int64_t address);
int64_t aben_memory_write32(int64_t address, int64_t value);
int64_t aben_memory_read64(int64_t address);
int64_t aben_memory_write64(int64_t address, int64_t value);
int64_t aben_text_address(const char *text);
const char *aben_memory_read_cstring(int64_t address);

/* core text / show ABI */
int64_t aben_string_equal(const char *left, const char *right);
const char *aben_string_concat(const char *left, const char *right);
const char *aben_to_text_number(int64_t value);
const char *aben_to_text_bool(int64_t value);
const char *aben_to_text_string(const char *value);
const char *aben_to_text_number_array(const int64_t *data);
const char *aben_to_text_bool_array(const int64_t *data);
void aben_show_number(int64_t value);
void aben_show_number_inline(int64_t value);
void aben_show_string(const char *value);
void aben_show_string_inline(const char *value);
void aben_show_bool(int64_t value);
void aben_show_bool_inline(int64_t value);
void aben_show_nothing(void);
void aben_show_nothing_inline(void);

/* system */
int64_t aben_meanwhile_start(int64_t function_pointer);
int64_t aben_async_launch0(int64_t function_pointer);
int64_t aben_async_launch1(int64_t function_pointer, int64_t arg0);
int64_t aben_async_launch2(int64_t function_pointer, int64_t arg0, int64_t arg1);
int64_t aben_async_launch3(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2);
int64_t aben_async_launch4(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3);
int64_t aben_async_launch5(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4);
int64_t aben_async_launch6(int64_t function_pointer, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5);
int64_t aben_async_done(int64_t handle);
int64_t aben_async_wait(int64_t handle, int64_t milliseconds);
int64_t aben_async_await(int64_t handle);
const char *aben_async_error(int64_t handle);
int64_t aben_ffi_load_library(const char *path);
int64_t aben_ffi_free_library(int64_t library);
int64_t aben_ffi_get_symbol(int64_t library, const char *name);
int64_t aben_ffi_last_error(void);
const char *aben_ffi_last_error_text(void);
int64_t aben_ffi_call0(int64_t symbol);
int64_t aben_ffi_call1(int64_t symbol, int64_t arg0);
int64_t aben_ffi_call2(int64_t symbol, int64_t arg0, int64_t arg1);
int64_t aben_ffi_call3(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2);
int64_t aben_ffi_call4(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3);
int64_t aben_ffi_call5(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4);
int64_t aben_ffi_call6(int64_t symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5);
int64_t aben_ffi_invoke0(const char *library, const char *symbol);
int64_t aben_ffi_invoke1(const char *library, const char *symbol, int64_t arg0);
int64_t aben_ffi_invoke2(const char *library, const char *symbol, int64_t arg0, int64_t arg1);
int64_t aben_ffi_invoke3(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2);
int64_t aben_ffi_invoke4(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3);
int64_t aben_ffi_invoke5(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4);
int64_t aben_ffi_invoke6(const char *library, const char *symbol, int64_t arg0, int64_t arg1, int64_t arg2, int64_t arg3, int64_t arg4, int64_t arg5);
int64_t aben_crypto_random_number(void);
int64_t aben_crypto_random_between(int64_t low, int64_t high);
const char *aben_crypto_random_hex(int64_t size);
const char *aben_crypto_uuid_v4(void);
const char *aben_crypto_sha1(const char *text);
const char *aben_crypto_sha256(const char *text);
const char *aben_crypto_sha512(const char *text);
const char *aben_crypto_md5(const char *text);
int64_t aben_winapi_sleep(int64_t milliseconds);
int64_t aben_winapi_shell(const char *command);
const char *aben_unsafe_shell_capture(const char *command);
int64_t aben_winapi_open(const char *target);
int64_t aben_winapi_message(const char *title, const char *body);

/* io / fs */
const char *aben_input(void);
int64_t aben_file_exists(const char *path);
int64_t aben_delete_file(const char *path);
int64_t aben_copy_file(const char *source, const char *target);
int64_t aben_move_file(const char *source, const char *target);
int64_t aben_make_dir(const char *path);
int64_t aben_dir_exists(const char *path);
int64_t aben_file_size(const char *path);
const char *aben_current_dir(void);
int64_t aben_set_current_dir(const char *path);
const char *aben_read_text(const char *path);
int64_t aben_write_text(const char *path, const char *text);
int64_t aben_append_text(const char *path, const char *text);

/* pure helpers */
const char *aben_text_upper(const char *text);
const char *aben_text_lower(const char *text);
int64_t aben_text_contains(const char *text, const char *piece);
int64_t aben_text_starts_with(const char *text, const char *piece);
int64_t aben_text_ends_with(const char *text, const char *piece);
int64_t aben_text_find(const char *text, const char *piece);
const char *aben_text_trim(const char *text);
const char *aben_text_before(const char *text, const char *piece);
const char *aben_text_after(const char *text, const char *piece);
const char *aben_text_replace(const char *text, const char *from, const char *to);
int64_t aben_math_pow(int64_t base, int64_t exponent);
int64_t aben_math_sqrt_floor(int64_t value);
int64_t aben_math_max(int64_t left, int64_t right);
int64_t aben_math_min(int64_t left, int64_t right);
int64_t aben_math_clamp(int64_t value, int64_t low, int64_t high);

/* net */
int64_t aben_http_status(void);
int64_t aben_http_clear_headers(void);
int64_t aben_http_add_header(const char *name, const char *value);
const char *aben_http_response_headers(void);
const char *aben_http_status_text(void);
const char *aben_http_last_header(const char *name);
const char *aben_http_url_encode(const char *text);
const char *aben_http_get(const char *url);
const char *aben_http_post(const char *url, const char *body);
const char *aben_http_send(const char *method, const char *url, const char *body);
int64_t aben_webserver_reply_once(int64_t port, const char *body);
const char *aben_webserver_accept_once(int64_t port);
int64_t aben_webserver_reply_last(const char *body);
const char *aben_webserver_last_method(void);
const char *aben_webserver_last_path(void);
const char *aben_webserver_last_query(void);
const char *aben_webserver_last_body(void);
const char *aben_webserver_all_headers(void);
const char *aben_webserver_last_header(const char *name);
int64_t aben_webserver_set_status(int64_t code);
int64_t aben_webserver_clear_headers(void);
int64_t aben_webserver_add_header(const char *name, const char *value);
int64_t aben_webserver_set_status_text(const char *text);
const char *aben_websocket_roundtrip(const char *url, const char *text);

#endif
