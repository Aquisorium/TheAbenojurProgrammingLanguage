#ifndef ABENOJUR_COFF_WRITER_H
#define ABENOJUR_COFF_WRITER_H

#include "compiler_internal.h"

bool emit_coff_object(const SourceView *source,
                      Program *program,
                      FunctionInfo *functions,
                      size_t function_count,
                      const char *output_path,
                      Diagnostic *diagnostic);

#endif
