#include "pack.h"

#include <zlib.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <limits>
#include <system_error>

namespace fs = std::filesystem;

namespace minigit::object_storage {
namespace {

constexpr std::size_t max_pack = 256 * 1024 * 1024;
constexpr std::size_t max_index = 64 * 1024 * 1024;
constexpr std::size_t max_delta_budget = 256 * 1024 * 1024;
constexpr unsigned max_delta_depth = 32;

std::uint32_t u32(std::string_view bytes, std::size_t offset) {
  std::uint32_t value = 0;
  for (unsigned index = 0; index < 4; ++index)
    value = (value << 8) | static_cast<unsigned char>(bytes[offset + index]);
  return value;
}

class PackIndex {
public:
  PackIndex(std::string_view bytes, std::size_t hash_size) : bytes_(bytes), hash_size_(hash_size) {
    version_two_ = bytes.size() >= 8 && u32(bytes, 0) == 0xff744f63;
    if ((version_two_ && u32(bytes, 4) != 2) || (!version_two_ && hash_size != 20))
      throw Error("Unsupported Git pack index version");
    fanout_start_ = version_two_ ? 8 : 0;
    const auto fixed = fanout_start_ + 256 * 4;
    const auto overhead = fixed + 2 * hash_size;
    if (bytes.size() < overhead) throw Error("Truncated Git pack index header");
    count_ = u32(bytes, fixed - 4);
    const auto entry_size = hash_size + (version_two_ ? 8 : 4);
    if (count_ > (bytes.size() - overhead) / entry_size) throw Error("Truncated Git pack index tables");
    crc_start_ = fixed + count_ * hash_size;
    offset_start_ = crc_start_ + count_ * 4;
    large_start_ = offset_start_ + count_ * 4;
    const auto extra = bytes.size() - overhead - count_ * entry_size;
    if (version_two_ ? extra % 8 != 0 : extra != 0)
      throw Error("Invalid Git pack index table length");
    large_count_ = extra / 8;
    if (digest(bytes.substr(0, bytes.size() - hash_size), hash_size) != bytes.substr(bytes.size() - hash_size))
      throw Error("Git pack index checksum mismatch");

    std::size_t position = 0;
    for (unsigned bucket = 0; bucket < 256; ++bucket) {
      const auto next = u32(bytes, fanout_start_ + bucket * 4);
      if (next < position || next > count_) throw Error("Invalid Git pack index fanout count");
      for (; position < next; ++position) {
        const auto name = id(position);
        if (static_cast<unsigned char>(name.front()) != bucket || (position != 0 && id(position - 1) >= name))
          throw Error("Unsorted or invalid Git pack index object IDs");
      }
    }
  }

  std::size_t size() const { return count_; }
  std::string_view id(std::size_t index) const {
    const auto start = fanout_start_ + 256 * 4;
    const auto position = version_two_ ? start + index * hash_size_ : start + index * (hash_size_ + 4) + 4;
    return bytes_.substr(position, hash_size_);
  }
  std::optional<std::uint32_t> crc(std::size_t index) const {
    if (!version_two_) return std::nullopt;
    return u32(bytes_, crc_start_ + index * 4);
  }
  std::string_view pack_digest() const { return bytes_.substr(bytes_.size() - 2 * hash_size_, hash_size_); }

  std::optional<std::size_t> find(std::string_view name) const {
    const auto bucket = static_cast<unsigned char>(name.front());
    std::size_t first = bucket == 0 ? 0 : u32(bytes_, fanout_start_ + (bucket - 1) * 4);
    std::size_t last = u32(bytes_, fanout_start_ + bucket * 4);
    while (first < last) {
      const auto middle = first + (last - first) / 2;
      if (id(middle) < name) first = middle + 1;
      else last = middle;
    }
    return first != count_ && id(first) == name ? std::optional<std::size_t>(first) : std::nullopt;
  }

  std::uint64_t offset(std::size_t index) const {
    if (!version_two_) return u32(bytes_, 256 * 4 + index * (hash_size_ + 4));
    const auto offset = u32(bytes_, offset_start_ + index * 4);
    if ((offset & 0x80000000) == 0) return offset;
    const auto slot = offset & 0x7fffffff;
    if (slot >= large_count_) throw Error("Invalid Git pack large-offset slot");
    const auto location = large_start_ + static_cast<std::size_t>(slot) * 8;
    return (static_cast<std::uint64_t>(u32(bytes_, location)) << 32) | u32(bytes_, location + 4);
  }

private:
  std::string_view bytes_;
  std::size_t hash_size_;
  bool version_two_;
  std::size_t fanout_start_;
  std::size_t count_;
  std::size_t crc_start_;
  std::size_t offset_start_;
  std::size_t large_start_;
  std::size_t large_count_;
};

class Cursor {
public:
  explicit Cursor(std::string_view bytes) : remaining(bytes) {}

  unsigned byte() {
    if (remaining.empty()) throw Error("Truncated Git pack object");
    const auto value = static_cast<unsigned char>(remaining.front());
    remaining.remove_prefix(1);
    return value;
  }

  std::string_view take(std::size_t length) {
    if (length > remaining.size()) throw Error("Truncated Git pack object data");
    const auto value = remaining.substr(0, length);
    remaining.remove_prefix(length);
    return value;
  }

  std::string_view remaining;
};

std::size_t variable_size(Cursor &cursor, unsigned first, unsigned initial_bits) {
  std::size_t value = first & ((1u << initial_bits) - 1);
  unsigned next = first;
  for (unsigned shift = initial_bits; next & 128; shift += 7) {
    next = cursor.byte();
    if (shift >= std::numeric_limits<std::size_t>::digits || (next & 127) > (max_object >> shift))
      throw Error("Git pack object length exceeds its limit");
    value |= static_cast<std::size_t>(next & 127) << shift;
  }
  if (value > max_object) throw Error("Git pack object length exceeds its limit");
  return value;
}

std::size_t offset_distance(Cursor &cursor) {
  unsigned next = cursor.byte();
  std::size_t value = next & 127;
  while (next & 128) {
    if (value >= max_pack / 128) throw Error("Git pack offset delta distance exceeds its limit");
    next = cursor.byte();
    value = ((value + 1) << 7) | (next & 127);
  }
  if (value == 0) throw Error("Invalid zero Git pack offset delta distance");
  return value;
}

void spend(std::size_t length, std::size_t &budget) {
  if (length > budget) throw Error("Git pack delta expansion exceeds its resource limit");
  budget -= length;
}

std::string apply_delta(std::string_view base, std::string_view delta, std::size_t &budget) {
  Cursor cursor(delta);
  const auto source_size = variable_size(cursor, cursor.byte(), 7);
  const auto result_size = variable_size(cursor, cursor.byte(), 7);
  if (base.size() != source_size) throw Error("Git pack delta source size mismatch");
  spend(result_size, budget);
  std::string output;
  output.reserve(result_size);
  while (!cursor.remaining.empty()) {
    const auto command = cursor.byte();
    if (command == 0) throw Error("Invalid Git pack delta operation");
    if ((command & 128) == 0) {
      if (command > result_size - output.size()) throw Error("Git pack delta insert exceeds its result size");
      output.append(cursor.take(command));
      continue;
    }
    std::size_t offset = 0;
    std::size_t size = 0;
    for (unsigned byte = 0; byte < 4; ++byte)
      if (command & (1u << byte)) offset |= static_cast<std::size_t>(cursor.byte()) << (byte * 8);
    for (unsigned byte = 0; byte < 3; ++byte)
      if (command & (16u << byte)) size |= static_cast<std::size_t>(cursor.byte()) << (byte * 8);
    if (size == 0) size = 65536;
    if (offset > base.size() || size > base.size() - offset || size > result_size - output.size())
      throw Error("Git pack delta copy exceeds its source or result size");
    output.append(base.substr(offset, size));
  }
  if (output.size() != result_size) throw Error("Git pack delta result size mismatch");
  return output;
}

struct Offset {
  std::size_t start;
  std::size_t index;
};

class Pack {
public:
  Pack(std::string_view bytes, const PackIndex &index)
      : bytes_(bytes), index_(index), hash_size_(index.pack_digest().size()) {
    if (bytes.size() < 12 + hash_size_ || bytes.substr(0, 4) != "PACK" ||
        (u32(bytes, 4) != 2 && u32(bytes, 4) != 3) || u32(bytes, 8) != index.size())
      throw Error("Invalid Git pack header or index count mismatch");
    payload_end_ = bytes.size() - hash_size_;
    if (bytes.substr(payload_end_) != index.pack_digest() ||
        digest(bytes.substr(0, payload_end_), hash_size_) != index.pack_digest())
      throw Error("Git pack checksum mismatch");
    if (index.size() > payload_end_ - 12) throw Error("Truncated Git pack payload");
    offsets_.reserve(index.size());
    for (std::size_t entry = 0; entry < index.size(); ++entry) {
      const auto offset = index.offset(entry);
      if (offset < 12 || offset >= payload_end_) throw Error("Out-of-bounds Git pack entry offset");
      offsets_.push_back({static_cast<std::size_t>(offset), entry});
    }
    std::sort(offsets_.begin(), offsets_.end(), [](const Offset &a, const Offset &b) { return a.start < b.start; });
    if (offsets_.empty() ? payload_end_ != 12 : offsets_.front().start != 12)
      throw Error("Invalid first Git pack entry offset");
    if (std::adjacent_find(offsets_.begin(), offsets_.end(),
                           [](const Offset &a, const Offset &b) { return a.start == b.start; }) != offsets_.end())
      throw Error("Duplicate Git pack entry offset");
  }

  Object read(std::size_t entry) const {
    std::array<std::size_t, max_delta_depth> chain{};
    auto budget = max_delta_budget;
    return read_offset(static_cast<std::size_t>(index_.offset(entry)), chain, 0, budget);
  }

private:
  Object read_offset(std::size_t start, std::array<std::size_t, max_delta_depth> &chain, unsigned depth,
                     std::size_t &budget) const {
    if (depth == chain.size()) throw Error("Git pack delta chain exceeds its depth limit");
    if (std::find(chain.begin(), chain.begin() + depth, start) != chain.begin() + depth)
      throw Error("Cyclic Git pack delta chain");
    chain[depth] = start;
    const auto position = std::lower_bound(offsets_.begin(), offsets_.end(), start,
                                           [](const Offset &offset, std::size_t value) { return offset.start < value; });
    if (position == offsets_.end() || position->start != start) throw Error("Missing Git pack delta base offset");
    const auto next = position + 1;
    const auto end = next == offsets_.end() ? payload_end_ : next->start;
    const auto encoded = bytes_.substr(start, end - start);
    if (const auto crc = index_.crc(position->index);
        crc && crc32(0, reinterpret_cast<const Bytef *>(encoded.data()), static_cast<uInt>(encoded.size())) != *crc)
      throw Error("Git pack entry CRC mismatch");
    Cursor cursor(encoded);
    const auto first = cursor.byte();
    const auto type = (first >> 4) & 7;
    const auto length = variable_size(cursor, first, 4);
    std::optional<std::size_t> base_offset;
    if (type == 6) {
      const auto distance = offset_distance(cursor);
      if (distance > start) throw Error("Invalid Git pack delta base distance");
      base_offset = start - distance;
    }
    if (type == 7) {
      const auto base = index_.find(cursor.take(hash_size_));
      if (!base) throw Error("Git pack REF_DELTA base is missing from the pack");
      base_offset = static_cast<std::size_t>(index_.offset(*base));
    }
    if (type == 0 || type == 5) throw Error("Invalid Git pack object type");
    spend(length, budget);
    auto data = inflate_exact(cursor.remaining, length);
    if (data.size() != length) throw Error("Git pack entry length mismatch");
    constexpr std::array<ObjectType, 4> types{ObjectType::commit, ObjectType::tree, ObjectType::blob, ObjectType::tag};
    if (!base_offset) {
      Object object{types.at(type - 1), std::move(data)};
      verify(object, index_.id(position->index));
      return object;
    }
    const auto base = read_offset(*base_offset, chain, depth + 1, budget);
    Object object{base.type, apply_delta(base.data, data, budget)};
    verify(object, index_.id(position->index));
    return object;
  }

  std::string_view bytes_;
  const PackIndex &index_;
  std::size_t hash_size_;
  std::size_t payload_end_;
  std::vector<Offset> offsets_;
};

} // namespace

std::optional<Object> read_packed(const fs::path &objects, std::string_view raw_id) {
  const auto directory = objects / "pack";
  std::error_code error;
  const auto status = fs::symlink_status(directory, error);
  if (error == std::errc::no_such_file_or_directory) return std::nullopt;
  if (error || !fs::is_directory(status)) throw Error("Invalid Git pack directory: " + directory.u8string());
  auto files = fs::directory_iterator(directory, error);
  const auto end = fs::directory_iterator();
  while (!error && files != end) {
    auto path = files->path();
    if (path.extension() == ".idx" && path.filename().u8string().compare(0, 5, "pack-") == 0) {
      const auto index_data = read_file(path, max_index);
      if (!index_data) throw Error("Git pack index disappeared during read: " + path.u8string());
      const PackIndex index(*index_data, raw_id.size());
      if (auto entry = index.find(raw_id)) {
        path.replace_extension(".pack");
        const auto pack_data = read_file(path, max_pack);
        if (!pack_data) throw Error("Git pack is missing from its index: " + path.u8string());
        return Pack(*pack_data, index).read(*entry);
      }
    }
    files.increment(error);
  }
  if (error) throw Error("Cannot enumerate Git packs: " + directory.u8string());
  return std::nullopt;
}

} // namespace minigit::object_storage
