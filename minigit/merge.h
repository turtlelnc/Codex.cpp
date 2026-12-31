#pragma once
#include "repository.h"

#ifndef _WIN32
namespace minigit {
// Conflicts leave the branch, worktree and index unchanged.
std::vector<std::string> merge(const Repository &repo,
                               const std::string &target, bool allow_fast_forward = false);
} // namespace minigit
#endif
