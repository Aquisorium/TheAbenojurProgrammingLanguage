#ifndef ABENOJUR_PARSER_H
#define ABENOJUR_PARSER_H

#include "ast.h"

bool parse_program(const TokenList *tokens, Program *program, Diagnostic *diagnostic);

#endif
