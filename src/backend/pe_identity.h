#ifndef ABENOJUR_PE_IDENTITY_H
#define ABENOJUR_PE_IDENTITY_H

#include "compiler_internal.h"

bool append_aben_exe_identity(const SourceView *source,
                              Program *program,
                              FunctionInfo *functions,
                              size_t function_count,
                              const char *output_path,
                              Diagnostic *diagnostic);

#endif
