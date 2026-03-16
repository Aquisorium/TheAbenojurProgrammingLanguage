#ifndef ABENOJUR_MODULE_H
#define ABENOJUR_MODULE_H

#include "ast.h"

bool load_program_with_imports(const char *entry_path, Program *program, Diagnostic *diagnostic, char **diagnostic_path);
bool load_program_with_embedded_entry(const char *entry_path,
                                      const char *entry_source,
                                      size_t entry_length,
                                      Program *program,
                                      Diagnostic *diagnostic,
                                      char **diagnostic_path);

#endif
