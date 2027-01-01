#pragma once
#include "repository.h"
#include <set>

namespace minigit {
enum class HistoryMode { normal, shallow_clone, restore };
bool validate_history(const Repository &repo, const std::string &tip,
                      const std::string &ancestor,
                      const std::set<std::string> &boundary = {},
                      HistoryMode mode = HistoryMode::normal);
void import_pack(const Repository &repo, std::string_view bytes);
std::string export_pack(const Repository &repo, const std::string &tip,
                        const std::string &exclude);
} // namespace minigit
