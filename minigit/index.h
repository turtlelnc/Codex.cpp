#ifndef MINIGIT_INDEX_H
#define MINIGIT_INDEX_H

#include "repository.h"

#include <cstdint>

namespace minigit {

struct IndexStat {
  std::uint32_t ctime_seconds;
  std::uint32_t ctime_nanoseconds;
  std::uint32_t mtime_seconds;
  std::uint32_t mtime_nanoseconds;
  std::uint32_t device;
  std::uint32_t inode;
  std::uint32_t uid;
  std::uint32_t gid;
  std::uint32_t size;
};

struct IndexEntry {
  std::string path; // Repository-relative pathname bytes, with slash separators.
  std::string object_id; // Lowercase hexadecimal.
  std::uint32_t mode;
  unsigned int stage;
  bool assume_valid;
  bool skip_worktree;
  bool intent_to_add;
  IndexStat stat;
};

struct Index {
  unsigned int version = 0; // Zero when the worktree has no index file.
  bool checksum_verified = false; // False for an absent index or Git's zero checksum.
  std::vector<IndexEntry> entries;
};

// Reads the worktree's full index v2, v3, or v4. Throws Error on malformed or
// unsupported input, including a bare repository, split index or sparse index.
Index read_index(const Repository &repository);

} // namespace minigit

#endif
