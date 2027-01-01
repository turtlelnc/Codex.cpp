#ifndef MINIGIT_REPOSITORY_H
#define MINIGIT_REPOSITORY_H

#include <filesystem>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace minigit {

class Error : public std::runtime_error {
public:
  using std::runtime_error::runtime_error;
};

// Direct references store an object ID. Symbolic references store another reference's name.
struct Reference {
  enum class Kind { direct, symbolic };
  Kind kind;
  std::string value;
};

struct Head {
  std::optional<std::string> symbolic_name;
  std::optional<std::string> object_id;
};

class Repository {
public:
  // Open the specified worktree root or Git directory. Discover also checks parents.
  static Repository hosted(const std::filesystem::path &directory, const std::filesystem::path &workspace);
  bool is_hosted() const noexcept { return hosted_; }
  static Repository open(const std::filesystem::path &directory);
  static std::optional<Repository> discover(const std::filesystem::path &directory);

  const std::optional<std::filesystem::path> &work_tree() const noexcept { return work_tree_; }
  const std::filesystem::path &git_dir() const noexcept { return git_dir_; }
  const std::filesystem::path &common_dir() const noexcept { return common_dir_; }
  std::size_t object_id_hex_size() const noexcept { return object_id_hex_size_; }

  std::optional<Reference> read_ref(std::string_view name) const;
  std::optional<std::string> resolve_ref(std::string_view name) const;
  Head head() const;
  std::vector<std::string> branches() const;
  std::map<std::string, std::string> branch_tips() const;

private:
  Repository() = default;
  bool hosted_ = false;
  static std::optional<Repository> probe(const std::filesystem::path &directory);
  std::map<std::string, Reference> branch_refs() const;

  std::optional<std::filesystem::path> work_tree_;
  std::filesystem::path git_dir_;
  std::filesystem::path common_dir_;
  std::size_t object_id_hex_size_ = 40;
};

} // namespace minigit

#endif
