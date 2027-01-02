#include "hosted.h"
#include "shallow.h"
#include "metadata_io.h"
#include "log.h"
#include "tree.h"
#include "write.h"

#include <memory>
#include <unordered_map>

#include <fstream>

namespace fs = std::filesystem;
namespace minigit {
namespace {

bool hexadecimal(std::string_view text) {
  return !text.empty() && text.find_first_not_of("0123456789abcdef") == text.npos;
}

using metadata_io::Directory;
using metadata_io::Lock;

bool valid_branch(std::string_view branch) {
  if (branch.empty() || branch.back() == '.' || branch.find("..") != branch.npos ||
      branch.find("@{") != branch.npos || branch.find_first_of("~^:?*[\\") != branch.npos)
    return false;
  for (unsigned char ch : branch)
    if (ch <= ' ' || ch == 127) return false;
  while (!branch.empty()) {
    const auto slash = branch.find('/');
    const auto part = branch.substr(0, slash);
    if (part.empty() || part.front() == '.' || (part.size() >= 5 && part.substr(part.size() - 5) == ".lock"))
      return false;
    if (slash == branch.npos) return true;
    branch.remove_prefix(slash + 1);
  }
  return false;
}

#ifndef _WIN32
void transfer(const Repository &repo, const std::string &id, const Object &object) {
  const char *type = nullptr;
  switch (object.type) {
  case ObjectType::commit: type = "commit"; break;
  case ObjectType::tree: type = "tree"; break;
  case ObjectType::blob: type = "blob"; break;
  case ObjectType::tag: type = "tag"; break;
  }
  if (!type || write_object(repo, type, object.data) != id)
    throw Error("Transferred Git object did not retain its object ID");
}

#endif

} // namespace

std::string resolve_commit(const Repository &repo, std::string_view reference) {
  std::string fetch_head;
  if (reference == "FETCH_HEAD") {
    const auto path = repo.git_dir() / "FETCH_HEAD";
    if (!fs::is_regular_file(fs::symlink_status(path))) throw Error("Missing Git FETCH_HEAD");
    std::ifstream input(path, std::ios::binary);
    fetch_head.resize(repo.object_id_hex_size());
    if (!input.read(fetch_head.data(), static_cast<std::streamsize>(fetch_head.size())) ||
        !hexadecimal(fetch_head) || (input.peek() != '\n' && input.peek() != '\t'))
      throw Error("Invalid Git FETCH_HEAD");
    reference = fetch_head;
  }
  auto entry = read_log(repo, reference, 1);
  return std::move(entry.front().id);
}

void initialize_bare(const fs::path &root, std::string_view branch) {
  if (!valid_branch(branch) || !fs::is_directory(fs::symlink_status(root)) || !fs::is_empty(root))
    throw Error("Bare Git initialization requires a new directory and valid branch");
  Directory git(root), objects(git, "objects", true), refs(git, "refs", true),
      heads(refs, "heads", true), tags(refs, "tags", true);
  Lock(git, "config").publish("[core]\nrepositoryformatversion = 0\nbare = true\n", false);
  Lock(git, "HEAD").publish("ref: refs/heads/" + std::string(branch) + '\n', false);
}

#ifndef _WIN32
void fetch_local(const Repository &repo, const Repository &source, std::string_view refspec) {
  if (!repo.is_hosted() || repo.object_id_hex_size() != source.object_id_hex_size() || refspec.empty())
    throw Error("Invalid local Git transfer");
  if (!read_shallow(source).empty() || !read_shallow(repo).empty())
    throw Error("Local Git transfer requires complete history");
  const auto separator = refspec.find(':');
  const auto reference = refspec.substr(0, separator);
  if (reference.empty()) throw Error("Invalid local Git source reference");
  const auto tip = resolve_commit(source, reference);
  std::string_view target_ref;
  if (separator != refspec.npos) {
    target_ref = refspec.substr(separator + 1);
    if (target_ref.substr(0, 11) != "refs/heads/" || !valid_branch(target_ref.substr(11)))
      throw Error("Invalid local Git destination reference");
  }
  std::size_t remaining = 512 * 1024 * 1024;
  std::vector<std::string> pending{tip};
  std::unordered_map<std::string,ObjectType> seen{{tip,ObjectType::commit}};
  auto enqueue = [&](std::string_view id, ObjectType expected) {
    if (id.size() != source.object_id_hex_size() || !hexadecimal(id))
      throw Error("Invalid Git object reference during transfer");
    const auto [entry, inserted] = seen.emplace(id,expected);
    if (entry->second != expected) throw Error("Inconsistent Git transfer object type");
    if (inserted) {
      if (seen.size() > 200000) throw Error("Git object transfer exceeds its object limit");
      pending.emplace_back(id);
    }
  };
  while (!pending.empty()) {
    auto id = std::move(pending.back());
    pending.pop_back();
    auto object = read_object(source, id);
    if (!object || object->type != seen.at(id) || object->data.size() > remaining) throw Error("Missing or oversized Git transfer object");
    remaining -= object->data.size();
    if (object->type == ObjectType::commit) {
      std::string_view header(object->data);
      const auto end = header.find("\n\n");
      if (end == header.npos || header.substr(0, 5) != "tree ")
        throw Error("Invalid Git transfer commit");
      header = header.substr(0, end);
      while (!header.empty()) {
        const auto newline = header.find('\n');
        const auto line = header.substr(0, newline);
        if (line.substr(0, 5) == "tree ") enqueue(line.substr(5), ObjectType::tree);
        if (line.substr(0, 7) == "parent ") enqueue(line.substr(7), ObjectType::commit);
        header.remove_prefix(newline == header.npos ? header.size() : newline + 1);
      }
    } else if (object->type == ObjectType::tree) {
      for (const auto &entry : parse_tree(object->data, source.object_id_hex_size()))
        if (entry.mode != 0160000) enqueue(entry.object_id, entry.mode == 0040000 ? ObjectType::tree : ObjectType::blob);
    }
    transfer(repo, id, *object);
  }
  if (resolve_commit(repo, tip) != tip) throw Error("Cannot validate Git transfer tip");
  Directory git(repo.git_dir());
  if (!target_ref.empty()) {
    if (auto previous = repo.resolve_ref(target_ref); previous && seen.count(*previous) == 0)
      throw Error("Local Git transfer would overwrite a divergent branch");
    auto parent = std::make_unique<Directory>(repo.git_dir());
    for (auto slash = target_ref.find('/'); slash != target_ref.npos; slash = target_ref.find('/')) {
      parent = std::make_unique<Directory>(*parent, std::string(target_ref.substr(0, slash)), true);
      target_ref.remove_prefix(slash + 1);
    }
    Lock(*parent, std::string(target_ref)).publish(tip + '\n', true);
  }
  Lock(git, "FETCH_HEAD").publish(tip + "\t\tlocal workspace\n", true);
}
#endif
} // namespace minigit
