#ifndef ABENOJUR_SAFETY_H
#define ABENOJUR_SAFETY_H

#include "ast.h"

bool check_program_safety(const Program *program, Diagnostic *diagnostic);

#endif
