#include "console_output.h"

#include <stdio.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#endif

typedef struct {
    const char *name;
#ifdef _WIN32
    WORD attribute;
#endif
} ConsoleColor;

static const ConsoleColor g_colors[] = {
#ifdef _WIN32
    {"black", 0},
    {"red", FOREGROUND_RED | FOREGROUND_INTENSITY},
    {"green", FOREGROUND_GREEN | FOREGROUND_INTENSITY},
    {"yellow", FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_INTENSITY},
    {"blue", FOREGROUND_BLUE | FOREGROUND_INTENSITY},
    {"magenta", FOREGROUND_RED | FOREGROUND_BLUE | FOREGROUND_INTENSITY},
    {"cyan", FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY},
    {"white", FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE | FOREGROUND_INTENSITY},
    {"gray", FOREGROUND_RED | FOREGROUND_GREEN | FOREGROUND_BLUE},
#else
    {"black"},
    {"red"},
    {"green"},
    {"yellow"},
    {"blue"},
    {"magenta"},
    {"cyan"},
    {"white"},
    {"gray"},
#endif
};

static void emit_plain_text(const char *text, size_t length) {
    if (length == 0) {
        return;
    }
    fwrite(text, 1, length, stdout);
}

#ifdef _WIN32
static bool get_console_info(HANDLE *handle_out, WORD *default_attributes_out) {
    static bool initialized = false;
    static bool has_console = false;
    static HANDLE handle = NULL;
    static WORD attributes = 0;

    if (!initialized) {
        CONSOLE_SCREEN_BUFFER_INFO info;
        handle = GetStdHandle(STD_OUTPUT_HANDLE);
        if (handle != INVALID_HANDLE_VALUE && handle != NULL && GetConsoleScreenBufferInfo(handle, &info)) {
            has_console = true;
            attributes = info.wAttributes;
        }
        initialized = true;
    }

    *handle_out = handle;
    *default_attributes_out = attributes;
    return has_console;
}
#endif

static bool match_open_tag(const char *text,
                           size_t remaining,
                           const ConsoleColor **color_out,
                           size_t *tag_length_out) {
    for (size_t index = 0; index < sizeof(g_colors) / sizeof(g_colors[0]); ++index) {
        size_t name_length = strlen(g_colors[index].name);
        if (remaining > name_length + 2 &&
            memcmp(text, g_colors[index].name, name_length) == 0 &&
            text[name_length] == '/' &&
            text[name_length + 1] == '$') {
            *color_out = &g_colors[index];
            *tag_length_out = name_length + 2;
            return true;
        }
    }
    return false;
}

static const char *find_close_tag(const char *start,
                                  const char *end,
                                  const ConsoleColor *color,
                                  size_t *close_length_out) {
    size_t name_length = strlen(color->name);
    size_t close_length = name_length + 2;
    for (const char *cursor = start; cursor + close_length <= end; ++cursor) {
        if (cursor[0] == '$' &&
            cursor[1] == '/' &&
            memcmp(cursor + 2, color->name, name_length) == 0) {
            *close_length_out = close_length;
            return cursor;
        }
    }
    return NULL;
}

static void render_markup_text(const char *text, const char *end) {
    const char *cursor = text;
    const char *segment_start = text;

#ifdef _WIN32
    HANDLE console = NULL;
    WORD default_attributes = 0;
    bool has_console = get_console_info(&console, &default_attributes);
#endif

    while (cursor < end) {
        const ConsoleColor *color = NULL;
        size_t open_length = 0;
        if (match_open_tag(cursor, (size_t)(end - cursor), &color, &open_length)) {
            size_t close_length = 0;
            const char *content_start = cursor + open_length;
            const char *close = find_close_tag(content_start, end, color, &close_length);
            if (close != NULL) {
                emit_plain_text(segment_start, (size_t)(cursor - segment_start));
#ifdef _WIN32
                if (has_console) {
                    SetConsoleTextAttribute(console, color->attribute);
                }
#endif
                render_markup_text(content_start, close);
#ifdef _WIN32
                if (has_console) {
                    SetConsoleTextAttribute(console, default_attributes);
                }
#endif
                cursor = close + close_length;
                segment_start = cursor;
                continue;
            }
        }
        cursor += 1;
    }

    emit_plain_text(segment_start, (size_t)(end - segment_start));
}

void aben_console_show_text(const char *text, bool newline) {
    const char *safe_text = text != NULL ? text : "";
    render_markup_text(safe_text, safe_text + strlen(safe_text));
    if (newline) {
        fputc('\n', stdout);
    }
    fflush(stdout);
}

void aben_console_show_number(int64_t value, bool newline) {
    char buffer[64];
    int written = snprintf(buffer, sizeof(buffer), "%lld", (long long)value);
    if (written < 0) {
        aben_console_show_text("", newline);
        return;
    }
    aben_console_show_text(buffer, newline);
}

void aben_console_show_bool(int64_t value, bool newline) {
    aben_console_show_text(value != 0 ? "yes" : "no", newline);
}

void aben_console_show_nothing(bool newline) {
    aben_console_show_text("nothing", newline);
}
