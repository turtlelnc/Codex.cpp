#include "tree.h"

#include <set>

namespace minigit {
namespace {

constexpr std::uint32_t directory_mode = 0040000;
constexpr std::size_t max_tree_bytes = 64 * 1024 * 1024;
constexpr std::size_t max_tree_entries = 1'000'000;
constexpr std::size_t max_path_depth = 256;
constexpr std::size_t max_path_bytes = 64 * 1024;

bool valid_name(std::string_view name) {
  return !name.empty() && name != "." && name != ".." &&
         name.find('/') == std::string_view::npos && name.find('\0') == std::string_view::npos;
}

std::uint32_t parse_mode(std::string_view value) {
  if (value.size() < 5 || value.size() > 6)
    throw Error("Invalid tree entry mode");
  std::uint32_t mode = 0;
  for (char digit : value) {
    if (digit < '0' || digit > '7')
      throw Error("Invalid tree entry mode");
    mode = (mode << 3) | static_cast<std::uint32_t>(digit - '0');
  }
  if (mode != directory_mode && mode != 0120000 && mode != 0160000 &&
      (mode & ~0777u) != 0100000)
    throw Error("Unsupported tree entry mode");
  return mode;
}

std::string hex_id(std::string_view bytes) {
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(bytes.size() * 2);
  for (unsigned char byte : bytes) {
    result.push_back(hex[byte >> 4]);
    result.push_back(hex[byte & 15]);
  }
  return result;
}

std::optional<Object> read_typed(const Repository &repository, std::string_view id, ObjectType type) {
  auto object = read_object(repository, id);
  if (object && object->type != type)
    throw Error("Unexpected Git object type");
  return object;
}

} // namespace

std::vector<TreeEntry> parse_tree(std::string_view bytes, std::size_t object_id_hex_size) {
  if (object_id_hex_size != 40 && object_id_hex_size != 64)
    throw Error("Unsupported tree object ID size");
  if (bytes.size() > max_tree_bytes)
    throw Error("Tree exceeds size limit");
  const auto id_size = object_id_hex_size / 2;
  std::set<std::string_view> names;
  std::vector<TreeEntry> result;
  while (!bytes.empty()) {
    if (result.size() == max_tree_entries)
      throw Error("Tree has too many entries");
    const auto separator = bytes.substr(0, 7).find(' ');
    if (separator == std::string_view::npos)
      throw Error("Missing tree mode separator");
    const auto mode = parse_mode(bytes.substr(0, separator));
    bytes.remove_prefix(separator + 1);
    const auto terminator = bytes.find('\0');
    if (terminator == std::string_view::npos || bytes.size() - terminator - 1 < id_size)
      throw Error("Truncated tree entry");
    const auto name = bytes.substr(0, terminator);
    if (!valid_name(name) || !names.insert(name).second)
      throw Error("Invalid or duplicate tree entry name");
    const auto id = bytes.substr(terminator + 1, id_size);
    result.push_back({mode, std::string(name), hex_id(id)});
    bytes.remove_prefix(terminator + 1 + id_size);
  }
  return result;
}

std::optional<std::vector<TreeEntry>> read_tree(const Repository &repository, std::string_view tree_id) {
  auto object = read_typed(repository, tree_id, ObjectType::tree);
  if (!object)
    return std::nullopt;
  return parse_tree(object->data, repository.object_id_hex_size());
}

std::optional<std::string> commit_tree(const Repository &repository, std::string_view commit_id) {
  auto commit = read_typed(repository, commit_id, ObjectType::commit);
  if (!commit)
    return std::nullopt;
  const std::string_view data = commit->data;
  constexpr std::string_view prefix = "tree ";
  const auto length = prefix.size() + repository.object_id_hex_size();
  if (data.size() <= length || data.substr(0, prefix.size()) != prefix || data[length] != '\n')
    throw Error("Invalid commit tree header");
  const auto id = data.substr(prefix.size(), length - prefix.size());
  if (id.find_first_not_of("0123456789abcdef") != std::string_view::npos)
    throw Error("Invalid commit tree ID");
  return std::string(id);
}

std::optional<TreeEntry> resolve_tree_path(const Repository &repository, std::string_view commit_id,
                                           std::string_view path) {
  if (path.size() > max_path_bytes)
    throw Error("Tree path exceeds size limit");
  std::vector<std::string_view> components;
  if (!path.empty()) {
    for (;;) {
      const auto slash = path.find('/');
      const auto name = path.substr(0, slash);
      if (!valid_name(name) || components.size() == max_path_depth)
        throw Error("Invalid tree path");
      components.push_back(name);
      if (slash == std::string_view::npos)
        break;
      path.remove_prefix(slash + 1);
    }
  }

  auto root = commit_tree(repository, commit_id);
  if (!root)
    return std::nullopt;
  TreeEntry current{directory_mode, {}, std::move(*root)};
  std::size_t remaining = 2 * max_tree_bytes;
  for (const auto name : components) {
    if (current.mode != directory_mode)
      return std::nullopt;
    const auto object = read_typed(repository, current.object_id, ObjectType::tree);
    if (!object)
      return std::nullopt;
    if (object->data.size() > remaining)
      throw Error("Tree traversal exceeds size limit");
    remaining -= object->data.size();
    auto entries = parse_tree(object->data, repository.object_id_hex_size());
    bool found = false;
    for (auto &entry : entries) {
      if (entry.name == name) {
        current = std::move(entry);
        found = true;
        break;
      }
    }
    if (!found)
      return std::nullopt;
  }
  return current;
}

} // namespace minigit
