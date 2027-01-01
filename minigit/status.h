#ifndef MINIGIT_STATUS_H
#define MINIGIT_STATUS_H

#include "index.h"
#include "tree.h"

#include <functional>

namespace minigit {

// Stable status flag values used by the Web and Agent APIs.
enum StatusFlag : unsigned {
  index_new = 1u << 0,
  index_modified = 1u << 1,
  index_deleted = 1u << 2,
  index_typechange = 1u << 4,
  wt_new = 1u << 7,
  wt_modified = 1u << 8,
  wt_deleted = 1u << 9,
  wt_typechange = 1u << 10,
  conflicted = 1u << 15,
};

struct StatusEntry {
  std::string path;
  unsigned flags;
};

struct WorktreeEntry {
  std::uint32_t mode;
  // File or symlink bytes. A gitlink uses the nested HEAD ID, or an empty
  // string if the submodule is not initialized.
  std::string data;
};
class WorktreeFileLimit : public Error {
public:
  using Error::Error;
};

std::map<std::string, TreeEntry> head_entries(const Repository &repository);
std::optional<WorktreeEntry>
read_worktree_entry(const Repository &repository, std::string_view path,
                    std::uint32_t index_mode,
                    std::size_t max_bytes = 64 * 1024 * 1024,
                    bool reject_hardlinks = false);
std::vector<StatusEntry>
tracked_status(const Repository &repository, const Index &index,
               const std::function<bool(std::string_view)> &include = {},
               bool restrict_links = false);

} // namespace minigit

#endif
