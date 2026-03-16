#include "native_runtime_shared.h"

const char *aben_to_text_number(int64_t value) {
    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    if (!append_number_text(&buffer, value)) {
        free(buffer.items);
        return duplicate_cstring("");
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

const char *aben_to_text_number_array(const int64_t *data) {
    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    if (!append_buffer(&buffer, "[", 1)) {
        free(buffer.items);
        return duplicate_cstring("");
    }
    size_t count = data != NULL ? (size_t)data[0] : 0;
    for (size_t index = 0; index < count; ++index) {
        if (index > 0 && !append_buffer(&buffer, ", ", 2)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
        if (!append_number_text(&buffer, data[index + 1])) {
            free(buffer.items);
            return duplicate_cstring("");
        }
    }
    if (!append_buffer(&buffer, "]", 1)) {
        free(buffer.items);
        return duplicate_cstring("");
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

const char *aben_to_text_bool_array(const int64_t *data) {
    NativeBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    if (!append_buffer(&buffer, "[", 1)) {
        free(buffer.items);
        return duplicate_cstring("");
    }
    size_t count = data != NULL ? (size_t)data[0] : 0;
    for (size_t index = 0; index < count; ++index) {
        if (index > 0 && !append_buffer(&buffer, ", ", 2)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
        if (!append_buffer(&buffer, data[index + 1] != 0 ? "yes" : "no", data[index + 1] != 0 ? 3 : 2)) {
            free(buffer.items);
            return duplicate_cstring("");
        }
    }
    if (!append_buffer(&buffer, "]", 1)) {
        free(buffer.items);
        return duplicate_cstring("");
    }
    return buffer.items != NULL ? buffer.items : duplicate_cstring("");
}

const char *aben_input(void) {
    return read_input_line();
}

int64_t aben_file_exists(const char *path) {
    FILE *file = fopen(path, "rb");
    if (file == NULL) {
        return 0;
    }
    fclose(file);
    return 1;
}

int64_t aben_delete_file(const char *path) {
#ifdef _WIN32
    return DeleteFileA(path != NULL ? path : "") ? 1 : 0;
#else
    ABEN_UNUSED(path);
    return 0;
#endif
}

int64_t aben_copy_file(const char *source, const char *target) {
#ifdef _WIN32
    return CopyFileA(source != NULL ? source : "", target != NULL ? target : "", FALSE) ? 1 : 0;
#else
    ABEN_UNUSED(source);
    ABEN_UNUSED(target);
    return 0;
#endif
}

int64_t aben_move_file(const char *source, const char *target) {
#ifdef _WIN32
    return MoveFileExA(source != NULL ? source : "",
                       target != NULL ? target : "",
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_COPY_ALLOWED) ? 1 : 0;
#else
    ABEN_UNUSED(source);
    ABEN_UNUSED(target);
    return 0;
#endif
}

int64_t aben_make_dir(const char *path) {
#ifdef _WIN32
    if (CreateDirectoryA(path != NULL ? path : "", NULL)) {
        return 1;
    }
    return GetLastError() == ERROR_ALREADY_EXISTS ? 1 : 0;
#else
    ABEN_UNUSED(path);
    return 0;
#endif
}

int64_t aben_dir_exists(const char *path) {
#ifdef _WIN32
    DWORD attributes = GetFileAttributesA(path != NULL ? path : "");
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ? 1 : 0;
#else
    ABEN_UNUSED(path);
    return 0;
#endif
}

int64_t aben_file_size(const char *path) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA info;
    if (!GetFileAttributesExA(path != NULL ? path : "", GetFileExInfoStandard, &info) ||
        (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0) {
        return -1;
    }
    ULARGE_INTEGER size;
    size.LowPart = info.nFileSizeLow;
    size.HighPart = info.nFileSizeHigh;
    return (int64_t)size.QuadPart;
#else
    ABEN_UNUSED(path);
    return -1;
#endif
}

const char *aben_current_dir(void) {
#ifdef _WIN32
    DWORD needed = GetCurrentDirectoryA(0, NULL);
    if (needed == 0) {
        return duplicate_cstring("");
    }
    char *buffer = (char *)malloc((size_t)needed);
    if (buffer == NULL) {
        return duplicate_cstring("");
    }
    if (GetCurrentDirectoryA(needed, buffer) == 0) {
        free(buffer);
        return duplicate_cstring("");
    }
    return buffer;
#else
    return duplicate_cstring("");
#endif
}

int64_t aben_set_current_dir(const char *path) {
#ifdef _WIN32
    return SetCurrentDirectoryA(path != NULL ? path : "") ? 1 : 0;
#else
    ABEN_UNUSED(path);
    return 0;
#endif
}

const char *aben_read_text(const char *path) {
    char *text = NULL;
    if (!read_all_text_file(path, &text) || text == NULL) {
        return duplicate_cstring("");
    }
    return text;
}

int64_t aben_write_text(const char *path, const char *text) {
    return write_all_text_file(path, text != NULL ? text : "", false) ? 1 : 0;
}

int64_t aben_append_text(const char *path, const char *text) {
    return write_all_text_file(path, text != NULL ? text : "", true) ? 1 : 0;
}

const char *aben_text_upper(const char *text) {
    return text_case_copy(text != NULL ? text : "", true);
}

const char *aben_text_lower(const char *text) {
    return text_case_copy(text != NULL ? text : "", false);
}

int64_t aben_text_contains(const char *text, const char *piece) {
    return strstr(text != NULL ? text : "", piece != NULL ? piece : "") != NULL ? 1 : 0;
}

int64_t aben_text_starts_with(const char *text, const char *piece) {
    size_t piece_length = strlen(piece != NULL ? piece : "");
    return strncmp(text != NULL ? text : "", piece != NULL ? piece : "", piece_length) == 0 ? 1 : 0;
}

int64_t aben_text_ends_with(const char *text, const char *piece) {
    const char *safe_text = text != NULL ? text : "";
    const char *safe_piece = piece != NULL ? piece : "";
    size_t text_length = strlen(safe_text);
    size_t piece_length = strlen(safe_piece);
    if (piece_length > text_length) {
        return 0;
    }
    return memcmp(safe_text + text_length - piece_length, safe_piece, piece_length) == 0 ? 1 : 0;
}

int64_t aben_text_find(const char *text, const char *piece) {
    const char *safe_text = text != NULL ? text : "";
    const char *safe_piece = piece != NULL ? piece : "";
    char *found = strstr(safe_text, safe_piece);
    return found != NULL ? (int64_t)(found - safe_text) : -1;
}

const char *aben_text_trim(const char *text) {
    return trimmed_copy(text != NULL ? text : "");
}

const char *aben_text_before(const char *text, const char *piece) {
    return text_before_copy(text != NULL ? text : "", piece != NULL ? piece : "");
}

const char *aben_text_after(const char *text, const char *piece) {
    return text_after_copy(text != NULL ? text : "", piece != NULL ? piece : "");
}

const char *aben_text_replace(const char *text, const char *from, const char *to) {
    return text_replace_copy(text != NULL ? text : "", from != NULL ? from : "", to != NULL ? to : "");
}

int64_t aben_math_pow(int64_t base, int64_t exponent) {
    if (exponent < 0) {
        return 0;
    }
    int64_t result = 1;
    for (int64_t index = 0; index < exponent; ++index) {
        result *= base;
    }
    return result;
}

int64_t aben_math_sqrt_floor(int64_t value) {
    if (value <= 0) {
        return value < 0 ? 0 : value;
    }
    return (int64_t)floor(sqrt((double)value));
}

int64_t aben_math_max(int64_t left, int64_t right) {
    return left > right ? left : right;
}

int64_t aben_math_min(int64_t left, int64_t right) {
    return left < right ? left : right;
}

int64_t aben_math_clamp(int64_t value, int64_t low, int64_t high) {
    if (value < low) {
        return low;
    }
    if (value > high) {
        return high;
    }
    return value;
}
