#include "digest.h"
#include "tree.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <zlib.h>

namespace {
namespace fs = std::filesystem;

void require(bool ok, const char *error) {
  if (!ok)
    throw std::runtime_error(error);
}

template <class Function> void require_error(Function test) {
  try {
    test();
  } catch (const minigit::Error &) {
    return;
  }
  throw std::runtime_error("Expected MiniGit error");
}

void write(const fs::path &path, const std::string &data) {
  fs::create_directories(path.parent_path());
  std::ofstream file(path, std::ios::binary);
  file << data;
  file.close();
  require(bool(file), "Cannot write fixture");
}

struct Id {
  std::string bytes, text;
};

Id store(const fs::path &git, std::size_t width, const std::string &kind, const std::string &data) {
  auto plain = kind + " " + std::to_string(data.size()) + '\0' + data;
  Id id{minigit::object_storage::digest(plain, width), {}};
  for (unsigned char c : id.bytes) {
    constexpr char hex[] = "0123456789abcdef";
    id.text.push_back(hex[c >> 4]);
    id.text.push_back(hex[c & 15]);
  }
  auto length = compressBound(static_cast<uLong>(plain.size()));
  std::string compressed(length, '\0');
  require(compress(reinterpret_cast<Bytef *>(compressed.data()), &length,
                   reinterpret_cast<const Bytef *>(plain.data()), static_cast<uLong>(plain.size())) == Z_OK,
          "Cannot compress fixture");
  compressed.resize(length);
  write(git / "objects" / id.text.substr(0, 2) / id.text.substr(2), compressed);
  return id;
}

std::string entry(const std::string &mode, const std::string &name, const Id &id) {
  return mode + " " + name + '\0' + id.bytes;
}

void test_format(const fs::path &root, std::size_t width) {
  const auto git = root / ".git";
  fs::create_directories(git / "refs");
  write(git / "HEAD", "ref: refs/heads/main\n");
  write(git / "config", width == 20 ? "[core]\nrepositoryformatversion = 0\n"
                                   : "[core]\nrepositoryformatversion = 1\n[extensions]\nobjectformat = sha256\n");
  const auto blob = store(git, width, "blob", "hello");
  const auto nested = store(git, width, "tree", entry("100755", "script", blob));
  const auto tree = store(git, width, "tree",
                          entry("40000", "dir", nested) + entry("120000", "link", blob));
  const auto commit = store(git, width, "commit", "tree " + tree.text + "\n\nfixture\n");
  const auto repository = minigit::Repository::open(root);
  require(minigit::commit_tree(repository, commit.text) == tree.text, "Commit tree mismatch");
  const auto entries = minigit::read_tree(repository, tree.text);
  require(entries && entries->size() == 2 && entries->front().name == "dir", "Tree list mismatch");
  const auto file = minigit::resolve_tree_path(repository, commit.text, "dir/script");
  require(file && file->mode == 0100755 && file->object_id == blob.text, "Nested lookup mismatch");
  const auto top = minigit::resolve_tree_path(repository, commit.text, "");
  require(top && top->mode == 0040000 && top->object_id == tree.text, "Root lookup mismatch");
  require(!minigit::resolve_tree_path(repository, commit.text, "link/script"), "Followed symlink entry");
  require(!minigit::resolve_tree_path(repository, commit.text, "dir/missing"), "Found missing entry");
  require_error([&] { minigit::resolve_tree_path(repository, commit.text, "dir/"); });
  require_error([&] { minigit::resolve_tree_path(repository, commit.text, "dir/../link"); });
  require_error([&] { minigit::commit_tree(repository, blob.text); });
  const auto raw = entry("100644", "n", blob);
  require_error([&] { minigit::parse_tree(raw.substr(0, raw.size() - 1), width * 2); });
  require_error([&] { minigit::parse_tree(raw + raw, width * 2); });
  require_error([&] { minigit::parse_tree(entry("100644", "a/b", blob), width * 2); });
  require_error([&] { minigit::parse_tree(entry("100999", "x", blob), width * 2); });
}

} // namespace

int main() {
  try {
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto root = fs::temp_directory_path() / ("minigit-tree-test-" + std::to_string(stamp));
    require(fs::create_directory(root), "Cannot create test directory");
    struct Cleanup {
      fs::path root;
      ~Cleanup() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
      }
    } cleanup{root};
    test_format(root / "sha1", 20);
    test_format(root / "sha256", 32);
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
