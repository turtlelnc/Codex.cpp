#include "repository.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <system_error>

namespace fs = std::filesystem;
using minigit::Repository;

namespace {

const std::string first_id(40, '1');
const std::string second_id(40, '2');

void require(bool condition, const char *message) {
  if (!condition) throw std::runtime_error(message);
}

template <typename Callback>
void require_error(Callback test, const char *message) {
  try {
    test();
  } catch (const minigit::Error &) {
    return;
  }
  throw std::runtime_error(message);
}

void write(const fs::path &path, const std::string &content) {
  fs::create_directories(path.parent_path());
  std::ofstream stream(path, std::ios::binary);
  stream << content;
  stream.close();
  require(static_cast<bool>(stream), "could not write metadata fixture");
}

void fixture(const fs::path &metadata, bool bare) {
  fs::create_directories(metadata / "objects");
  fs::create_directories(metadata / "refs");
  write(metadata / "HEAD", "ref: refs/heads/main\n");
  write(metadata / "config", std::string("[core]\n\trepositoryformatversion = 0\n\tbare = ") +
                                 (bare ? "true\n" : "false\n"));
}

struct TemporaryDirectory {
  fs::path path;

  TemporaryDirectory() {
    const auto id = std::chrono::steady_clock::now().time_since_epoch().count();
    path = fs::temp_directory_path() / ("minigit-metadata-test-" + std::to_string(id));
    require(fs::create_directory(path), "could not create fixture directory");
    path = fs::canonical(path);
  }

  ~TemporaryDirectory() {
    std::error_code ignored;
    fs::remove_all(path, ignored);
  }
};

void worktree_tests(const fs::path &root) {
  fs::create_directories(root / "a" / "b");
  const auto metadata = root / ".git";
  fixture(metadata, false);
  require_error([&] { Repository::open(root / "a"); }, "open unexpectedly walked parents");
  const auto found = Repository::discover(root / "a" / "b");
  require(found && found->work_tree() == root, "discovery did not find worktree");
  const auto repo = *found;
  require(repo.git_dir() == metadata && repo.common_dir() == metadata, "incorrect metadata path");
  const auto unborn = repo.head();
  require(unborn.symbolic_name == "refs/heads/main" && !unborn.object_id, "incorrect unborn HEAD");
  require(repo.branches().empty(), "unborn branch was listed as an existing branch");

  write(metadata / "packed-refs", "# pack-refs with: peeled fully-peeled sorted\n" +
                                     first_id + " refs/heads/main\n" + first_id + " refs/tags/v1\n^" +
                                     second_id + "\n");
  require(repo.head().object_id == first_id, "packed HEAD branch was not found");
  write(metadata / "refs/heads/main", second_id + "\n");
  write(metadata / "refs/heads/topic/nested", first_id + "\n");
  write(metadata / "refs/heads/staging.lock", "lock data\n");
  require(repo.head().object_id == second_id, "loose reference did not override packed reference");
  require(repo.branches() == std::vector<std::string>{"main", "topic/nested"}, "incorrect branch listing");
  require(repo.resolve_ref("refs/tags/v1") == first_id, "tag lookup returned peeled ID");

  write(metadata / "HEAD", first_id + "\r\n");
  const auto detached = repo.head();
  require(!detached.symbolic_name && detached.object_id == first_id, "incorrect detached HEAD");
  write(metadata / "HEAD", "ref: refs/heads/main\n");
  write(metadata / "refs/heads/main", "ref: refs/heads/cycle\n");
  write(metadata / "refs/heads/cycle", "ref: refs/heads/main\n");
  require_error([&] { repo.head(); }, "symbolic reference cycle accepted");
  write(metadata / "refs/heads/main", "invalid\n");
  require_error([&] { repo.head(); }, "invalid loose reference silently fell back to packed reference");
  require_error([&] { repo.read_ref("refs/heads/../../HEAD"); }, "traversal reference accepted");
  require_error([&] { repo.read_ref("refs/heads/main/"); }, "trailing slash reference accepted");
  require_error([&] { repo.read_ref("refs/heads/main.lock"); }, "lock file reference accepted");

  std::error_code symlink_error;
  fs::create_directory_symlink(root / "a", metadata / "refs/heads/outside", symlink_error);
  if (!symlink_error) {
    write(root / "a" / "outside-id", first_id + "\n");
    require_error([&] { repo.read_ref("refs/heads/outside/outside-id"); }, "symlinked ref path accepted");
  }
  write(metadata / "packed-refs", first_id + " refs/heads/a\n" + second_id + " refs/heads/a\n");
  require_error([&] { repo.branches(); }, "duplicate packed references accepted");
}

void bare_tests(const fs::path &root) {
  fixture(root, true);
  const auto repo = Repository::open(root);
  require(!repo.work_tree() && repo.git_dir() == root, "bare repository incorrectly has a worktree");
  write(root / "config", "[core]\n repositoryformatversion = 1\n bare = true\n"
                         "[extensions]\n objectformat = sha256\n");
  const auto sha256 = Repository::open(root);
  const std::string sha256_id(64, 'A');
  write(root / "refs/heads/main", sha256_id + "\n");
  require(sha256.object_id_hex_size() == 64 && sha256.head().object_id == std::string(64, 'a'),
          "SHA-256 references were not recognized");
  write(root / "config", "[core]\n repositoryformatversion = 2\n");
  require_error([&] { Repository::open(root); }, "unsupported Git repository version accepted");
}

void linked_tests(const fs::path &root) {
  const auto metadata = root / "separate" / "metadata";
  const auto worktree = root / "work tree";
  fixture(metadata, false);
  write(worktree / ".git", "gitdir: ../separate/metadata\n");
  const auto repo = Repository::open(worktree);
  require(repo.work_tree() == worktree && repo.git_dir() == metadata, "gitfile was not honored");

  const auto linked = root / "linked";
  const auto local = metadata / "worktrees" / "linked";
  write(linked / ".git", "gitdir: " + local.generic_u8string() + "\n");
  write(local / "commondir", "../..\n");
  write(local / "HEAD", "ref: refs/heads/second\n");
  write(metadata / "refs/heads/second", first_id + "\n");
  write(local / "refs/bisect/good", second_id + "\n");
  const auto linked_repo = Repository::open(linked);
  require(linked_repo.work_tree() == linked && linked_repo.git_dir() == local &&
              linked_repo.common_dir() == metadata, "linked worktree paths are incorrect");
  require(linked_repo.head().object_id == first_id, "linked worktree lost shared HEAD branch");
  require(linked_repo.resolve_ref("refs/bisect/good") == second_id, "linked worktree lost local reference");
  write(linked / ".git", "gitdir: ../missing\n");
  require_error([&] { Repository::discover(linked); }, "invalid gitfile was ignored");
}

} // namespace

int main(int argc, char **argv) {
  try {
    if (argc == 3 && std::string_view(argv[1]) == "--inspect") {
      const auto repository = Repository::discover(fs::u8path(argv[2]));
      require(repository.has_value(), "repository fixture was not discovered");
      const auto head = repository->head();
      std::cout << (repository->work_tree() ? "worktree" : "bare") << '\n'
                << head.symbolic_name.value_or("-") << '\n'
                << head.object_id.value_or("-") << '\n';
      for (const auto &branch : repository->branches()) std::cout << branch << '\n';
      return 0;
    }
    require(argc == 1, "unrecognized test arguments");
    TemporaryDirectory fixture_dir;
    fs::create_directory(fixture_dir.path / "empty");
    require(!Repository::discover(fixture_dir.path / "empty"), "discovery found a nonexistent repository");
    worktree_tests(fixture_dir.path / "regular");
    bare_tests(fixture_dir.path / "bare.git");
    linked_tests(fixture_dir.path / "external");
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
