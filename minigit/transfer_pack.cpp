#include "transfer_pack.h"
#include "pack.h"
#include "tree.h"
#include "write.h"

#include <cstdint>
#include <limits>
#include <unordered_map>
#include <zlib.h>

namespace minigit {
namespace {

constexpr std::size_t pack_limit = 256 * 1024 * 1024;
constexpr std::size_t object_limit = 200000;
using object_storage::max_object;

unsigned kind(ObjectType type) {
  switch (type) {
  case ObjectType::commit:
    return 1;
  case ObjectType::tree:
    return 2;
  case ObjectType::blob:
    return 3;
  case ObjectType::tag:
    return 4;
  }
  throw Error("Invalid Git object type");
}

const char *name(unsigned type) {
  switch (type) {
  case 1:
    return "commit";
  case 2:
    return "tree";
  case 3:
    return "blob";
  case 4:
    return "tag";
  }
  throw Error("Invalid Git pack object type");
}

struct Input {
  std::string_view bytes;
  std::string_view take(std::size_t n) {
    if (n > bytes.size())
      throw Error("Truncated Git pack");
    const auto head = bytes.substr(0, n);
    bytes.remove_prefix(n);
    return head;
  }
  unsigned byte() { return static_cast<unsigned char>(take(1).front()); }
  std::uint32_t word() {
    std::uint32_t value = 0;
    for (unsigned char byte : take(4))
      value = (value << 8) | byte;
    return value;
  }
  std::size_t size(unsigned first, unsigned bits) {
    std::size_t value = first & ((1u << bits) - 1);
    for (auto part = first; part & 128; bits += 7) {
      part = byte();
      if (bits >= std::numeric_limits<std::size_t>::digits ||
          (part & 127) > (max_object >> bits))
        throw Error("Git pack object exceeds its limit");
      value |= static_cast<std::size_t>(part & 127) << bits;
    }
    if (value > max_object)
      throw Error("Git pack object exceeds its limit");
    return value;
  }
  std::size_t distance() {
    auto part = byte();
    std::size_t value = part & 127;
    while (part & 128) {
      if (value >= (pack_limit >> 7))
        throw Error("Git pack offset exceeds its limit");
      part = byte();
      value = ((value + 1) << 7) | (part & 127);
    }
    if (!value)
      throw Error("Zero Git pack delta offset");
    return value;
  }
};

void spend(std::size_t &budget, std::size_t amount) {
  if (amount > budget)
    throw Error("Git pack expansion exceeds its limit");
  budget -= amount;
}

std::string inflate_object(Input &input, std::size_t size) {
  z_stream stream{};
  if (inflateInit(&stream) != Z_OK)
    throw Error("Cannot initialize Git pack decompression");
  struct Cleanup {
    z_stream &stream;
    ~Cleanup() { inflateEnd(&stream); }
  } cleanup{stream};
  stream.next_in =
      reinterpret_cast<Bytef *>(const_cast<char *>(input.bytes.data()));
  stream.avail_in = static_cast<uInt>(input.bytes.size());
  std::string data(size + 1, '\0');
  stream.next_out = reinterpret_cast<Bytef *>(data.data());
  stream.avail_out = static_cast<uInt>(data.size());
  if (inflate(&stream, Z_FINISH) != Z_STREAM_END || stream.total_out != size)
    throw Error("Invalid packed Git object compression or length");
  input.take(stream.total_in);
  data.resize(size);
  return data;
}

std::string delta_data(std::string_view base, std::string_view delta,
                       std::size_t &budget) {
  Input input{delta};
  const auto base_size = input.size(input.byte(), 7);
  if (base.size() != base_size)
    throw Error("Git delta source size mismatch");
  const auto size = input.size(input.byte(), 7);
  spend(budget, size);
  std::string data;
  data.reserve(size);
  while (!input.bytes.empty()) {
    const auto command = input.byte();
    if (!command)
      throw Error("Invalid Git delta command");
    if (!(command & 128)) {
      if (command > size - data.size())
        throw Error("Git delta insert exceeds its result size");
      data.append(input.take(command));
    } else {
      std::size_t offset = 0, count = 0;
      for (unsigned i = 0; i < 4; ++i)
        if (command & (1u << i))
          offset |= static_cast<std::size_t>(input.byte()) << (i * 8);
      for (unsigned i = 0; i < 3; ++i)
        if (command & (16u << i))
          count |= static_cast<std::size_t>(input.byte()) << (i * 8);
      if (!count)
        count = 65536;
      if (offset > base.size() || count > base.size() - offset ||
          count > size - data.size())
        throw Error("Git delta copy exceeds its bounds");
      data.append(base.substr(offset, count));
    }
  }
  if (data.size() != size)
    throw Error("Git delta result size mismatch");
  return data;
}

std::string hex(std::string_view bytes) {
  const char *digits = "0123456789abcdef";
  std::string result;
  for (unsigned char byte : bytes) {
    result += digits[byte >> 4];
    result += digits[byte & 15];
  }
  return result;
}

void append_word(std::string &output, std::uint32_t word) {
  for (int shift = 24; shift >= 0; shift -= 8)
    output += static_cast<char>(word >> shift);
}

void append_object(std::string &output, const Object &object) {
  auto size = object.data.size();
  auto part = (kind(object.type) << 4) | (size & 15);
  size >>= 4;
  while (size != 0) {
    output += static_cast<char>(part | 128);
    part = size & 127;
    size >>= 7;
  }
  output += static_cast<char>(part);
  uLongf compressed_size =
      compressBound(static_cast<uLong>(object.data.size()));
  std::string data(compressed_size, '\0');
  if (compress2(reinterpret_cast<Bytef *>(data.data()), &compressed_size,
                reinterpret_cast<const Bytef *>(object.data.data()),
                static_cast<uLong>(object.data.size()),
                Z_DEFAULT_COMPRESSION) != Z_OK)
    throw Error("Cannot compress Git pack object");
  if (output.size() > pack_limit ||
      compressed_size > pack_limit - output.size())
    throw Error("Git pack exceeds its size limit");
  output.append(data.data(), compressed_size);
}

using ObjectTypes = std::unordered_map<std::string, std::optional<ObjectType>>;

template <class Visit>
void walk_objects(const Repository &repo, const std::string &root,
                  std::optional<ObjectType> root_type, ObjectTypes &seen,
                  std::size_t &budget, Visit visit,
                  const std::set<std::string> &boundary = {}) {
  std::vector<std::string> pending;
  auto add = [&](std::string_view id, std::optional<ObjectType> type) {
    if (id.size() != repo.object_id_hex_size() ||
        id.find_first_not_of("0123456789abcdef") != id.npos)
      throw Error("Invalid Git pack object reference");
    auto found = seen.try_emplace(std::string(id), type);
    if (found.second) {
      if (seen.size() > object_limit)
        throw Error("Git pack exceeds its object count limit");
      pending.emplace_back(id);
    } else if (type) {
      auto &expected = found.first->second;
      if (expected && expected != type)
        throw Error("Conflicting Git object types");
      expected = type;
    }
  };
  add(root, root_type);
  while (!pending.empty()) {
    auto id = std::move(pending.back());
    pending.pop_back();
    auto object = read_object(repo, id);
    if (!object || object->data.size() > budget)
      throw Error("Missing Git pack object or traversal limit exceeded");
    budget -= object->data.size();
    auto &expected = seen.at(id);
    if (expected && *expected != object->type)
      throw Error("Unexpected Git object type: " + id);
    expected = object->type;
    if (object->type == ObjectType::tree) {
      for (const auto &entry :
           parse_tree(object->data, repo.object_id_hex_size()))
        if (entry.mode != 0160000)
          add(entry.object_id,
              entry.mode == 0040000 ? ObjectType::tree : ObjectType::blob);
    } else if (object->type == ObjectType::commit ||
               object->type == ObjectType::tag) {
      std::string_view header(object->data);
      const auto end = header.find("\n\n");
      if (end == header.npos)
        throw Error("Invalid Git pack commit or tag header");
      header = header.substr(0, end);
      const bool commit = object->type == ObjectType::commit;
      const std::string_view prefix = commit ? "tree " : "object ";
      const auto line = header.substr(0, header.find('\n'));
      if (line.substr(0, prefix.size()) != prefix)
        throw Error("Missing Git object target");
      add(line.substr(prefix.size()),
          commit ? std::optional<ObjectType>(ObjectType::tree) : std::nullopt);
      const bool shallow = commit && boundary.count(id) != 0;
      while (commit && !header.empty()) {
        const auto newline = header.find('\n');
        const auto field = header.substr(0, newline);
        if (field.substr(0, 7) == "parent ") {
          const auto parent = field.substr(7);
          if (parent.size() != repo.object_id_hex_size() ||
              parent.find_first_not_of("0123456789abcdef") != parent.npos)
            throw Error("Invalid Git pack commit parent");
          if (!shallow)
            add(parent, ObjectType::commit);
        }
        header.remove_prefix(newline == header.npos ? header.size()
                                                    : newline + 1);
      }
    }
    visit(*object);
  }
}

} // namespace

bool validate_history(const Repository &repo, const std::string &tip,
                      const std::string &ancestor,
                      const std::set<std::string> &boundary, HistoryMode mode) {
  ObjectTypes seen;
  std::size_t budget = pack_limit;
  walk_objects(
      repo, tip, ObjectType::commit, seen, budget, [](const Object &) {},
      mode == HistoryMode::restore ? std::set<std::string>{} : boundary);
  if (mode == HistoryMode::restore) {
    // All former boundaries share one traversal budget and visited set.
    for (const auto &cut : boundary)
      walk_objects(repo, cut, ObjectType::commit, seen, budget,
                   [](const Object &) {});
  }
  if (mode == HistoryMode::shallow_clone)
    for (const auto &cut : boundary) {
      auto entry = seen.find(cut);
      if (entry == seen.end() || entry->second != ObjectType::commit)
        throw Error("Unreachable shallow boundary");
    }
  if (ancestor.empty())
    return true;
  const auto found = seen.find(ancestor);
  return found != seen.end() && found->second == ObjectType::commit;
}

void import_pack(const Repository &repo, std::string_view bytes) {
  const auto hash_size = repo.object_id_hex_size() / 2;
  if (bytes.size() < 12 + hash_size || bytes.size() > pack_limit)
    throw Error("Invalid Git pack size");
  const auto content = bytes.substr(0, bytes.size() - hash_size);
  if (object_storage::digest(content, hash_size) !=
      bytes.substr(content.size()))
    throw Error("Git pack checksum mismatch");
  Input input{content};
  if (input.take(4) != "PACK")
    throw Error("Invalid Git pack signature");
  const auto version = input.word();
  if (version != 2 && version != 3)
    throw Error("Unsupported Git pack version");
  const auto count = input.word();
  if (count > object_limit || count > input.bytes.size())
    throw Error("Invalid Git pack object count");
  struct Entry {
    unsigned type, depth = 0;
    std::string data, id;
  };
  std::vector<Entry> entries;
  entries.reserve(count);
  std::unordered_map<std::size_t, std::size_t> offsets;
  std::unordered_map<std::string, std::vector<std::size_t>> waiting_ids;
  std::unordered_map<std::size_t, std::vector<std::size_t>> waiting_offsets;
  std::vector<std::size_t> ready;
  std::size_t budget = pack_limit;
  for (std::size_t i = 0; i < count; ++i) {
    const auto offset = content.size() - input.bytes.size();
    const auto header = input.byte();
    Entry entry{(header >> 4) & 7, 0, {}, {}};
    const auto size = input.size(header, 4);
    if (entry.type >= 1 && entry.type <= 4)
      ready.push_back(i);
    else if (entry.type == 6) {
      const auto distance = input.distance();
      const auto base =
          distance <= offset ? offsets.find(offset - distance) : offsets.end();
      if (base == offsets.end())
        throw Error("Git pack offset delta has no base");
      waiting_offsets[base->second].push_back(i);
    } else if (entry.type == 7) {
      waiting_ids[std::string(input.take(hash_size))].push_back(i);
    } else
      throw Error("Invalid Git pack entry type");
    spend(budget, size);
    entry.data = inflate_object(input, size);
    entries.push_back(std::move(entry));
    offsets.emplace(offset, i);
  }
  if (!input.bytes.empty())
    throw Error("Unexpected bytes after Git pack objects");
  for (std::size_t index = 0; index < ready.size(); ++index) {
    const auto which = ready[index];
    auto &object = entries[which];
    const auto header = std::string(name(object.type)) + ' ' +
                        std::to_string(object.data.size()) + '\0';
    object.id = object_storage::digest(header, hash_size, object.data);
    auto resolve = [&](const std::vector<std::size_t> &children) {
      for (const auto child_index : children) {
        auto &child = entries[child_index];
        if (object.depth >= 64)
          throw Error("Git pack delta chain exceeds its depth limit");
        child.data = delta_data(object.data, child.data, budget);
        child.type = object.type;
        child.depth = object.depth + 1;
        ready.push_back(child_index);
      }
    };
    if (const auto dependents = waiting_offsets.find(which);
        dependents != waiting_offsets.end())
      resolve(dependents->second);
    if (const auto dependents = waiting_ids.find(object.id);
        dependents != waiting_ids.end()) {
      resolve(dependents->second);
      waiting_ids.erase(dependents);
    }
  }
  if (ready.size() != entries.size())
    throw Error("Git pack contains unresolved delta bases");
  for (const auto &object : entries)
    if (write_object(repo, name(object.type), object.data) != hex(object.id))
      throw Error("Git pack object ID changed during import");
}

std::string export_pack(const Repository &repo, const std::string &tip,
                        const std::string &exclude) {
  if (tip.empty())
    throw Error("Missing Git pack tip");
  std::string output("PACK");
  append_word(output, 2);
  append_word(output, 0);
  ObjectTypes seen;
  std::size_t budget = pack_limit;
  std::uint32_t count = 0;
  if (!exclude.empty())
    walk_objects(repo, exclude, std::nullopt, seen, budget,
                 [](const Object &) {});
  walk_objects(repo, tip, std::nullopt, seen, budget,
               [&](const Object &object) {
                 append_object(output, object);
                 ++count;
               });
  std::string encoded_count;
  append_word(encoded_count, count);
  output.replace(8, 4, encoded_count);
  const auto hash_size = repo.object_id_hex_size() / 2;
  if (output.size() > pack_limit - hash_size)
    throw Error("Git pack exceeds its size limit");
  output += object_storage::digest(output, hash_size);
  return output;
}
} // namespace minigit
