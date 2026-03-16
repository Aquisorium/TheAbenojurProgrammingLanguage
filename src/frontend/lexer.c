#include "lexer.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const SourceView *source;
    const char *current;
    size_t offset;
    size_t line;
    size_t column;
    TokenList *tokens;
} Lexer;

static bool ensure_token_capacity(TokenList *tokens, size_t needed) {
    if (tokens->capacity >= needed) {
        return true;
    }

    size_t next_capacity = tokens->capacity == 0 ? 64 : tokens->capacity * 2;
    while (next_capacity < needed) {
        next_capacity *= 2;
    }

    Token *next = (Token *)realloc(tokens->items, next_capacity * sizeof(Token));
    if (next == NULL) {
        return false;
    }

    tokens->items = next;
    tokens->capacity = next_capacity;
    return true;
}

static bool push_token(TokenList *tokens, Token token) {
    if (!ensure_token_capacity(tokens, tokens->count + 1)) {
        return false;
    }

    tokens->items[tokens->count++] = token;
    return true;
}

static char peek_char(const Lexer *lexer) {
    if (lexer->offset >= lexer->source->length) {
        return '\0';
    }
    return lexer->current[0];
}

static char advance_char(Lexer *lexer) {
    char current = peek_char(lexer);
    if (current == '\0') {
        return '\0';
    }

    lexer->current += 1;
    lexer->offset += 1;
    if (current == '\n') {
        lexer->line += 1;
        lexer->column = 1;
    } else {
        lexer->column += 1;
    }

    return current;
}

static bool match_char(Lexer *lexer, char expected) {
    if (peek_char(lexer) != expected) {
        return false;
    }
    advance_char(lexer);
    return true;
}

static void set_error(Diagnostic *diagnostic, const char *message, size_t line, size_t column) {
    diagnostic->message = message;
    diagnostic->line = line;
    diagnostic->column = column;
}

static Token make_token(TokenType type, const char *start, size_t length, int64_t number, size_t line, size_t column) {
    Token token;
    token.type = type;
    token.start = start;
    token.length = length;
    token.number = number;
    token.line = line;
    token.column = column;
    return token;
}

static TokenType identifier_keyword(const char *start, size_t length) {
    struct Keyword {
        const char *name;
        TokenType type;
    };

    static const struct Keyword keywords[] = {
        {"and", TOKEN_AND},
        {"break", TOKEN_BREAK},
        {"bind", TOKEN_BIND},
        {"borrow", TOKEN_BORROW_KW},
        {"change", TOKEN_CHANGE},
        {"choice", TOKEN_CHOICE},
        {"continue", TOKEN_CONTINUE},
        {"extern", TOKEN_EXTERN},
        {"from", TOKEN_FROM},
        {"give", TOKEN_GIVE},
        {"hold", TOKEN_HOLD},
        {"if", TOKEN_IF},
        {"import", TOKEN_IMPORT},
        {"library", TOKEN_LIBRARY},
        {"locked", TOKEN_LOCKED},
        {"launch", TOKEN_LAUNCH},
        {"loop", TOKEN_LOOP},
        {"make", TOKEN_MAKE},
        {"meanwhile", TOKEN_MEANWHILE},
        {"no", TOKEN_NO},
        {"not", TOKEN_BANG},
        {"nothing", TOKEN_NOTHING},
        {"or", TOKEN_OR},
        {"otherwise", TOKEN_OTHERWISE},
        {"owner", TOKEN_OWNER_KW},
        {"record", TOKEN_RECORD},
        {"safetydisabled", TOKEN_SAFETYDISABLED},
        {"share", TOKEN_SHARE},
        {"unsafe", TOKEN_SAFETYDISABLED},
        {"show", TOKEN_SHOW},
        {"showsl", TOKEN_SHOWSL},
        {"structure", TOKEN_RECORD},
        {"takes", TOKEN_TAKES},
        {"task", TOKEN_TASK},
        {"times", TOKEN_TIMES},
        {"while", TOKEN_WHILE},
        {"yes", TOKEN_YES},
    };

    for (size_t index = 0; index < sizeof(keywords) / sizeof(keywords[0]); ++index) {
        if (strlen(keywords[index].name) == length &&
            strncmp(keywords[index].name, start, length) == 0) {
            return keywords[index].type;
        }
    }

    return TOKEN_IDENTIFIER;
}

static bool lex_number(Lexer *lexer, const char *start, size_t line, size_t column, Diagnostic *diagnostic) {
    ABEN_UNUSED(diagnostic);
    int64_t value = 0;
    size_t length = 0;

    while (isdigit((unsigned char)peek_char(lexer))) {
        char current = advance_char(lexer);
        value = (value * 10) + (current - '0');
        length += 1;
    }

    return push_token(lexer->tokens, make_token(TOKEN_NUMBER, start, length, value, line, column));
}

static bool lex_string(Lexer *lexer, const char *start, size_t line, size_t column, Diagnostic *diagnostic) {
    ABEN_UNUSED(start);

    while (peek_char(lexer) != '"' && peek_char(lexer) != '\0') {
        if (peek_char(lexer) == '\\') {
            advance_char(lexer);
            if (peek_char(lexer) == '\0') {
                break;
            }
            advance_char(lexer);
            continue;
        }
        if (peek_char(lexer) == '\n') {
            set_error(diagnostic, "strings cannot span multiple lines", line, column);
            return false;
        }
        advance_char(lexer);
    }

    if (peek_char(lexer) == '\0') {
        set_error(diagnostic, "unterminated string", line, column);
        return false;
    }

    advance_char(lexer);
    size_t length = (size_t)(lexer->current - start);
    return push_token(lexer->tokens, make_token(TOKEN_STRING, start, length, 0, line, column));
}

static bool lex_identifier(Lexer *lexer, const char *start, size_t line, size_t column) {
    while (isalnum((unsigned char)peek_char(lexer)) || peek_char(lexer) == '_') {
        advance_char(lexer);
    }

    size_t length = (size_t)(lexer->current - start);
    TokenType type = identifier_keyword(start, length);
    return push_token(lexer->tokens, make_token(type, start, length, 0, line, column));
}

bool lex_source(const SourceView *source, TokenList *tokens, Diagnostic *diagnostic) {
    Lexer lexer;
    lexer.source = source;
    lexer.current = source->source;
    lexer.offset = 0;
    lexer.line = 1;
    lexer.column = 1;
    lexer.tokens = tokens;

    memset(tokens, 0, sizeof(*tokens));
    memset(diagnostic, 0, sizeof(*diagnostic));

    while (peek_char(&lexer) != '\0') {
        size_t line = lexer.line;
        size_t column = lexer.column;
        const char *start = lexer.current;
        char current = advance_char(&lexer);

        switch (current) {
            case ' ':
            case '\r':
            case '\t':
            case '\n':
                break;
            case '(':
                if (!push_token(tokens, make_token(TOKEN_LEFT_PAREN, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case ')':
                if (!push_token(tokens, make_token(TOKEN_RIGHT_PAREN, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '{':
                if (!push_token(tokens, make_token(TOKEN_LEFT_BRACE, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '}':
                if (!push_token(tokens, make_token(TOKEN_RIGHT_BRACE, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '[':
                if (!push_token(tokens, make_token(TOKEN_LEFT_BRACKET, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case ']':
                if (!push_token(tokens, make_token(TOKEN_RIGHT_BRACKET, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case ',':
                if (!push_token(tokens, make_token(TOKEN_COMMA, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '.':
                if (!push_token(tokens, make_token(TOKEN_DOT, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case ';':
                if (!push_token(tokens, make_token(TOKEN_SEMICOLON, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '+':
                if (!push_token(tokens, make_token(TOKEN_PLUS, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '-':
                if (!push_token(tokens, make_token(TOKEN_MINUS, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '*':
                if (!push_token(tokens, make_token(TOKEN_STAR, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '%':
                if (!push_token(tokens, make_token(TOKEN_PERCENT, start, 1, 0, line, column))) {
                    return false;
                }
                break;
            case '!': {
                TokenType type = match_char(&lexer, '=') ? TOKEN_BANG_EQUAL : TOKEN_BANG;
                size_t length = type == TOKEN_BANG_EQUAL ? 2 : 1;
                if (!push_token(tokens, make_token(type, start, length, 0, line, column))) {
                    return false;
                }
                break;
            }
            case '=': {
                TokenType type = match_char(&lexer, '=') ? TOKEN_EQUAL_EQUAL : TOKEN_EQUAL;
                size_t length = type == TOKEN_EQUAL_EQUAL ? 2 : 1;
                if (!push_token(tokens, make_token(type, start, length, 0, line, column))) {
                    return false;
                }
                break;
            }
            case '>': {
                TokenType type = match_char(&lexer, '=') ? TOKEN_GREATER_EQUAL : TOKEN_GREATER;
                size_t length = type == TOKEN_GREATER_EQUAL ? 2 : 1;
                if (!push_token(tokens, make_token(type, start, length, 0, line, column))) {
                    return false;
                }
                break;
            }
            case '<': {
                TokenType type = match_char(&lexer, '=') ? TOKEN_LESS_EQUAL : TOKEN_LESS;
                size_t length = type == TOKEN_LESS_EQUAL ? 2 : 1;
                if (!push_token(tokens, make_token(type, start, length, 0, line, column))) {
                    return false;
                }
                break;
            }
            case '&':
                if (match_char(&lexer, '&')) {
                    if (!push_token(tokens, make_token(TOKEN_AND, start, 2, 0, line, column))) {
                        return false;
                    }
                } else {
                    set_error(diagnostic, "expected '&' after '&'", line, column);
                    return false;
                }
                break;
            case '|':
                if (match_char(&lexer, '|')) {
                    if (!push_token(tokens, make_token(TOKEN_OR, start, 2, 0, line, column))) {
                        return false;
                    }
                } else {
                    set_error(diagnostic, "expected '|' after '|'", line, column);
                    return false;
                }
                break;
            case '/':
                if (match_char(&lexer, '/')) {
                    while (peek_char(&lexer) != '\n' && peek_char(&lexer) != '\0') {
                        advance_char(&lexer);
                    }
                } else {
                    if (!push_token(tokens, make_token(TOKEN_SLASH, start, 1, 0, line, column))) {
                        return false;
                    }
                }
                break;
            case '"':
                if (!lex_string(&lexer, start, line, column, diagnostic)) {
                    return false;
                }
                break;
            default:
                if (isdigit((unsigned char)current)) {
                    lexer.current -= 1;
                    lexer.offset -= 1;
                    lexer.column -= 1;
                    if (!lex_number(&lexer, start, line, column, diagnostic)) {
                        return false;
                    }
                } else if (isalpha((unsigned char)current) || current == '_') {
                    lexer.current -= 1;
                    lexer.offset -= 1;
                    lexer.column -= 1;
                    if (!lex_identifier(&lexer, start, line, column)) {
                        return false;
                    }
                } else {
                    set_error(diagnostic, "unexpected character", line, column);
                    return false;
                }
                break;
        }
    }

    if (!push_token(tokens, make_token(TOKEN_EOF, lexer.current, 0, 0, lexer.line, lexer.column))) {
        return false;
    }

    return true;
}

void free_token_list(TokenList *tokens) {
    free(tokens->items);
    tokens->items = NULL;
    tokens->count = 0;
    tokens->capacity = 0;
}

const char *token_type_name(TokenType type) {
    static const char *names[] = {
        "eof",
        "identifier",
        "number",
        "string",
        "(",
        ")",
        "{",
        "}",
        "[",
        "]",
        ",",
        ".",
        ";",
        "+",
        "-",
        "*",
        "/",
        "%",
        "!",
        "!=",
        "=",
        "==",
        ">",
        ">=",
        "<",
        "<=",
        "&&",
        "||",
        "import",
        "extern",
        "library",
        "from",
        "bind",
        "record",
        "make",
        "break",
        "continue",
        "task",
        "takes",
        "hold",
        "locked",
        "change",
        "choice",
        "if",
        "otherwise",
        "loop",
        "times",
        "while",
        "give",
        "show",
        "showsl",
        "share",
        "launch",
        "meanwhile",
        "borrow",
        "owner",
        "yes",
        "no",
        "nothing",
        "safetydisabled",
    };

    return names[type];
}
