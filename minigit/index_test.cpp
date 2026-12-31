#include "index.h"
#include "object.h"

#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>

namespace fs = std::filesystem;
using minigit::Repository;

namespace {

void require(bool condition, const char *message) {
  if (!condition) throw std::runtime_error(message);
}

void write(const fs::path &path, std::string_view content) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary);
  stream.write(content.data(), static_cast<std::streamsize>(content.size()));
  stream.close();
  require(static_cast<bool>(stream), "could not write index fixture");
}

struct TemporaryDirectory {
  fs::path path;

  TemporaryDirectory() {
    const auto time = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() / ("minigit-index-test-" + std::to_string(time));
    require(fs::create_directory(path), "could not create index fixture directory");
  }

  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

void append_number(std::string &bytes, std::uint32_t value, unsigned int width) {
  while (width) {
    --width;
    bytes += static_cast<char>((value >> (width * 8)) & 0xff);
  }
}

std::string header(unsigned int version, unsigned int count) {
  std::string bytes = "DIRC";
  append_number(bytes, version, 4);
  append_number(bytes, count, 4);
  return bytes;
}

std::string entry(std::string_view suffix, unsigned int version, unsigned int flags,
                  unsigned int extended = 0, unsigned int remove_prefix = 0) {
  std::string bytes;
  for (unsigned int value : {1u, 2u, 3u, 4u, 5u, 6u, 0100644u, 7u, 8u, 9u})
    append_number(bytes, value, 4);
  bytes.append(20, '\x12');
  append_number(bytes, flags, 2);
  if (flags & 0x4000) append_number(bytes, extended, 2);
  if (version == 4) append_number(bytes, remove_prefix, 1);
  bytes.append(suffix);
  bytes += '\0';
  if (version < 4) bytes.append((8 - bytes.size() % 8) % 8, '\0');
  return bytes;
}

void require_error(const Repository &repository, std::string_view content, const char *message) {
  write(repository.git_dir() / "index", content);
  try {
    minigit::read_index(repository);
  } catch (const minigit::Error &) {
    return;
  }
  throw std::runtime_error(message);
}

void check_index(const fs::path &root) {
  const auto metadata = root / ".git";
  fs::create_directories(metadata / "objects");
  fs::create_directories(metadata / "refs");
  write(metadata / "HEAD", "ref: refs/heads/main\n");
  write(metadata / "config", "[core]\n\trepositoryformatversion = 0\n\tbare = false\n");
  const auto repository = Repository::open(root);
  const auto index_file = metadata / "index";
  const std::string no_checksum(20, '\0');
  const auto absent = minigit::read_index(repository);
  require(absent.version == 0 && absent.entries.empty(), "missing index was not treated as absent");

  const auto version_three = header(3, 1) + entry("abcd", 3, 0xc004, 0x6000);
  write(index_file, version_three + no_checksum);
  const auto normal = minigit::read_index(repository);
  require(normal.version == 3 && !normal.checksum_verified && normal.entries.size() == 1,
          "version three or Git skipHash checksum was misread");
  const auto &file = normal.entries.front();
  require(file.path == "abcd" && file.object_id == "1212121212121212121212121212121212121212" &&
              file.stage == 0 && file.assume_valid && file.skip_worktree && file.intent_to_add &&
              file.mode == 0100644 && file.stat.inode == 6 && file.stat.size == 9,
          "index metadata or flags were misread");

  const auto version_four = header(4, 2) + entry("a/b", 4, 3) + entry("c", 4, 3, 0, 1);
  write(index_file, version_four + no_checksum);
  const auto compressed = minigit::read_index(repository);
  require(compressed.version == 4 && compressed.entries.size() == 2 && compressed.entries[1].path == "a/c",
          "version four index path was not reconstructed");

  auto optional_extension = header(2, 0) + "TEST";
  append_number(optional_extension, 1, 4);
  optional_extension += 'a';
  write(index_file, optional_extension + no_checksum);
  require(minigit::read_index(repository).entries.empty(), "optional index extension was not skipped");
  optional_extension[12] = 't';
  require_error(repository, optional_extension + no_checksum, "unknown required index extension was accepted");
  require_error(repository, header(2, 1) + no_checksum, "truncated index entry was accepted");
  require_error(repository, version_three + std::string(20, 'x'), "invalid checksum was accepted");
  require_error(repository, header(2, 1) + entry("abc", 2, 0x4003) + no_checksum,
                "extended flags in version two were accepted");
  require_error(repository, header(4, 1) + entry("a", 4, 1, 0, 1) + no_checksum,
                "version four prefix removed more bytes than available");
  require_error(repository, header(2, 1) + entry("a/../b", 2, 6) + no_checksum,
                "invalid path was accepted");
  require_error(repository, header(3, 2) + entry("b", 3, 1) + entry("a", 3, 1) + no_checksum,
                "out-of-order index was accepted");
  auto bad_padding = header(2, 1) + entry("ab", 2, 2);
  bad_padding.back() = 'x';
  require_error(repository, bad_padding + no_checksum, "nonzero padding was accepted");
}

void inspect(const fs::path &root, const fs::path &output) {
  const auto repository = Repository::discover(root);
  require(repository.has_value(), "index fixture repository was not discovered");
  const auto index = minigit::read_index(*repository);
  require(index.checksum_verified, "Git fixture checksum was not verified");
  std::ofstream stream(output, std::ios::binary);
  for (const auto &file : index.entries)
    stream << std::oct << std::setfill('0') << std::setw(6) << file.mode << ' ' << std::dec << file.object_id
           << ' ' << file.stage << '\t' << file.path << '\0';
  stream.close();
  require(static_cast<bool>(stream), "could not write index interoperability output");
  std::cout << index.version << '\n';
}

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc == 4 && std::string_view(argv[1]) == "--inspect") {
      inspect(fs::u8path(argv[2]), fs::u8path(argv[3]));
      return 0;
    }
    if (argc == 5 && std::string_view(argv[1]) == "--blob") {
      const auto repository = Repository::discover(fs::u8path(argv[2]));
      require(repository.has_value(), "object fixture repository was not discovered");
      const auto object = minigit::read_object(*repository, argv[3]);
      require(object && object->type == minigit::ObjectType::blob, "expected a Git blob");
      write(fs::u8path(argv[4]), object->data);
      return 0;
    }
    require(argc == 1, "unrecognized index test arguments");
    TemporaryDirectory directory;
    check_index(directory.path);
    return 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
