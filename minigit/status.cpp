#include "status.h"

#include "digest.h"
#include "index.h"

#include <cerrno>
#include <memory>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace minigit {
namespace {
namespace fs = std::filesystem;

constexpr std::uint32_t type_mask = 0170000;
constexpr std::uint32_t directory = 0040000;
constexpr std::uint32_t regular = 0100000;
constexpr std::uint32_t symlink = 0120000;
constexpr std::uint32_t gitlink = 0160000;
constexpr std::size_t max_paths = 1'000'000;

std::uint32_t canonical_mode(std::uint32_t mode) {
  if ((mode & type_mask) == regular)
    return mode & 0100 ? 0100755 : 0100644;
  return mode & type_mask;
}

std::vector<std::string> split_path(std::string_view path) {
  if (path.empty() || path.size() > 65536)
    throw Error("Invalid worktree path");
  std::vector<std::string> parts;
  for (;;) {
    const auto split = path.find('/');
    const auto part = path.substr(0, split);
    if (part.empty() || part == "." || part == ".." ||
        part.find('\0') != std::string_view::npos || parts.size() == 256)
      throw Error("Invalid worktree path");
    std::string lower(part);
    for (char &letter : lower)
      if (letter >= 'A' && letter <= 'Z')
        letter = static_cast<char>(letter - 'A' + 'a');
    if (lower == ".git")
      throw Error("Invalid worktree path");
#if defined(_WIN32)
    if (part.find_first_of("\\:") != std::string_view::npos ||
        part.back() == '.' || part.back() == ' ')
      throw Error("Invalid worktree path");
#endif
    parts.emplace_back(part);
    if (split == std::string_view::npos)
      return parts;
    path.remove_prefix(split + 1);
  }
}

std::string blob_id(const WorktreeEntry &entry, std::size_t width) {
  if (entry.mode == gitlink)
    return entry.data;
  const auto header = "blob " + std::to_string(entry.data.size()) + '\0';
  const auto bytes = object_storage::digest(header, width / 2, entry.data);
  constexpr char hex[] = "0123456789abcdef";
  std::string id;
  for (unsigned char byte : bytes) {
    id += hex[byte >> 4];
    id += hex[byte & 15];
  }
  return id;
}

WorktreeEntry submodule(const fs::path &path) {
  std::error_code ec;
  const auto marker = fs::symlink_status(path / ".git", ec);
  if (ec == std::errc::no_such_file_or_directory ||
      marker.type() == fs::file_type::not_found)
    return {gitlink, {}};
  if (ec || fs::is_symlink(marker))
    throw Error("Cannot read submodule metadata");
  const auto repository = Repository::open(path);
  return {gitlink, repository.head().object_id.value_or("")};
}

#if defined(_WIN32)
struct FileHandle {
  HANDLE value;
  explicit FileHandle(HANDLE value) : value(value) {}
  ~FileHandle() {
    if (value != INVALID_HANDLE_VALUE)
      CloseHandle(value);
  }
  FileHandle(const FileHandle &) = delete;
};
#else
struct FileHandle {
  int value;
  explicit FileHandle(int value) : value(value) {}
  ~FileHandle() {
    if (value >= 0)
      close(value);
  }
  FileHandle(const FileHandle &) = delete;
};
bool missing(int error) {
  return error == ENOENT || error == ENOTDIR || error == ELOOP;
}
#endif

} // namespace

std::map<std::string, TreeEntry> head_entries(const Repository &repository) {
  const auto head = repository.head();
  std::map<std::string, TreeEntry> result;
  if (!head.object_id)
    return result;
  const auto tree = commit_tree(repository, *head.object_id);
  if (!tree)
    throw Error("HEAD commit is missing");
  std::size_t remaining = 128 * 1024 * 1024;
  auto walk = [&](auto &&self, const std::string &id, const std::string &prefix,
                  unsigned depth) -> void {
    if (depth == 256)
      throw Error("HEAD tree is too deep");
    const auto object = read_object(repository, id);
    if (!object || object->type != ObjectType::tree)
      throw Error("HEAD references an invalid tree");
    if (object->data.size() > remaining)
      throw Error("HEAD trees exceed size limit");
    remaining -= object->data.size();
    auto entries = parse_tree(object->data, repository.object_id_hex_size());
    for (auto &entry : entries) {
      const auto path = prefix + entry.name;
      if (path.size() > 65536 || path.size() > remaining)
        throw Error("HEAD paths exceed size limit");
      remaining -= path.size();
      if (entry.mode == directory)
        self(self, entry.object_id, path + "/", depth + 1);
      else {
        if (result.size() == max_paths)
          throw Error("HEAD has too many files");
        result.emplace(path, std::move(entry));
      }
    }
  };
  walk(walk, *tree, {}, 0);
  return result;
}

std::optional<WorktreeEntry> read_worktree_entry(const Repository &repository,
                                                 std::string_view name,
                                                 std::uint32_t index_mode,
                                                 std::size_t max_bytes,
                                                 bool reject_hardlinks) {
  if (!repository.work_tree())
    throw Error("Repository has no worktree");
  const auto parts = split_path(name);
  auto path = *repository.work_tree();
#if defined(_WIN32)
  std::vector<std::unique_ptr<FileHandle>> ancestors;
  for (const auto &part : parts) {
    path /= fs::u8path(part);
    const bool last = ancestors.size() + 1 == parts.size();
    auto file = std::make_unique<FileHandle>(CreateFileW(
        path.c_str(), last ? GENERIC_READ : FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr));
    if (file->value == INVALID_HANDLE_VALUE) {
      const auto error = GetLastError();
      if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ||
          error == ERROR_DIRECTORY)
        return std::nullopt;
      throw Error("Cannot open worktree path");
    }
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(file->value, &info) ||
        GetFileType(file->value) != FILE_TYPE_DISK)
      throw Error("Cannot inspect worktree path");
    if (!last) {
      if (!(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
          (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
        return std::nullopt;
      ancestors.push_back(std::move(file));
      continue;
    }
    if (info.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
      std::error_code ec;
      const auto target = fs::read_symlink(path, ec);
      if (ec)
        throw Error("Cannot read worktree symlink");
      auto data = target.generic_u8string();
      if (data.size() > max_bytes)
        throw WorktreeFileLimit("Worktree symlink exceeds size limit");
      return WorktreeEntry{symlink, std::move(data)};
    }
    if (info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
      return index_mode == gitlink
                 ? std::optional<WorktreeEntry>(submodule(path))
                 : std::nullopt;
    if (reject_hardlinks && info.nNumberOfLinks != 1)
      throw Error("Linked worktree file denied");
    if ((static_cast<std::uint64_t>(info.nFileSizeHigh) << 32 |
         info.nFileSizeLow) > max_bytes)
      throw WorktreeFileLimit("Worktree file exceeds size limit");
    WorktreeEntry result{index_mode == symlink
                             ? symlink
                             : (index_mode == 0100755 ? index_mode : 0100644),
                         {}};
    char buffer[8192];
    for (;;) {
      DWORD count = 0;
      if (!ReadFile(file->value, buffer, sizeof buffer, &count, nullptr))
        throw Error("Cannot read worktree file");
      if (!count)
        return result;
      if (count > max_bytes - result.data.size())
        throw WorktreeFileLimit("Worktree file exceeds size limit");
      result.data.append(buffer, count);
    }
  }
  return std::nullopt;
#else
  auto folder = std::make_unique<FileHandle>(
      open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  if (folder->value < 0)
    throw Error("Cannot open worktree root");
  for (std::size_t i = 0; i + 1 < parts.size(); ++i) {
    const int fd = openat(folder->value, parts[i].c_str(),
                          O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
      if (missing(errno))
        return std::nullopt;
      throw Error("Cannot open worktree directory");
    }
    folder = std::make_unique<FileHandle>(fd);
    path /= fs::u8path(parts[i]);
  }
  const auto *leaf = parts.back().c_str();
  struct stat info{};
  if (fstatat(folder->value, leaf, &info, AT_SYMLINK_NOFOLLOW) != 0) {
    if (missing(errno))
      return std::nullopt;
    throw Error("Cannot inspect worktree path");
  }
  if (S_ISLNK(info.st_mode)) {
    std::string target(4096, '\0');
    const auto count =
        readlinkat(folder->value, leaf, target.data(), target.size());
    if (count < 0 || static_cast<std::size_t>(count) == target.size())
      throw Error("Cannot read worktree symlink");
    if (static_cast<std::size_t>(count) > max_bytes)
      throw WorktreeFileLimit("Worktree symlink exceeds size limit");
    target.resize(static_cast<std::size_t>(count));
    return WorktreeEntry{symlink, std::move(target)};
  }
  if (S_ISDIR(info.st_mode))
    return index_mode == gitlink ? std::optional<WorktreeEntry>(submodule(
                                       path / fs::u8path(parts.back())))
                                 : std::nullopt;
  if (!S_ISREG(info.st_mode))
    return std::nullopt;
  FileHandle file(openat(folder->value, leaf,
                         O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK));
  if (file.value < 0) {
    if (missing(errno))
      return std::nullopt;
    throw Error("Cannot open worktree file");
  }
  if (fstat(file.value, &info) != 0 || !S_ISREG(info.st_mode))
    throw Error("Worktree entry changed during read");
  if (reject_hardlinks && info.st_nlink != 1)
    throw Error("Linked worktree file denied");
  if (info.st_size < 0 || static_cast<std::uint64_t>(info.st_size) > max_bytes)
    throw WorktreeFileLimit("Worktree file exceeds size limit");
  WorktreeEntry result{canonical_mode(info.st_mode), {}};
  char buffer[8192];
  for (;;) {
    const auto count = read(file.value, buffer, sizeof buffer);
    if (count < 0 && errno == EINTR)
      continue;
    if (count < 0)
      throw Error("Cannot read worktree file");
    if (!count)
      return result;
    if (static_cast<std::size_t>(count) > max_bytes - result.data.size())
      throw WorktreeFileLimit("Worktree file exceeds size limit");
    result.data.append(buffer, static_cast<std::size_t>(count));
  }
#endif
}

std::vector<StatusEntry>
tracked_status(const Repository &repository, const Index &index,
               const std::function<bool(std::string_view)> &include,
               bool restrict_links) {
  auto head = head_entries(repository);
  std::map<std::string, unsigned> flags;
  for (const auto &entry : index.entries) {
    if (include && !include(entry.path)) {
      head.erase(entry.path);
      continue;
    }
    if (entry.stage) {
      flags[entry.path] = conflicted;
      head.erase(entry.path);
      continue;
    }

    unsigned status = 0;
    const auto mode = canonical_mode(entry.mode);
    const auto previous = head.find(entry.path);
    if (previous == head.end()) {
      if (!entry.intent_to_add)
        status |= index_new;
    } else {
      const auto old_mode = canonical_mode(previous->second.mode);
      if ((old_mode & type_mask) != (mode & type_mask))
        status |= index_typechange;
      else if (old_mode != mode ||
               previous->second.object_id != entry.object_id)
        status |= index_modified;
      head.erase(previous);
    }
    if (!entry.skip_worktree && !entry.assume_valid) {
      if (restrict_links && mode == gitlink)
        throw Error("Submodule metadata denied in restricted status");
      const auto current = read_worktree_entry(
          repository, entry.path, mode, 64 * 1024 * 1024, restrict_links);
      if (entry.intent_to_add) {
        if (current)
          status |= wt_new;
      } else if (!current)
        status |= wt_deleted;
      else if ((current->mode & type_mask) != (mode & type_mask))
        status |= wt_typechange;
      else if (current->mode != mode ||
               ((mode != gitlink || !current->data.empty()) &&
                blob_id(*current, repository.object_id_hex_size()) !=
                    entry.object_id))
        status |= wt_modified;
    }
    if (status)
      flags.emplace(entry.path, status);
  }
  for (const auto &entry : head)
    if (!include || include(entry.first))
      flags.emplace(entry.first, index_deleted);
  std::vector<StatusEntry> result;
  result.reserve(flags.size());
  for (const auto &entry : flags)
    result.push_back({entry.first, entry.second});
  return result;
}
} // namespace minigit
