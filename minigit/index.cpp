#include "index.h"
#include "digest.h"

#include <algorithm>
#include <fstream>
#include <limits>

namespace fs = std::filesystem;

namespace minigit {
namespace {

constexpr std::size_t index_limit = 64 * 1024 * 1024;
constexpr std::size_t entry_limit = 1000000;

[[noreturn]] void invalid(const fs::path &path, std::string_view reason) {
  throw Error(std::string(reason) + ": " + path.u8string());
}

std::optional<std::string> read_file(const fs::path &path) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  if (error == std::errc::no_such_file_or_directory || (!error && !fs::exists(status)))
    return std::nullopt;
  if (error || !fs::is_regular_file(status)) invalid(path, "Expected a regular Git index file");
  std::ifstream stream(path, std::ios::binary);
  if (!stream) invalid(path, "Cannot open Git index");
  std::string content;
  char buffer[16384];
  while (stream.read(buffer, sizeof buffer) || stream.gcount() != 0) {
    const auto length = static_cast<std::size_t>(stream.gcount());
    if (length > index_limit - content.size()) invalid(path, "Git index exceeds its size limit");
    content.append(buffer, length);
  }
  if (stream.bad() || !stream.eof()) invalid(path, "Cannot read Git index");
  return content;
}

class Reader {
public:
  Reader(std::string_view bytes, const fs::path &path) : bytes_(bytes), path_(path) {}

  std::size_t offset() const { return offset_; }
  std::size_t remaining() const { return bytes_.size() - offset_; }

  std::string_view take(std::size_t count) {
    if (count > remaining()) invalid(path_, "Truncated Git index");
    const auto value = bytes_.substr(offset_, count);
    offset_ += count;
    return value;
  }

  std::uint32_t number(std::size_t width) {
    std::uint32_t value = 0;
    for (unsigned char byte : take(width)) value = (value << 8) | byte;
    return value;
  }

  std::string_view terminated() {
    const auto end = bytes_.find('\0', offset_);
    if (end == bytes_.npos) invalid(path_, "Unterminated Git index path");
    const auto value = take(end - offset_);
    take(1);
    return value;
  }

  std::size_t prefix_removal(std::size_t previous_size) {
    auto byte = number(1);
    std::size_t value = byte & 0x7f;
    while (byte & 0x80) {
      if (value >= (std::numeric_limits<std::size_t>::max() >> 7))
        invalid(path_, "Git index path prefix overflows");
      byte = number(1);
      value = ((value + 1) << 7) | (byte & 0x7f);
    }
    if (value > previous_size) invalid(path_, "Git index path prefix exceeds the preceding path");
    return value;
  }

private:
  std::string_view bytes_;
  const fs::path &path_;
  std::size_t offset_ = 0;
};

bool all_zero(std::string_view bytes) {
  return std::all_of(bytes.begin(), bytes.end(), [](char byte) { return byte == '\0'; });
}

std::string hex_id(std::string_view bytes) {
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  result.reserve(bytes.size() * 2);
  for (unsigned char byte : bytes) {
    result += hex[byte >> 4];
    result += hex[byte & 0x0f];
  }
  return result;
}

bool valid_path(std::string_view path) {
  while (true) {
    const auto slash = path.find('/');
    const auto component = path.substr(0, slash);
    if (component.empty() || component == "." || component == "..") return false;
    if (slash == path.npos) return true;
    path.remove_prefix(slash + 1);
  }
}

IndexEntry read_entry(Reader &reader, const fs::path &path, unsigned int version,
                      std::size_t object_id_size, const IndexEntry *previous,
                      std::size_t &remaining_path_bytes) {
  const auto start = reader.offset();
  IndexEntry entry{};
  entry.stat.ctime_seconds = reader.number(4);
  entry.stat.ctime_nanoseconds = reader.number(4);
  entry.stat.mtime_seconds = reader.number(4);
  entry.stat.mtime_nanoseconds = reader.number(4);
  entry.stat.device = reader.number(4);
  entry.stat.inode = reader.number(4);
  entry.mode = reader.number(4);
  entry.stat.uid = reader.number(4);
  entry.stat.gid = reader.number(4);
  entry.stat.size = reader.number(4);
  entry.object_id = hex_id(reader.take(object_id_size));
  const auto flags = reader.number(2);
  entry.stage = (flags >> 12) & 3;
  entry.assume_valid = (flags & 0x8000) != 0;
  if (flags & 0x4000) {
    if (version == 2) invalid(path, "Extended Git index flags require index version 3 or 4");
    const auto extended = reader.number(2);
    if (extended & ~0x6000u) invalid(path, "Unsupported extended Git index flags");
    entry.skip_worktree = (extended & 0x4000) != 0;
    entry.intent_to_add = (extended & 0x2000) != 0;
  }
  if (entry.mode == 0040000) invalid(path, "Sparse Git indexes are unsupported");
  if (entry.mode != 0100644 && entry.mode != 0100755 && entry.mode != 0120000 && entry.mode != 0160000)
    invalid(path, "Invalid Git index entry mode");

  const std::string_view previous_path = previous ? std::string_view(previous->path) : std::string_view{};
  std::size_t prefix_size = 0;
  if (version == 4) prefix_size = previous_path.size() - reader.prefix_removal(previous_path.size());
  const auto suffix = reader.terminated();
  const auto path_size = prefix_size + suffix.size();
  if (path_size > remaining_path_bytes) invalid(path, "Expanded Git index paths exceed their size limit");
  remaining_path_bytes -= path_size;
  entry.path = previous_path.substr(0, prefix_size);
  entry.path.append(suffix);
  if (!valid_path(entry.path) || (flags & 0xfff) != std::min<std::size_t>(path_size, 0xfff))
    invalid(path, "Invalid Git index entry path");
  if (version < 4) {
    const auto padding = (8 - (reader.offset() - start) % 8) % 8;
    if (!all_zero(reader.take(padding))) invalid(path, "Invalid Git index entry padding");
  }
  if (previous && (entry.path < previous->path ||
                   (entry.path == previous->path && (previous->stage == 0 || entry.stage <= previous->stage))))
    invalid(path, "Git index entries are out of order or duplicated");
  return entry;
}

void read_extensions(Reader &reader, const fs::path &path) {
  while (reader.remaining()) {
    const auto signature = reader.take(4);
    const auto length = reader.number(4);
    if (signature.front() < 'A' || signature.front() > 'Z')
      invalid(path, "Unsupported required Git index extension " + std::string(signature));
    reader.take(length);
  }
}

} // namespace

Index read_index(const Repository &repository) {
  const auto path = repository.git_dir() / "index";
  if (!repository.work_tree()) invalid(path, "Cannot read the index of a bare repository");
  const auto content = read_file(path);
  if (!content) return {};

  const auto object_id_size = repository.object_id_hex_size() / 2;
  if (content->size() < 12 + object_id_size) invalid(path, "Truncated Git index header or checksum");
  const std::string_view bytes(*content);
  const auto payload = bytes.substr(0, bytes.size() - object_id_size);
  Reader reader(payload, path);
  if (reader.take(4) != "DIRC") invalid(path, "Invalid Git index signature");
  Index result;
  result.version = reader.number(4);
  if (result.version < 2 || result.version > 4) invalid(path, "Unsupported Git index version");
  const auto count = reader.number(4);
  const auto minimum_entry_size = 40 + object_id_size + 2 + 1;
  if (count > entry_limit || count > reader.remaining() / minimum_entry_size)
    invalid(path, "Invalid Git index entry count");

  const auto expected_checksum = bytes.substr(payload.size());
  if (!all_zero(expected_checksum)) {
    if (object_storage::digest(payload, object_id_size) != expected_checksum)
      invalid(path, "Git index checksum mismatch");
    result.checksum_verified = true;
  }
  std::size_t remaining_path_bytes = index_limit;
  result.entries.reserve(count);
  for (std::uint32_t i = 0; i < count; ++i) {
    const auto *previous = result.entries.empty() ? nullptr : &result.entries.back();
    result.entries.push_back(read_entry(reader, path, result.version, object_id_size, previous,
                                        remaining_path_bytes));
  }
  read_extensions(reader, path);
  return result;
}

} // namespace minigit
