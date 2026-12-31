#ifndef MINIGIT_TREE_H
#define MINIGIT_TREE_H

#include "object.h"

#include <cstdint>

namespace minigit {

struct TreeEntry {
  std::uint32_t mode;
  std::string name;
  std::string object_id;
};

// Parse Git's binary tree representation for SHA-1 or SHA-256.
std::vector<TreeEntry> parse_tree(std::string_view bytes, std::size_t object_id_hex_size);
std::optional<std::vector<TreeEntry>> read_tree(const Repository &repository, std::string_view tree_id);
std::optional<std::string> commit_tree(const Repository &repository, std::string_view commit_id);

// Paths use slash separators and names are matched byte-for-byte. An empty
// path selects the root tree. Symlinks and submodule entries are never followed.
std::optional<TreeEntry> resolve_tree_path(const Repository &repository, std::string_view commit_id,
                                           std::string_view path);

} // namespace minigit

#endif
