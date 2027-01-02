#pragma once
#include "pack.h"

#include <set>

namespace minigit {

inline std::set<std::string> read_shallow(const Repository &repo) {
  constexpr std::size_t limit = 100000;
  const auto width = repo.object_id_hex_size();
  const auto bytes = object_storage::read_file(repo.common_dir() / "shallow", limit * (width + 1));
  std::set<std::string> boundary;
  if (!bytes)
    return boundary;
  std::string_view input(*bytes);
  while (!input.empty()) {
    const auto end = input.find('\n');
    const auto line = input.substr(0, end);
    if (line.size() != width || line.find_first_not_of("0123456789abcdef") != line.npos ||
        boundary.size() == limit || !boundary.emplace(line).second)
      throw Error("Invalid shallow Git boundary");
    input.remove_prefix(end == input.npos ? input.size() : end + 1);
  }
  return boundary;
}

} // namespace minigit
