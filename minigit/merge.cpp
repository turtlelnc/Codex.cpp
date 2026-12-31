#include "merge.h"
#ifndef _WIN32
#include "index.h"
#include "log.h"
#include "object.h"
#include "write.h"
#include <algorithm>
#include <ctime>
#include <set>

namespace minigit {
namespace {
// Propagate tip membership towards roots. Every parent of a common
// ancestor is redundant. Multiple remaining bases require recursive merge.
std::string merge_base(const Repository &repo, const std::string &ours,
                       const std::string &theirs) {
  struct Node {
    unsigned seen = 0;
    bool redundant = false;
    std::vector<std::string> parents;
  };
  std::map<std::string, Node> graph;
  std::vector<std::pair<std::string, unsigned>> queue{{ours, 1}, {theirs, 2}};
  size_t budget = 128 * 1024 * 1024;
  while (!queue.empty()) {
    auto [id, side] = queue.back();
    queue.pop_back();
    auto &node = graph[id];
    if (node.seen & side)
      continue;
    if (!node.seen) {
      if (graph.size() > 100000)
        throw Error("Merge history too large");
      auto obj = read_object(repo, id);
      if (!obj || obj->type != ObjectType::commit || obj->data.size() > budget)
        throw Error("Invalid or oversized merge history");
      budget -= obj->data.size();
      std::string_view data(obj->data);
      auto first = data.find('\n');
      if (first == data.npos || data.substr(0, 5) != "tree ")
        throw Error("Invalid commit");
      data.remove_prefix(first + 1);
      while (data.substr(0, 7) == "parent ") {
        auto end = data.find('\n');
        if (end != repo.object_id_hex_size() + 7 || node.parents.size() >= 1024)
          throw Error("Invalid commit parents");
        node.parents.emplace_back(data.substr(7, end - 7));
        data.remove_prefix(end + 1);
      }
    }
    node.seen |= side;
    if (node.seen == 3 && (id == ours || id == theirs))
      return id;
    for (const auto &parent : node.parents) {
      if (node.seen == 3)
        graph[parent].redundant = true;
      queue.emplace_back(parent, side);
    }
  }
  std::string base;
  for (auto &[id, node] : graph)
    if (node.seen == 3 && !node.redundant) {
      if (!base.empty())
        throw Error("Multiple merge bases are unsupported");
      base = id;
    }
  if (base.empty())
    throw Error("No common ancestor");
  return base;
}

using Files = std::map<std::string, IndexEntry>;
const IndexEntry *find_entry(const Files &files, const std::string &path) {
  auto it = files.find(path);
  return it == files.end() ? nullptr : &it->second;
}
bool same(const IndexEntry *a, const IndexEntry *b) {
  return a == b ||
         (a && b && a->mode == b->mode && a->object_id == b->object_id);
}

// Bound each side's changes by whole lines. If the spans overlap, return
// a conflict rather than guessing how to combine them.
struct Edit {
  size_t first, last;
  std::string_view replacement;
};
Edit edit(std::string_view base, std::string_view next) {
  size_t first = 0;
  while (first < base.size() && first < next.size() &&
         base[first] == next[first])
    ++first;
  while (first && base[first - 1] != '\n')
    --first;
  auto a = base.size(), b = next.size();
  while (a > first && b > first && base[a - 1] == next[b - 1]) {
    --a;
    --b;
  }
  while (a < base.size() &&
         ((a && base[a - 1] != '\n') || (b && next[b - 1] != '\n'))) {
    ++a;
    ++b;
  }
  return {first, a, next.substr(first, b - first)};
}

bool combine(const Repository &repo, const IndexEntry &base, IndexEntry &ours,
             const IndexEntry &theirs) {
  if (ours.mode == base.mode)
    ours.mode = theirs.mode;
  if (ours.object_id == base.object_id)
    ours.object_id = theirs.object_id;
  if (ours.object_id == theirs.object_id || theirs.object_id == base.object_id)
    return true;
  auto original = read_object(repo, base.object_id);
  auto left = read_object(repo, ours.object_id);
  auto right = read_object(repo, theirs.object_id);
  for (const auto *item : {&original, &left, &right}) {
    if (!*item || (*item)->type != ObjectType::blob)
      throw Error("Missing merge blob");
    if ((*item)->data.find('\0') != std::string::npos)
      return false;
  }
  auto a = edit(original->data, left->data),
       b = edit(original->data, right->data);
  if (a.first > b.first)
    std::swap(a, b);
  if (a.last >= b.first)
    return false;
  original->data.replace(b.first, b.last - b.first, b.replacement);
  original->data.replace(a.first, a.last - a.first, a.replacement);
  ours.object_id = write_object(repo, "blob", original->data);
  return true;
}
} // namespace

std::vector<std::string> merge(const Repository &repo,
                               const std::string &target, bool allow_fast_forward) {
  auto head = repo.head();
  if (!head.object_id || !head.symbolic_name)
    throw Error("Expected attached HEAD");
  auto ours = *head.object_id;
  const auto log = read_log(repo, target, 1);
  if (log.empty())
    throw Error("Missing merge target");
  const auto theirs = log.front().id;
  const auto common = merge_base(repo, ours, theirs);
  if (common == theirs)
    return {};
  if (common == ours && allow_fast_forward) {
    fast_forward(repo, theirs);
    return {};
  }
  auto merged = commit_files(repo, ours);
  auto other = commit_files(repo, theirs);
  auto base = commit_files(repo, common);
  std::set<std::string> paths;
  for (auto files : {&other, &base})
    for (auto &entry : *files)
      paths.insert(entry.first);
  std::vector<std::string> conflicts;
  for (auto &path : paths) {
    auto a = find_entry(merged, path), b = find_entry(other, path),
         c = find_entry(base, path);
    if (same(a, b) || same(b, c))
      continue;
    if (same(a, c)) {
      if (b)
        merged[path] = *b;
      else
        merged.erase(path);
    } else if (!a || !b || !c || !combine(repo, *c, merged.at(path), *b))
      conflicts.push_back(path);
  }
  if (!conflicts.empty())
    return conflicts;
  const auto root = write_tree(repo, merged);
  const auto identity = "Codex.cpp <codex@localhost> " +
                        std::to_string(std::time(nullptr)) + " +0000\n";
  auto data = "tree " + root + "\nparent " + ours + "\nparent " + theirs +
              "\nauthor " + identity + "committer " + identity + "\nMerge " +
              theirs + "\n";
  auto id = write_object(repo, "commit", data);
  publish_merge(repo, ours, id);
  return {};
}
} // namespace minigit
#endif
