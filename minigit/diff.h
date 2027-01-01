#ifndef MINIGIT_DIFF_H
#define MINIGIT_DIFF_H

#include "repository.h"

#include <functional>

namespace minigit {

struct DiffResult {
  std::string head;
  std::string text;
  bool truncated = false;
};

// Compare HEAD (or an empty tree on an unborn branch) against the final
// contents of tracked paths. An optional predicate can exclude workspace paths.
DiffResult
worktree_diff(const Repository &repository,
              const std::function<bool(std::string_view)> &include = {},
              std::size_t limit = 80000);

} // namespace minigit
#endif
