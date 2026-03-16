#ifndef ABENOJUR_LEXER_H
#define ABENOJUR_LEXER_H

#include "aben.h"

typedef enum {
    TOKEN_EOF = 0,
    TOKEN_IDENTIFIER,
    TOKEN_NUMBER,
    TOKEN_STRING,
    TOKEN_LEFT_PAREN,
    TOKEN_RIGHT_PAREN,
    TOKEN_LEFT_BRACE,
    TOKEN_RIGHT_BRACE,
    TOKEN_LEFT_BRACKET,
    TOKEN_RIGHT_BRACKET,
    TOKEN_COMMA,
    TOKEN_DOT,
    TOKEN_SEMICOLON,
    TOKEN_PLUS,
    TOKEN_MINUS,
    TOKEN_STAR,
    TOKEN_SLASH,
    TOKEN_PERCENT,
    TOKEN_BANG,
    TOKEN_BANG_EQUAL,
    TOKEN_EQUAL,
    TOKEN_EQUAL_EQUAL,
    TOKEN_GREATER,
    TOKEN_GREATER_EQUAL,
    TOKEN_LESS,
    TOKEN_LESS_EQUAL,
    TOKEN_AND,
    TOKEN_OR,
    TOKEN_IMPORT,
    TOKEN_EXTERN,
    TOKEN_LIBRARY,
    TOKEN_FROM,
    TOKEN_BIND,
    TOKEN_RECORD,
    TOKEN_MAKE,
    TOKEN_BREAK,
    TOKEN_CONTINUE,
    TOKEN_TASK,
    TOKEN_TAKES,
    TOKEN_HOLD,
    TOKEN_LOCKED,
    TOKEN_CHANGE,
    TOKEN_CHOICE,
    TOKEN_IF,
    TOKEN_OTHERWISE,
    TOKEN_LOOP,
    TOKEN_TIMES,
    TOKEN_WHILE,
    TOKEN_GIVE,
    TOKEN_SHOW,
    TOKEN_SHOWSL,
    TOKEN_SHARE,
    TOKEN_LAUNCH,
    TOKEN_MEANWHILE,
    TOKEN_BORROW_KW,
    TOKEN_OWNER_KW,
    TOKEN_YES,
    TOKEN_NO,
    TOKEN_NOTHING,
    TOKEN_SAFETYDISABLED,
    TOKEN_TRUE_COUNT
} TokenType;

typedef struct {
    TokenType type;
    const char *start;
    size_t length;
    int64_t number;
    size_t line;
    size_t column;
} Token;

typedef struct {
    Token *items;
    size_t count;
    size_t capacity;
} TokenList;

bool lex_source(const SourceView *source, TokenList *tokens, Diagnostic *diagnostic);
void free_token_list(TokenList *tokens);
const char *token_type_name(TokenType type);

#endif
