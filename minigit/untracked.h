#pragma once
#include "status.h"

namespace minigit {
std::vector<StatusEntry>
worktree_status(const Repository &repo,
                const std::function<bool(std::string_view)> &include = {},
                bool restrict_links = false);
}
