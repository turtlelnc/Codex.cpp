#include "repository.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <system_error>

namespace fs = std::filesystem;

namespace minigit {
namespace {

[[noreturn]] void invalid(const fs::path &path, const char *reason) {
  throw Error(std::string(reason) + ": " + path.u8string());
}

fs::file_status entry_status(const fs::path &path) {
  std::error_code error;
  auto entry = fs::symlink_status(path, error);
  if (error && error != std::errc::no_such_file_or_directory)
    throw Error("Cannot inspect Git path: " + path.u8string() + ": " + error.message());
  return entry;
}

std::optional<std::string> read_file(const fs::path &path, std::size_t limit) {
  const auto entry = entry_status(path);
  if (!fs::exists(entry)) return std::nullopt;
  if (!fs::is_regular_file(entry)) invalid(path, "Expected a regular Git metadata file");
  std::ifstream stream(path, std::ios::binary);
  if (!stream) invalid(path, "Cannot open Git metadata");
  std::string content;
  char buffer[4096];
  while (stream.read(buffer, sizeof buffer) || stream.gcount() != 0) {
    content.append(buffer, static_cast<std::size_t>(stream.gcount()));
    if (content.size() > limit) invalid(path, "Git metadata exceeds its size limit");
  }
  if (stream.bad() || !stream.eof()) invalid(path, "Cannot read Git metadata");
  if (content.find('\0') != std::string::npos) invalid(path, "Git metadata contains a NUL byte");
  return content;
}

std::string_view trim(std::string_view value) {
  constexpr std::string_view whitespace = " \t\r\n";
  const auto first = value.find_first_not_of(whitespace);
  if (first == value.npos) return {};
  return value.substr(first, value.find_last_not_of(whitespace) - first + 1);
}

std::string_view line_value(std::string_view value, const fs::path &path) {
  value = trim(value);
  if (value.empty() || value.find_first_of("\r\n") != value.npos)
    invalid(path, "Expected one line of Git metadata");
  return value;
}

std::string_view path_line(std::string_view value, const fs::path &path) {
  while (!value.empty() && (value.back() == '\r' || value.back() == '\n')) value.remove_suffix(1);
  if (value.empty() || value.find_first_of("\r\n") != value.npos)
    invalid(path, "Expected one Git metadata path");
  return value;
}

std::string lowercase(std::string_view value) {
  std::string result(value);
  for (char &character : result)
    character = static_cast<char>(std::tolower(static_cast<unsigned char>(character)));
  return result;
}

fs::path existing_directory(const fs::path &path) {
  std::error_code error;
  const auto canonical = fs::canonical(path, error);
  if (error || !fs::is_directory(canonical, error) || error)
    invalid(path, "Expected an accessible Git directory");
  return canonical;
}

fs::path metadata_path(const fs::path &base, std::string_view value) {
  return existing_directory(base / fs::u8path(value.begin(), value.end()));
}

bool valid_ref(std::string_view name) {
  if (name == "HEAD") return true;
  if (name.compare(0, 5, "refs/") != 0 || name.size() <= 5 || name.back() == '.' ||
      name.find("..") != name.npos || name.find("@{") != name.npos ||
      name.find_first_of("~^:?*[\\") != name.npos)
    return false;
  for (const unsigned char character : name)
    if (character <= ' ' || character == 127) return false;
  while (!name.empty()) {
    const auto slash = name.find('/');
    const auto component = name.substr(0, slash);
    if (component.empty() || component.front() == '.' ||
        (component.size() >= 5 && component.substr(component.size() - 5) == ".lock"))
      return false;
    if (slash == name.npos) return true;
    name.remove_prefix(slash + 1);
  }
  return false;
}

bool worktree_ref(std::string_view name) {
  return name == "HEAD" || name.compare(0, 12, "refs/bisect/") == 0 ||
         name.compare(0, 14, "refs/worktree/") == 0 || name.compare(0, 15, "refs/rewritten/") == 0;
}

std::string object_id(std::string_view value, std::size_t length, const fs::path &path) {
  constexpr std::string_view hex = "0123456789abcdefABCDEF";
  if (value.size() != length || value.find_first_not_of(hex) != value.npos)
    invalid(path, "Invalid Git object ID");
  return lowercase(value);
}

// Reject symlinked directories while walking loose references.
fs::path ref_path(const fs::path &base, std::string_view name) {
  fs::path path = base;
  const fs::path relative = fs::u8path(name.begin(), name.end());
  for (auto component = relative.begin(); component != relative.end(); ++component) {
    path /= *component;
    const auto entry = entry_status(path);
    if (!fs::exists(entry)) break;
    if (std::next(component) != relative.end() && !fs::is_directory(entry))
      invalid(path, "Expected a Git reference directory");
  }
  return base / relative;
}

using PackedRefs = std::map<std::string, std::string, std::less<>>;

PackedRefs packed_refs(const fs::path &common_dir, std::size_t length) {
  const auto path = common_dir / "packed-refs";
  const auto content = read_file(path, 64 * 1024 * 1024);
  if (!content) return {};
  PackedRefs result;
  std::istringstream stream(*content);
  std::string line;
  bool peelable = false;
  while (std::getline(stream, line)) {
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty() || line.front() == '#') {
      peelable = false;
      continue;
    }
    if (line.front() == '^') {
      if (!peelable) invalid(path, "Unexpected peeled Git reference");
      object_id(std::string_view(line).substr(1), length, path);
      peelable = false;
      continue;
    }
    const auto separator = line.find(' ');
    if (separator == line.npos) invalid(path, "Invalid packed Git reference");
    const auto name = std::string_view(line).substr(separator + 1);
    if (!valid_ref(name) || worktree_ref(name)) invalid(path, "Invalid packed Git reference name");
    auto value = object_id(std::string_view(line).substr(0, separator), length, path);
    if (!result.emplace(std::string(name), std::move(value)).second)
      invalid(path, "Duplicate packed Git reference");
    peelable = true;
  }
  return result;
}

struct RepositoryConfig {
  unsigned version = 0;
  std::size_t object_id_hex_size = 40;
  std::optional<bool> bare;
};

RepositoryConfig read_config(const fs::path &path) {
  RepositoryConfig result;
  const auto content = read_file(path, 1024 * 1024);
  if (!content) return result;
  std::istringstream stream(*content);
  std::string line;
  std::string section;
  bool object_format_specified = false;
  while (std::getline(stream, line)) {
    auto field = trim(line);
    if (field.empty() || field.front() == '#' || field.front() == ';') continue;
    if (field.front() == '[') {
      const auto end = field.find(']');
      section = end == field.npos ? std::string() : lowercase(trim(field.substr(1, end - 1)));
      continue;
    }
    const auto equals = field.find('=');
    const auto name = lowercase(trim(field.substr(0, equals)));
    auto value = equals == field.npos ? std::string_view{} : trim(field.substr(equals + 1));
    value = trim(value.substr(0, value.find_first_of("#;")));
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
      value.remove_prefix(1);
      value.remove_suffix(1);
    }
    const auto normalized = lowercase(value);
    if (section == "core" && name == "repositoryformatversion") {
      if (normalized != "0" && normalized != "1") invalid(path, "Unsupported Git repository version");
      result.version = static_cast<unsigned>(normalized.front() - '0');
    }
    if (section == "core" && name == "bare") {
      if (equals == field.npos || normalized == "true" || normalized == "yes" ||
          normalized == "on" || normalized == "1")
        result.bare = true;
      else if (normalized.empty() || normalized == "false" || normalized == "no" ||
               normalized == "off" || normalized == "0")
        result.bare = false;
      else
        invalid(path, "Invalid core.bare setting");
    }
    if (section == "extensions" && name == "objectformat") {
      if (normalized == "sha1") result.object_id_hex_size = 40;
      else if (normalized == "sha256") result.object_id_hex_size = 64;
      else invalid(path, "Unsupported Git object format");
      object_format_specified = true;
    }
    if (section == "extensions" && name == "refstorage" && normalized != "files")
      invalid(path, "Unsupported Git reference storage");
    if (section == "extensions" && name != "objectformat" && name != "refstorage" &&
        name != "worktreeconfig" && name != "noop" && name != "preciousobjects" &&
        name != "partialclone" && name != "compatobjectformat")
      invalid(path, "Unsupported Git repository extension");
  }
  if (object_format_specified && result.version == 0)
    invalid(path, "Git object format requires repository version 1");
  return result;
}

} // namespace

std::optional<Repository> Repository::probe(const fs::path &directory) {
  Repository repository;
  const auto dot_git = directory / ".git";
  const auto dot_git_status = entry_status(dot_git);
  if (fs::exists(dot_git_status)) {
    repository.work_tree_ = directory;
    if (fs::is_directory(dot_git_status)) {
      if (!fs::exists(entry_status(dot_git / "HEAD")) && !fs::exists(entry_status(dot_git / "objects")) &&
          !fs::exists(entry_status(dot_git / "commondir"))) return std::nullopt;
      repository.git_dir_ = dot_git;
    } else {
      const auto link = read_file(dot_git, 65536);
      constexpr std::string_view prefix = "gitdir: ";
      if (!link || link->compare(0, prefix.size(), prefix) != 0)
        invalid(dot_git, "Invalid Git directory link");
      repository.git_dir_ = metadata_path(directory, path_line(std::string_view(*link).substr(prefix.size()), dot_git));
    }
  } else {
    if (!fs::exists(entry_status(directory / "HEAD")) ||
        (!fs::exists(entry_status(directory / "objects")) && !fs::exists(entry_status(directory / "commondir"))))
      return std::nullopt;
    repository.git_dir_ = directory;
  }
  const auto common_link = repository.git_dir_ / "commondir";
  const auto common = read_file(common_link, 65536);
  repository.common_dir_ = common ? metadata_path(repository.git_dir_, path_line(*common, common_link))
                                  : repository.git_dir_;
  for (const auto *subdir : {"objects", "refs"}) {
    const auto path = repository.common_dir_ / subdir;
    if (!fs::is_directory(entry_status(path))) invalid(path, "Missing Git metadata directory");
  }
  const auto config = read_config(repository.common_dir_ / "config");
  repository.object_id_hex_size_ = config.object_id_hex_size;
  if (config.bare == true) repository.work_tree_.reset();
  if (!repository.work_tree_ && config.bare == false && directory.filename() == ".git")
    repository.work_tree_ = directory.parent_path();
  if (!repository.read_ref("HEAD")) invalid(repository.git_dir_ / "HEAD", "Missing Git HEAD");
  return repository;
}

Repository Repository::hosted(const fs::path &directory, const fs::path &workspace) {
  auto repo = open(directory);
  if (repo.git_dir() != existing_directory(directory) || repo.common_dir() != repo.git_dir())
    throw Error("Hosted repository must have private metadata");
  repo.work_tree_ = existing_directory(workspace);
  repo.hosted_ = true;
  return repo;
}

Repository Repository::open(const fs::path &directory) {
  auto repository = probe(existing_directory(directory));
  if (!repository) invalid(directory, "Git repository not found");
  return std::move(*repository);
}

std::optional<Repository> Repository::discover(const fs::path &directory) {
  auto candidate = existing_directory(directory);
  for (;;) {
    if (auto repository = probe(candidate)) return repository;
    auto parent = candidate.parent_path();
    if (parent == candidate) return std::nullopt;
    candidate = std::move(parent);
  }
}

std::optional<Reference> Repository::read_ref(std::string_view name) const {
  if (!valid_ref(name)) throw Error("Invalid Git reference name: " + std::string(name));
  const bool local = worktree_ref(name);
  const auto path = ref_path(local ? git_dir_ : common_dir_, name);
  const auto content = read_file(path, 65536);
  if (content) {
    auto value = line_value(*content, path);
    if (value.compare(0, 5, "ref: ") == 0) {
      value.remove_prefix(5);
      if (!valid_ref(value)) invalid(path, "Invalid symbolic Git reference target");
      return Reference{Reference::Kind::symbolic, std::string(value)};
    }
    return Reference{Reference::Kind::direct, object_id(value, object_id_hex_size_, path)};
  }
  if (local) return std::nullopt;
  const auto packed = packed_refs(common_dir_, object_id_hex_size_);
  const auto found = packed.find(name);
  if (found == packed.end()) return std::nullopt;
  return Reference{Reference::Kind::direct, found->second};
}

std::optional<std::string> Repository::resolve_ref(std::string_view name) const {
  std::string current(name);
  std::set<std::string> seen;
  while (seen.insert(current).second) {
    const auto reference = read_ref(current);
    if (!reference) return std::nullopt;
    if (reference->kind == Reference::Kind::direct) return reference->value;
    current = reference->value;
  }
  throw Error("Cyclic symbolic Git reference: " + current);
}

Head Repository::head() const {
  const auto reference = read_ref("HEAD");
  if (!reference) invalid(git_dir_ / "HEAD", "Missing Git HEAD");
  if (reference->kind == Reference::Kind::direct) return {std::nullopt, reference->value};
  return {reference->value, resolve_ref(reference->value)};
}

std::map<std::string, Reference> Repository::branch_refs() const {
  constexpr std::string_view prefix = "refs/heads/";
  std::map<std::string, Reference> refs;
  for (const auto &entry : packed_refs(common_dir_, object_id_hex_size_)) {
    if (entry.first.compare(0, prefix.size(), prefix) == 0)
      refs.emplace(entry.first.substr(prefix.size()), Reference{Reference::Kind::direct, entry.second});
  }
  const auto path = ref_path(common_dir_, "refs/heads");
  const auto entry = entry_status(path);
  if (!fs::exists(entry)) return refs;
  if (!fs::is_directory(entry)) invalid(path, "Expected a Git branches directory");
  for (const auto &file : fs::recursive_directory_iterator(path)) {
    const auto name = file.path().lexically_relative(common_dir_).generic_u8string();
    if (!valid_ref(name)) continue;
    if (fs::is_directory(file.symlink_status())) continue;
    if (auto ref = read_ref(name))
      refs.insert_or_assign(name.substr(prefix.size()), std::move(*ref));
  }
  return refs;
}

std::vector<std::string> Repository::branches() const {
  std::vector<std::string> names;
  for (const auto &branch : branch_refs()) names.push_back(branch.first);
  return names;
}

std::map<std::string, std::string> Repository::branch_tips() const {
  std::map<std::string, std::string> tips;
  for (const auto &[name, ref] : branch_refs()) {
    if (ref.kind == Reference::Kind::direct) {
      tips.emplace(name, ref.value);
      continue;
    }
    auto resolved = resolve_ref(ref.value);
    if (!resolved) throw Error("Unresolved symbolic Git branch: " + name);
    tips.emplace(name, std::move(*resolved));
  }
  return tips;
}

} // namespace minigit
