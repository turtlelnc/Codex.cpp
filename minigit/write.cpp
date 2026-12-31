#include "write.h"
#ifndef _WIN32
#include "pack.h"
#include "untracked.h"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <sys/stat.h>
#include <unistd.h>
#include <zlib.h>

namespace minigit {
namespace {
namespace fs = std::filesystem;

// Pin each metadata directory so a linked parent cannot redirect a write.
class Directory {
public:
  int fd;
  explicit Directory(const fs::path &root)
      : fd(open(root.c_str(),
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) {
    if (fd < 0)
      throw Error("Cannot open directory");
  }
  Directory(const Directory &base, const std::string &name, bool create = false)
      : fd(-1) {
    if (name.empty() || name == "." || name == ".." ||
        name.find('/') != name.npos)
      throw Error("Invalid directory component");
    if (create && mkdirat(base.fd, name.c_str(), 0777) < 0 && errno != EEXIST)
      throw Error("Cannot create directory");
    fd = openat(base.fd, name.c_str(),
                O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0)
      throw Error("Cannot open metadata directory");
  }
  Directory(const Directory &) = delete;
  ~Directory() { close(fd); }
};

class Lock {
  const Directory &dir;
  std::string target, lock;
  int fd;

public:
  Lock(const Directory &parent, std::string name)
      : dir(parent), target(std::move(name)), lock(target + ".lock"),
        fd(openat(dir.fd, lock.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC,
                  0666)) {
    if (fd < 0)
      throw Error("Cannot acquire " + lock);
  }
  Lock(const Lock &) = delete;
  ~Lock() {
    if (fd >= 0)
      close(fd);
    if (!lock.empty())
      unlinkat(dir.fd, lock.c_str(), 0);
  }
  void publish(std::string_view data, bool replace = true) {
    while (!data.empty()) {
      const auto n = write(fd, data.data(), data.size());
      if (n < 0 && errno == EINTR)
        continue;
      if (n <= 0)
        throw Error("Cannot write " + target);
      data.remove_prefix(n);
    }
    if (fsync(fd) < 0)
      throw Error("Cannot flush " + target);
    const int result = close(fd);
    fd = -1;
    if (result < 0)
      throw Error("Cannot close " + target);
    if (!replace) {
      if (linkat(dir.fd, lock.c_str(), dir.fd, target.c_str(), 0) < 0)
        throw Error("Cannot create " + target);
    } else {
      if (renameat(dir.fd, lock.c_str(), dir.fd, target.c_str()) < 0)
        throw Error("Cannot replace " + target);
      lock.clear();
    }
  }
};

void check_repo(const Repository &repo) {
  if (!repo.work_tree() || repo.git_dir() != *repo.work_tree() / ".git" ||
      repo.common_dir() != repo.git_dir())
    throw Error("Writes require a local .git directory");
  for (auto name : {"MERGE_HEAD", "CHERRY_PICK_HEAD", "REVERT_HEAD",
                    "rebase-apply", "rebase-merge", "sequencer", "commondir"})
    if (fs::exists(fs::symlink_status(repo.git_dir() / name)))
      throw Error("Unsupported repository state");
}
std::string raw_id(const std::string &hex) {
  std::string bytes;
  for (size_t i = 0; i < hex.size(); i += 2) {
    unsigned v = 0;
    auto p = hex.data() + i;
    if (i + 1 >= hex.size() || std::from_chars(p, p + 2, v, 16).ptr != p + 2)
      throw Error("Invalid object ID");
    bytes += static_cast<char>(v);
  }
  return bytes;
}
std::string store(const Repository &repo, const std::string &type,
                  const std::string &data) {
  if (data.size() > object_storage::max_object)
    throw Error("Object too large");
  const auto bytes = type + " " + std::to_string(data.size()) + '\0' + data;
  const auto hash =
      object_storage::digest(bytes, repo.object_id_hex_size() / 2);
  std::string id;
  for (unsigned char c : hash) {
    id += "0123456789abcdef"[c >> 4];
    id += "0123456789abcdef"[c & 15];
  }
  Directory git(repo.git_dir()), objects(git, "objects"),
      folder(objects, id.substr(0, 2), true);
  if (read_object(repo, id))
    return id;
  uLongf n = compressBound(bytes.size());
  std::string compressed(n, '\0');
  if (compress(reinterpret_cast<Bytef *>(compressed.data()), &n,
               reinterpret_cast<const Bytef *>(bytes.data()),
               bytes.size()) != Z_OK)
    throw Error("Cannot compress object");
  compressed.resize(n);
  Lock(folder, id.substr(2)).publish(compressed, false);
  return id;
}

using Files = std::map<std::string, IndexEntry>;
Files files(const Repository &repo) {
  auto index = read_index(repo);
  if (!index.version && repo.head().object_id)
    throw Error("Refusing to replace missing index on an existing branch");
  Files result;
  for (auto &e : index.entries) {
    if (e.stage || e.intent_to_add || e.skip_worktree || e.assume_valid ||
        (e.mode != 0100644 && e.mode != 0100755 && e.mode != 0120000))
      throw Error("Unsupported index entry");
    const auto path = e.path;
    result.emplace(path, std::move(e));
  }
  return result;
}

std::string encode(const Files &entries, size_t hash_size) {
  std::string data = "DIRC";
  auto number = [&](std::uint32_t v, int n = 4) {
    while (n--)
      data += static_cast<char>(v >> (8 * n));
  };
  number(2);
  number(entries.size());
  for (const auto &[path, e] : entries) {
    const auto start = data.size();
    // Zero stat fields force Git to verify worktree contents on refresh.
    data.append(24, '\0');
    number(e.mode);
    data.append(12, '\0');
    data += raw_id(e.object_id);
    number(std::min<size_t>(path.size(), 4095), 2);
    data += path;
    data.append(8 - (data.size() - start) % 8, '\0');
  }
  return data + object_storage::digest(data, hash_size);
}

struct Tree {
  std::map<std::string, Tree> children;
  std::map<std::string, std::string> leaves;
  void insert(std::string_view path, const IndexEntry &entry) {
    Tree *node = this;
    for (size_t depth = 0;; ++depth) {
      const auto slash = path.find('/');
      std::string name(path.substr(0, slash)), lower = name;
      for (auto &c : lower)
        if (c >= 'A' && c <= 'Z')
          c += 'a' - 'A';
      if (depth > 128 || name.empty() || name == "." || name == ".." ||
          lower == ".git" || node->leaves.count(name))
        throw Error("Invalid or conflicting index path");
      if (slash == path.npos) {
        if (node->children.count(name))
          throw Error("File/directory conflict");
        const char *mode = entry.mode == 0120000   ? "120000 "
                           : entry.mode == 0100755 ? "100755 "
                                                   : "100644 ";
        node->leaves.emplace(name,
                             mode + name + '\0' + raw_id(entry.object_id));
        return;
      }
      node = &node->children[name];
      path.remove_prefix(slash + 1);
    }
  }
  std::string save(const Repository &repo) {
    for (auto &[name, child] : children)
      leaves.emplace(name + "/",
                     "40000 " + name + '\0' + raw_id(child.save(repo)));
    std::string data;
    for (const auto &item : leaves)
      data += item.second;
    return store(repo, "tree", data);
  }
};
} // namespace

void initialize(const fs::path &root, std::string_view format) {
  if (format != "sha1" && format != "sha256")
    throw Error("Expected sha1 or sha256");
  Directory base(root);
  if (mkdirat(base.fd, ".git", 0777) < 0)
    throw Error("Cannot create new .git directory");
  Directory git(base, ".git"), objects(git, "objects", true),
      refs(git, "refs", true), heads(refs, "heads", true),
      tags(refs, "tags", true);
  Lock(git, "config")
      .publish(format == "sha1" ? "[core]\nrepositoryformatversion = 0\n"
                                : "[core]\nrepositoryformatversion = "
                                  "1\n[extensions]\nobjectformat = sha256\n",
               false);
  Lock(git, "HEAD").publish("ref: refs/heads/main\n", false);
}

void stage(const Repository &repo, const std::vector<std::string> &paths) {
  check_repo(repo);
  Directory git(repo.git_dir());
  Lock lock(git, "index");
  auto entries = files(repo);
  for (const auto &path : paths) {
    if (path.empty() || path.back() == '/' || path.find('\0') != path.npos)
      throw Error("Invalid stage path");
    auto current = read_worktree_entry(repo, path, 0100644,
                                       object_storage::max_object, true);
    for (auto slash = path.find('/'); slash != path.npos;
         slash = path.find('/', slash + 1)) {
      auto parent = *repo.work_tree() / path.substr(0, slash);
      if (fs::is_symlink(fs::symlink_status(parent)) ||
          fs::exists(fs::symlink_status(parent / ".git")))
        throw Error("Linked or nested repository path");
    }
    if (!current) {
      if (fs::exists(fs::symlink_status(*repo.work_tree() / path)) ||
          !entries.erase(path))
        throw Error("Expected a file or tracked deletion");
      continue;
    }
    if (!entries.count(path) && ignored_file(repo, path))
      throw Error("Ignored file");
    auto &e = entries[path];
    e.path = path;
    e.mode = current->mode;
    e.object_id = store(repo, "blob", current->data);
  }
  Tree check;
  for (auto &item : entries)
    check.insert(item.first, item.second);
  lock.publish(encode(entries, repo.object_id_hex_size() / 2));
}

std::string commit(const Repository &repo, const std::string &message,
                   const std::string &name, const std::string &email) {
  check_repo(repo);
  for (const auto *s : {&name, &email})
    if (s->empty() || s->find_first_of("<>\r\n") != s->npos ||
        s->find('\0') != s->npos)
      throw Error("Invalid commit identity");
  if (message.find_first_not_of(" \r\t\n") == message.npos ||
      message.find('\0') != message.npos)
    throw Error("Missing or invalid message");
  Directory git(repo.git_dir());
  Lock index(git, "index"), head(git, "HEAD");
  const auto before = repo.head();
  if (!before.symbolic_name ||
      before.symbolic_name->compare(0, 11, "refs/heads/") != 0)
    throw Error("Commit requires a local branch");
  auto ref = *before.symbolic_name;
  const auto branch = ref.substr(11);
  if (!before.object_id) {
    for (const auto &other : repo.branches())
      if (other.find(branch + "/") == 0 || branch.find(other + "/") == 0)
        throw Error("Branch name conflicts with another reference");
  }
  Directory refs(git, "refs");
  auto parent = std::make_unique<Directory>(refs, "heads", true);
  size_t start = 0;
  for (;;) {
    const auto slash = branch.find('/', start);
    if (slash == branch.npos)
      break;
    parent = std::make_unique<Directory>(
        *parent, branch.substr(start, slash - start), true);
    start = slash + 1;
  }
  Lock update(*parent, branch.substr(start));
  const auto current = repo.read_ref(ref);
  if ((current && current->kind != Reference::Kind::direct) ||
      repo.head().object_id != before.object_id)
    throw Error("Branch changed or symbolic");
  Tree tree;
  for (const auto &[path, entry] : files(repo)) {
    auto blob = read_object(repo, entry.object_id);
    if (!blob || blob->type != ObjectType::blob)
      throw Error("Missing staged blob");
    tree.insert(path, entry);
  }
  const auto root = tree.save(repo);
  std::string data = "tree " + root + "\n";
  if (before.object_id) {
    auto old = commit_tree(repo, *before.object_id);
    if (!old || *old == root)
      throw Error("Invalid parent or no staged changes");
    data += "parent " + *before.object_id + "\n";
  } else if (tree.leaves.empty())
    throw Error("No staged changes");
  const auto identity = name + " <" + email + "> " +
                        std::to_string(std::time(nullptr)) + " +0000\n";
  data += "author " + identity + "committer " + identity + "\n" + message;
  if (data.back() != '\n')
    data += '\n';
  auto id = store(repo, "commit", data);
  update.publish(id + "\n");
  return id;
}
} // namespace minigit
#endif
