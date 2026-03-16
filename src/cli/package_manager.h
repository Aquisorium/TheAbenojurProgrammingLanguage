#ifndef ABENOJUR_PACKAGE_MANAGER_H
#define ABENOJUR_PACKAGE_MANAGER_H

#include <stdbool.h>

#include "project_config.h"

bool aben_get_current_directory(char **out_path);
bool aben_find_repo_root_from_tool(const char *argv0, char **out_repo_root);
bool aben_install_package(const char *project_root,
                          const char *tool_repo_root,
                          const char *package_name,
                          const char *requested_version,
                          bool use_latest,
                          bool *used_latest_resolution,
                          char **resolved_version,
                          char **error_message,
                          char **warning_message);
bool aben_ensure_config_dependencies(const char *project_root,
                                     const char *tool_repo_root,
                                     const AbenProjectConfig *config,
                                     char **error_message,
                                     char **warning_message);

#endif
