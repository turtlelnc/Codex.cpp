#ifndef MINIGIT_OBJECT_H
#define MINIGIT_OBJECT_H

#include "repository.h"

namespace minigit {

enum class ObjectType { commit, tree, blob, tag };

struct Object {
  ObjectType type;
  std::string data;
};

// Accepts a full repository-format object ID. Missing objects return std::nullopt.
// Invalid IDs, malformed storage, and objects beyond resource limits throw Error.
std::optional<Object> read_object(const Repository &repository, std::string_view object_id);

} // namespace minigit

#endif
