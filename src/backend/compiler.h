#ifndef ABENOJUR_COMPILER_H
#define ABENOJUR_COMPILER_H

#include "aben.h"
#include "ast.h"

bool compile_source_to_exe(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic);
bool compile_source_to_dll(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic);
bool compile_source_to_obj(const SourceView *source, Program *program, const char *output_path, Diagnostic *diagnostic);

#endif
