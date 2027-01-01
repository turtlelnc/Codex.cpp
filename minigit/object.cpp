#include "pack.h"

#include <zlib.h>

#include <charconv>
#include <fstream>
#include <system_error>

namespace fs = std::filesystem;

namespace minigit::object_storage {

std::optional<std::string> read_file(const fs::path &path, std::size_t max_size) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);
  if (error == std::errc::no_such_file_or_directory) return std::nullopt;
  if (error || !fs::is_regular_file(status)) throw Error("Invalid Git object storage path: " + path.u8string());
  const auto length = fs::file_size(path, error);
  if (error || length > max_size) throw Error("Cannot read Git object storage within limits: " + path.u8string());
  std::ifstream stream(path, std::ios::binary);
  if (!stream) throw Error("Cannot open Git object storage: " + path.u8string());
  std::string bytes(static_cast<std::size_t>(length), '\0');
  if (!stream.read(bytes.data(), static_cast<std::streamsize>(length)) || stream.peek() != EOF || stream.bad())
    throw Error("Git object storage changed during read: " + path.u8string());
  return bytes;
}

std::string inflate_exact(std::string_view compressed, std::size_t max_size) {
  z_stream stream{};
  if (inflateInit(&stream) != Z_OK) throw Error("Cannot initialize Git object decompression");
  struct Cleanup {
    z_stream &stream;
    ~Cleanup() { inflateEnd(&stream); }
  } cleanup{stream};
  stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(compressed.data()));
  stream.avail_in = static_cast<uInt>(compressed.size());
  std::string output;
  int result;
  do {
    char buffer[16384];
    stream.next_out = reinterpret_cast<Bytef *>(buffer);
    stream.avail_out = sizeof buffer;
    result = inflate(&stream, Z_NO_FLUSH);
    const auto produced = sizeof buffer - stream.avail_out;
    if (produced > max_size - output.size()) throw Error("Git object exceeds its decompression limit");
    output.append(buffer, produced);
  } while (result == Z_OK);
  if (result != Z_STREAM_END || stream.avail_in != 0) throw Error("Invalid Git object compression stream");
  return output;
}

std::string_view type_name(ObjectType type) {
  switch (type) {
  case ObjectType::commit: return "commit";
  case ObjectType::tree: return "tree";
  case ObjectType::blob: return "blob";
  case ObjectType::tag: return "tag";
  }
  throw Error("Unknown Git object type");
}

void verify(const Object &object, std::string_view expected_id) {
  std::string header(type_name(object.type));
  header += ' ' + std::to_string(object.data.size()) + '\0';
  if (expected_id != digest(header, expected_id.size(), object.data))
    throw Error("Git object digest does not match its ID");
}

} // namespace minigit::object_storage

namespace minigit {
namespace {

std::string decode_id(std::string_view hex) {
  const auto digit = [](char character) -> unsigned {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    throw Error("Invalid hexadecimal Git object ID");
  };
  std::string id;
  for (std::size_t index = 0; index < hex.size(); index += 2)
    id += static_cast<char>(digit(hex[index]) * 16 + digit(hex[index + 1]));
  return id;
}

std::string encode_id(std::string_view id) {
  constexpr std::string_view hex = "0123456789abcdef";
  std::string result;
  for (unsigned char byte : id) {
    result += hex[byte >> 4];
    result += hex[byte & 15];
  }
  return result;
}

ObjectType loose_type(std::string_view type) {
  if (type == "commit") return ObjectType::commit;
  if (type == "tree") return ObjectType::tree;
  if (type == "blob") return ObjectType::blob;
  if (type == "tag") return ObjectType::tag;
  throw Error("Invalid loose Git object type");
}

Object parse_loose(std::string_view compressed) {
  auto content = object_storage::inflate_exact(compressed, object_storage::max_object + 64);
  const auto separator = content.find(' ');
  const auto terminator = content.find('\0');
  if (separator == content.npos || terminator == content.npos || separator + 1 >= terminator || terminator > 64)
    throw Error("Invalid loose Git object header");
  const auto type = loose_type(std::string_view(content).substr(0, separator));
  const auto first = content.data() + separator + 1;
  const auto last = content.data() + terminator;
  std::size_t length = 0;
  const auto parsed = std::from_chars(first, last, length);
  if (parsed.ec != std::errc() || parsed.ptr != last || (*first == '0' && last - first > 1) ||
      length > object_storage::max_object || length != content.size() - terminator - 1)
    throw Error("Invalid loose Git object length");
  content.erase(0, terminator + 1);
  return {type, std::move(content)};
}

} // namespace

std::optional<Object> read_object(const Repository &repository, std::string_view object_id) {
  if (object_id.size() != repository.object_id_hex_size()) throw Error("Expected a full Git object ID");
  const auto raw_id = decode_id(object_id);
  const auto name = encode_id(raw_id);
  const auto objects = repository.common_dir() / "objects";
  const auto fanout = objects / name.substr(0, 2);
  std::error_code error;
  const auto status = fs::symlink_status(fanout, error);
  if (error != std::errc::no_such_file_or_directory) {
    if (error || !fs::is_directory(status)) throw Error("Invalid Git loose object directory: " + fanout.u8string());
    const auto loose = object_storage::read_file(fanout / name.substr(2), object_storage::max_object + 1024 * 1024);
    if (loose) {
      auto object = parse_loose(*loose);
      object_storage::verify(object, raw_id);
      return object;
    }
  }
  return object_storage::read_packed(objects, raw_id);
}

} // namespace minigit
