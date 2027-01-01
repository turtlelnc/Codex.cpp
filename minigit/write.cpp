#include "write.h"
#include "metadata_io.h"
#include "pack.h"
#include "shallow.h"
#include "untracked.h"
#include <algorithm>
#include <charconv>
#include <ctime>
#include <memory>
#include <set>

#include <zlib.h>

namespace minigit {
namespace {
namespace fs = std::filesystem;

using metadata_io::Directory;
using metadata_io::Lock;

void check_repo(const Repository &repo) {
  if (!repo.work_tree() || (!repo.is_hosted() && repo.git_dir() != *repo.work_tree() / ".git") ||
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
Files files(const Repository &repo, bool allow_missing = false) {
  auto index = read_index(repo);
  if (!index.version && repo.head().object_id && !allow_missing &&
      (!repo.is_hosted() || !head_entries(repo).empty()))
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
#ifdef _WIN32
  if (!CreateDirectoryW((base.path / ".git").c_str(), nullptr))
#else
  if (mkdirat(base.fd, ".git", 0777) < 0)
#endif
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
    const auto prior = entries.find(path);
    auto current = read_worktree_entry(repo, path, prior == entries.end() ? 0100644 : prior->second.mode,
                                       object_storage::max_object, true);
    for (auto slash = path.find('/'); slash != path.npos;
         slash = path.find('/', slash + 1)) {
      auto parent = *repo.work_tree() / fs::u8path(path.substr(0, slash));
      if (fs::is_symlink(fs::symlink_status(parent)) ||
          fs::exists(fs::symlink_status(parent / ".git")))
        throw Error("Linked or nested repository path");
    }
    if (!current) {
      if (fs::exists(fs::symlink_status(*repo.work_tree() / fs::u8path(path))) ||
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
  } else if (tree.leaves.empty() && !repo.is_hosted())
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
namespace {

std::string branch_ref(const std::string &short_name) {
  if (short_name.empty() || short_name.front() == '-' || short_name == "HEAD" ||
      short_name == "@" || short_name.size() > 1024)
    throw Error("Invalid branch name");
  return "refs/heads/" + short_name;
}

struct ReferenceLock {
  std::unique_ptr<Directory> folder;
  std::unique_ptr<Lock> lock;
  ReferenceLock(const Directory &git, const std::string &ref, bool create = false) {
    folder = std::make_unique<Directory>(git, "refs", create);
    std::size_t start = 5;
    for (auto slash = ref.find('/', start); slash != ref.npos; slash = ref.find('/', start)) {
      folder = std::make_unique<Directory>(*folder, ref.substr(start, slash - start), create);
      start = slash + 1;
    }
    lock = std::make_unique<Lock>(*folder, ref.substr(start));
  }
};

Files target_files(const Repository &repo, const std::string &commit_id, bool initial = false) {
  auto root = commit_tree(repo, commit_id);
  if (!root)
    throw Error("Missing target commit");
  Files result;
  std::size_t budget = 128 * 1024 * 1024;
  auto walk = [&](auto &&self, const std::string &id, const std::string &prefix, unsigned depth) -> void {
    if (depth == 128)
      throw Error("Target tree too deep");
    auto tree = read_tree(repo, id);
    if (!tree)
      throw Error("Missing target tree");
    for (const auto &entry : *tree) {
      auto name = entry.name;
      for (auto &c : name)
        if (c >= 'A' && c <= 'Z')
          c += 'a' - 'A';
      const auto path = prefix + entry.name;
      if (name == ".git" || (repo.is_hosted() && (name == ".codex_cpp" || name == ".codex-cpp")) || path.size() > 4096 || result.size() == 100000 || path.size() > budget)
        throw Error("Unsafe target tree path");
      budget -= path.size();
      if (entry.mode == 0040000)
        self(self, entry.object_id, path + "/", depth + 1);
      else {
        bool allowed = entry.mode == 0100644 || entry.mode == 0100755 ||
                       (initial && entry.mode == 0160000);
#ifndef _WIN32
        allowed = allowed || (initial && entry.mode == 0120000);
#endif
        if (!allowed)
          throw Error("Target contains a linked or unsupported file");
        IndexEntry value{};
        value.path = path;
        value.mode = entry.mode;
        value.object_id = entry.object_id;
        result.emplace(path, std::move(value));
      }
    }
  };
  walk(walk, *root, {}, 0);
#ifndef _WIN32
  // Resolve against the target tree, never against the host filesystem.
  // Only leading parent steps are safe: "link/../x" can follow another link.
  for (const auto &[path, entry] : result) {
    if (entry.mode != 0120000)
      continue;
    const auto object = read_object(repo, entry.object_id);
    if (!object || object->type != ObjectType::blob || object->data.empty() ||
        object->data.size() > 4095 || object->data.find('\0') != std::string::npos)
      throw Error("Invalid symbolic link target");
    std::string_view target(object->data);
    auto parent = fs::path(path).parent_path();
    while (target.substr(0, 3) == "../") {
      if (parent.empty())
        throw Error("Symbolic link escapes checkout");
      parent = parent.parent_path();
      target.remove_prefix(3);
    }
    if (target.empty() || target.front() == '/' || target.find('\\') != target.npos)
      throw Error("Expected relative symbolic link");
    fs::path destination(target);
    for (const auto &part : destination)
      if (part == "..")
        throw Error("Ambiguous symbolic link traversal");
    const auto found = result.find((parent / destination).lexically_normal().generic_string());
    if (found == result.end() || (found->second.mode != 0100644 && found->second.mode != 0100755))
      throw Error("Symbolic link must point directly to a tracked regular file");
  }
#endif
  return result;
}

// Stage replacements and hold removed files on the same filesystem, so
// rolling back the worktree requires neither rereading objects nor writing data.
#ifndef _WIN32
class WorktreeUpdate {
  struct Change {
    std::unique_ptr<Directory> folder;
    std::string name, backup, staged;
    bool removed = false, installed = false;
  };
  const Directory &git;
  Directory work;
  std::string index_backup;
  std::string scratch_name;
  std::unique_ptr<Directory> scratch;
  std::vector<Change> changes;
  std::vector<std::pair<std::unique_ptr<Directory>, std::string>> created;
  bool saved_index = false, installed_index = false, committed = false;

public:
  WorktreeUpdate(const Directory &git_folder, const Repository &repo)
      : git(git_folder), work(repo.is_hosted() ? *repo.work_tree() : repo.git_dir()) {
    std::string templ = ".minigit-checkout-" + std::to_string(getpid());
    for (unsigned i = 0; i < 100; ++i) {
      auto name = templ + "-" + std::to_string(i);
      if (mkdirat(work.fd, name.c_str(), 0700) == 0) {
        scratch_name = std::move(name);
        index_backup = scratch_name + ".index";
        try {
          scratch = std::make_unique<Directory>(work, scratch_name);
        } catch (...) {
          unlinkat(work.fd, scratch_name.c_str(), AT_REMOVEDIR);
          throw;
        }
        return;
      }
      if (errno != EEXIST)
        break;
    }
    throw Error("Cannot stage worktree update");
  }

  ~WorktreeUpdate() {
    bool restored = true;
    if (!committed) {
      if (installed_index) {
        const int rc = saved_index ? renameat(git.fd, index_backup.c_str(), git.fd, "index")
                                   : unlinkat(git.fd, "index", 0);
        restored = rc == 0;
      }
      for (auto it = changes.rbegin(); it != changes.rend(); ++it) {
        if (it->installed && unlinkat(it->folder->fd, it->name.c_str(), 0) != 0)
          restored = false;
        if (it->removed && renameat(scratch->fd, it->backup.c_str(), it->folder->fd, it->name.c_str()) != 0)
          restored = false;
      }
      for (auto it = created.rbegin(); it != created.rend(); ++it)
        unlinkat(it->first->fd, it->second.c_str(), AT_REMOVEDIR);
    }
    if (restored) {
      for (const auto &change : changes) {
        unlinkat(scratch->fd, change.backup.c_str(), 0);
        unlinkat(scratch->fd, change.staged.c_str(), 0);
      }
      if (saved_index) unlinkat(git.fd, index_backup.c_str(), 0);
      unlinkat(work.fd, scratch_name.c_str(), AT_REMOVEDIR);
    }
  }

  void stage(const Repository &repo, const std::string &path, const IndexEntry *old, const IndexEntry *next) {
    auto folder = std::make_unique<Directory>(*repo.work_tree());
    std::size_t start = 0;
    for (auto slash = path.find('/', start); slash != path.npos; slash = path.find('/', start)) {
      const auto part = path.substr(start, slash - start);
      struct stat st{};
      if (fstatat(folder->fd, part.c_str(), &st, AT_SYMLINK_NOFOLLOW) < 0) {
        if (errno != ENOENT || old)
          throw Error("Cannot access worktree directory");
        created.emplace_back(std::move(folder), part);
        if (mkdirat(created.back().first->fd, part.c_str(), 0777) < 0) {
          created.pop_back();
          throw Error("Cannot create worktree directory");
        }
        folder = std::make_unique<Directory>(*created.back().first, part);
      } else {
        if (!S_ISDIR(st.st_mode))
          throw Error("Worktree path would overwrite a file or link");
        folder = std::make_unique<Directory>(*folder, part);
      }
      if (fstatat(folder->fd, ".git", &st, AT_SYMLINK_NOFOLLOW) == 0 || errno != ENOENT)
        throw Error("Worktree path enters a nested repository");
      start = slash + 1;
    }
    const auto leaf = path.substr(start);
    struct stat st{};
    if (fstatat(folder->fd, leaf.c_str(), &st, AT_SYMLINK_NOFOLLOW) == 0) {
      if (!old || !S_ISREG(st.st_mode) || st.st_nlink != 1)
        throw Error("Worktree path would overwrite an untracked or linked file");
    } else if (old || errno != ENOENT) {
      throw Error("Worktree path changed");
    }
    if (next && next->mode == 0160000) {
      created.emplace_back(std::move(folder), leaf);
      if (mkdirat(created.back().first->fd, leaf.c_str(), 0755) != 0) {
        created.pop_back();
        throw Error("Cannot create empty submodule directory");
      }
      return;
    }
    const auto key = std::to_string(changes.size());
    changes.push_back({std::move(folder), leaf, old ? key + ".old" : "", next ? key + ".new" : ""});
    if (next) {
      auto object = read_object(repo, next->object_id);
      if (!object || object->type != ObjectType::blob)
        throw Error("Missing target blob");
      if (next->mode == 0120000) {
        if (symlinkat(object->data.c_str(), scratch->fd, changes.back().staged.c_str()) != 0)
          throw Error("Cannot stage symbolic link");
        return;
      }
      Lock(*scratch, changes.back().staged).publish(object->data, false);
      if (fchmodat(scratch->fd, changes.back().staged.c_str(), next->mode == 0100755 ? 0755 : 0644, 0) < 0)
        throw Error("Cannot set worktree file mode");
    }
  }

  void apply(Lock &index) {
    struct stat st{};
    if (fstatat(git.fd, "index", &st, AT_SYMLINK_NOFOLLOW) == 0) {
      if (!S_ISREG(st.st_mode) || st.st_nlink != 1 ||
          linkat(git.fd, "index", git.fd, index_backup.c_str(), 0) < 0)
        throw Error("Cannot back up index");
      saved_index = true;
    } else if (errno != ENOENT) {
      throw Error("Cannot inspect index");
    }
    for (auto &change : changes) {
      if (!change.backup.empty()) {
        if (renameat(change.folder->fd, change.name.c_str(), scratch->fd, change.backup.c_str()) < 0)
          throw Error("Cannot back up worktree file");
        change.removed = true;
      }
      if (!change.staged.empty()) {
        if (linkat(scratch->fd, change.staged.c_str(), change.folder->fd, change.name.c_str(), 0) < 0)
          throw Error("Cannot install worktree file");
        change.installed = true;
      }
    }
    index.install();
    installed_index = true;
  }

  void finish() { committed = true; }
};

#else
#include "windows_worktree.inc"
#endif

void switch_tree(const Repository &repo, const Directory &git, Lock &index, Lock &ref,
                 const std::string &target, const std::string &ref_value, bool hard = false) {
  auto before = files(repo, hard && repo.is_hosted());
  if (!hard && !tracked_status(repo, read_index(repo), {}, true).empty())
    throw Error("Worktree and index must be clean");
  std::set<std::string> missing;
  for (const auto &[path, entry] : before) {
    const auto current = read_worktree_entry(repo, path, entry.mode, object_storage::max_object, true);
    if (entry.mode == 0120000 || (current && current->mode == 0120000) || (!hard && !current))
      throw Error("Worktree contains linked or missing tracked paths");
    if (!current)
      missing.insert(path);
  }
  // An initial checkout may create empty submodule directories. Never
  // replace existing module worktrees or resolve URLs from .gitmodules.
  const bool initial = hard && before.empty() && !repo.is_hosted() && !repo.head().object_id;
  auto after = target_files(repo, target, initial);
  index.prepare(encode(after, repo.object_id_hex_size() / 2));
  ref.prepare(ref_value);
  WorktreeUpdate update(git, repo);
  for (const auto &[path, entry] : before) {
    const auto next = after.find(path);
    const bool exists = !missing.count(path);
    if ((hard || next == after.end() || next->second.mode != entry.mode ||
         next->second.object_id != entry.object_id) && (exists || next != after.end()))
      update.stage(repo, path, exists ? &entry : nullptr, next == after.end() ? nullptr : &next->second);
  }
  for (const auto &[path, entry] : after)
    if (!before.count(path))
      update.stage(repo, path, nullptr, &entry);
  update.apply(index);
  ref.install();
  update.finish();
}

bool ancestor(const Repository &repo, const std::string &wanted, const std::string &tip,
              const std::set<std::string> &boundary) {
  std::set<std::string> visited;
  std::vector<std::string> pending{tip};
  std::size_t bytes = 128 * 1024 * 1024;
  while (!pending.empty()) {
    auto id = std::move(pending.back());
    pending.pop_back();
    if (id == wanted)
      return true;
    if (!visited.insert(id).second)
      continue;
    if (visited.size() > 100000)
      throw Error("Merge ancestry exceeds walk limit");
    auto object = read_object(repo, id);
    if (!object || object->type != ObjectType::commit || object->data.size() > bytes)
      throw Error("Invalid or oversized merge ancestry");
    bytes -= object->data.size();
    if (boundary.count(id))
      continue;
    std::string_view headers(object->data);
    const auto first = headers.find('\n');
    if (first == headers.npos)
      throw Error("Invalid commit header");
    headers.remove_prefix(first + 1);
    while (headers.substr(0, 7) == "parent ") {
      const auto end = headers.find('\n');
      if (end != 7 + repo.object_id_hex_size() || pending.size() >= 100000)
        throw Error("Invalid or oversized parent list");
      pending.emplace_back(headers.substr(7, end - 7));
      headers.remove_prefix(end + 1);
    }
  }
  return false;
}

} // namespace

void create_branch(const Repository &repo, const std::string &branch) {
  check_repo(repo);
  const auto ref = branch_ref(branch);
  Directory git(repo.git_dir());
  Lock head(git, "HEAD");
  if (repo.read_ref(ref))
    throw Error("Branch already exists");
  const auto current = repo.head();
  if (!current.object_id || !commit_tree(repo, *current.object_id))
    throw Error("Branch creation requires a commit");
  for (const auto &other : repo.branches())
    if (other.find(branch + "/") == 0 || branch.find(other + "/") == 0)
      throw Error("Branch name conflicts with another reference");
  ReferenceLock update(git, ref, true);
  if (repo.read_ref(ref))
    throw Error("Branch already exists");
  update.lock->publish(*current.object_id + "\n", false);
}

void checkout(const Repository &repo, const std::string &branch) {
  check_repo(repo);
  const auto ref = branch_ref(branch);
  Directory git(repo.git_dir());
  Lock index(git, "index"), head(git, "HEAD");
  auto target = repo.read_ref(ref);
  if (!target || target->kind != Reference::Kind::direct)
    throw Error("Expected a local branch");
  switch_tree(repo, git, index, head, target->value, "ref: " + ref + "\n");
}

void fast_forward(const Repository &repo, const std::string &target) {
  check_repo(repo);
  Directory git(repo.git_dir());
  Lock index(git, "index"), head(git, "HEAD");
  const auto current = repo.head();
  if (!current.symbolic_name || current.symbolic_name->compare(0, 11, "refs/heads/") != 0 ||
      !current.object_id)
    throw Error("Merge requires a local branch with a commit");
  auto branch = repo.read_ref(*current.symbolic_name);
  if (!branch || branch->kind != Reference::Kind::direct)
    throw Error("Merge requires a direct local branch");
  ReferenceLock update(git, *current.symbolic_name, true);
  if (repo.head().object_id != current.object_id)
    throw Error("Branch changed");
  std::string id = target;
  if (id.size() != repo.object_id_hex_size() || id.find_first_not_of("0123456789abcdef") != id.npos) {
    auto reference = repo.read_ref(branch_ref(target));
    if (!reference || reference->kind != Reference::Kind::direct)
      throw Error("Expected a local branch or commit ID");
    id = reference->value;
  }
  const auto boundary = read_shallow(repo);
  if (ancestor(repo, id, *current.object_id, boundary))
    return;
  if (!ancestor(repo, *current.object_id, id, boundary))
    throw Error("Merge is not a fast-forward");
  switch_tree(repo, git, index, *update.lock, id, id + "\n");
}
void reset(const Repository &repo, const std::string &commit_id, bool hard) {
  check_repo(repo);
  Directory git(repo.git_dir());
  Lock index(git, "index"), head(git, "HEAD");
  const auto before = repo.head();
  if (!before.symbolic_name || before.symbolic_name->compare(0, 11, "refs/heads/") != 0 ||
      !commit_tree(repo, commit_id))
    throw Error("Reset requires a local branch and target commit");
  ReferenceLock update(git, *before.symbolic_name, true);
  const auto current = repo.read_ref(*before.symbolic_name);
  if ((current && current->kind != Reference::Kind::direct) || repo.head().object_id != before.object_id)
    throw Error("Branch changed or is symbolic");
  if (hard)
    switch_tree(repo, git, index, *update.lock, commit_id, commit_id + "\n", true);
  else
    update.lock->publish(commit_id + "\n");
}

void publish_merge(const Repository &repo, const std::string &expected_head, const std::string &merge_commit) {
  check_repo(repo);
  Directory git(repo.git_dir());
  Lock index(git, "index"), head(git, "HEAD");
  const auto before = repo.head();
  if (!before.symbolic_name || before.symbolic_name->compare(0, 11, "refs/heads/") != 0 ||
      before.object_id != expected_head)
    throw Error("Merge branch changed");
  ReferenceLock update(git, *before.symbolic_name, true);
  const auto current = repo.read_ref(*before.symbolic_name);
  if (!current || current->kind != Reference::Kind::direct || current->value != expected_head)
    throw Error("Merge branch changed");
  // If a hosted worker is killed while publishing, keep the marker so
  // the coordinator blocks subsequent jobs until an operator inspects it.
  if (repo.is_hosted())
    Lock(git, "MERGE_HEAD").publish(merge_commit + "\n", false);
  switch_tree(repo, git, index, *update.lock, merge_commit, merge_commit + "\n");
  if (repo.is_hosted() && !std::filesystem::remove(repo.git_dir() / "MERGE_HEAD"))
    throw Error("Cannot remove hosted merge recovery marker");
}

std::map<std::string, IndexEntry> commit_files(const Repository &repo, const std::string &id) {
  return target_files(repo, id);
}

std::string write_tree(const Repository &repo, const std::map<std::string, IndexEntry> &entries) {
  Tree tree;
  for (const auto &[path, entry] : entries) {
    auto blob = read_object(repo, entry.object_id);
    if (!blob || blob->type != ObjectType::blob ||
        (entry.mode != 0100644 && entry.mode != 0100755 && entry.mode != 0120000))
      throw Error("Invalid tree entry");
    tree.insert(path, entry);
  }
  return tree.save(repo);
}

std::string write_object(const Repository &repo, const std::string &type, const std::string &data) {
  if (type != "blob" && type != "tree" && type != "commit" && type != "tag")
    throw Error("Invalid object type");
  return store(repo, type, data);
}
} // namespace minigit
