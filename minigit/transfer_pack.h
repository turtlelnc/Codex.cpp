#pragma once
#include "repository.h"

namespace minigit {
bool validate_history(const Repository &repo, const std::string &tip,
                      const std::string &ancestor);
void import_pack(const Repository &repo, std::string_view bytes);
std::string export_pack(const Repository &repo, const std::string &tip,
                        const std::string &exclude);
} // namespace minigit
