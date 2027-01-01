#pragma once
#include "status.h"

namespace minigit {
bool ignored_file(const Repository &repo, const std::string &path);
std::vector<StatusEntry>
worktree_status(const Repository &repo,
                const std::function<bool(std::string_view)> &include = {},
                bool restrict_links = false);
} // namespace minigit
