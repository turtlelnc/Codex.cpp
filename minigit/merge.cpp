#include "merge.h"
#include "index.h"
#include "log.h"
#include "object.h"
#include "shallow.h"
#include "write.h"
#include <algorithm>
#include <ctime>
#include <iterator>
#include <set>

namespace minigit {
namespace {
// Propagate tip membership towards roots. Every parent of a common
// ancestor is redundant. Multiple remaining bases require recursive merge.
std::vector<std::string> merge_bases(const Repository &repo, const std::string &ours,
                       const std::string &theirs, size_t &budget) {
  struct Node {
    unsigned seen = 0;
    bool redundant = false;
    std::vector<std::string> parents;
  };
  const auto boundary = read_shallow(repo);
  std::map<std::string, Node> graph;
  std::vector<std::pair<std::string, unsigned>> queue{{ours, 1}, {theirs, 2}};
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
    if (boundary.count(id))
      node.parents.clear();
    node.seen |= side;
    if (node.seen == 3 && (id == ours || id == theirs))
      return {id};
    for (const auto &parent : node.parents) {
      if (node.seen == 3)
        graph[parent].redundant = true;
      queue.emplace_back(parent, side);
    }
  }
  std::vector<std::string> bases;
  for (const auto &[id, node] : graph)
    if (node.seen == 3 && !node.redundant)
      bases.push_back(id);
  if (bases.empty())
    throw Error("No common ancestor");
  if (bases.size() > 8)
    throw Error("Too many independent merge bases");
  return bases;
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

struct Edit {
  size_t first, last;
  std::string replacement;
};

std::vector<std::string_view> lines(std::string_view text) {
  std::vector<std::string_view> result;
  while (!text.empty()) {
    const auto end = text.find('\n');
    const auto length = end == text.npos ? text.size() : end + 1;
    result.push_back(text.substr(0, length));
    text.remove_prefix(length);
  }
  return result;
}

std::optional<std::vector<Edit>> edits(const std::vector<std::string_view> &base,
                                       const std::vector<std::string_view> &side,
                                       size_t &budget) {
  size_t prefix = 0, old_end = base.size(), new_end = side.size();
  while (prefix < old_end && prefix < new_end && base[prefix] == side[prefix])
    ++prefix;
  while (old_end > prefix && new_end > prefix && base[old_end - 1] == side[new_end - 1]) {
    --old_end;
    --new_end;
  }
  const auto n = old_end - prefix, m = new_end - prefix;
  const auto columns = m + 1;
  if (n && m && n > std::min<size_t>(budget, 4000000) / m)
    return std::nullopt;
  std::vector<unsigned> lcs;
  if (n && m) {
    budget -= n * m;
    lcs.resize((n + 1) * columns);
    for (size_t i = n; i-- > 0;)
      for (size_t j = m; j-- > 0;)
        lcs[i * columns + j] = base[prefix + i] == side[prefix + j]
            ? 1 + lcs[(i + 1) * columns + j + 1]
            : std::max(lcs[(i + 1) * columns + j], lcs[i * columns + j + 1]);
  }
  std::vector<Edit> result;
  for (size_t i = 0, j = 0; i < n || j < m;) {
    if (i < n && j < m && base[prefix + i] == side[prefix + j]) {
      ++i;
      ++j;
      continue;
    }
    Edit edit{prefix + i, prefix + i, {}};
    do {
      if (i < n && (j == m || lcs[(i + 1) * columns + j] >= lcs[i * columns + j + 1]))
        ++i;
      else
        edit.replacement.append(side[prefix + j++]);
    } while ((i < n || j < m) && (i == n || j == m || base[prefix + i] != side[prefix + j]));
    edit.last = prefix + i;
    result.push_back(std::move(edit));
  }
  return result;
}

using Renames = std::map<std::string, std::string>;

Renames renames(const Repository &repo, const Files &base, const Files &side) {
  using Key = std::pair<std::string, unsigned>;
  using Groups = std::map<Key, std::vector<std::string>>;
  Groups removed, added;
  for (const auto &[path, entry] : base)
    if (!side.count(path))
      removed[{entry.object_id, entry.mode}].push_back(path);
  for (const auto &[path, entry] : side)
    if (!base.count(path))
      added[{entry.object_id, entry.mode}].push_back(path);
  Renames result;
  for (const auto &[match, sources] : removed) {
    const auto destinations = added.find(match);
    if (sources.size() == 1 && destinations != added.end() && destinations->second.size() == 1)
      result.emplace(sources.front(), destinations->second.front());
  }
  std::set<std::string> matched;
  for (const auto &[from, to] : result)
    matched.insert(to);
  using Blob = std::pair<std::string, std::string>;
  std::vector<Blob> sources, destinations;
  size_t remaining = 8 * 1024 * 1024;
  auto collect = [&](const Files &files, const Groups &groups, const auto &excluded,
                     std::vector<Blob> &out) {
    size_t inspected = 0;
    for (const auto &[key, paths] : groups)
      for (const auto &path : paths) {
        if (excluded.count(path))
          continue;
        const auto &entry = files.at(path);
        if (entry.mode != 0100644 && entry.mode != 0100755)
          continue;
        if (++inspected > 32 || !remaining)
          return false;
        auto object = read_object(repo, entry.object_id);
        if (!object || object->type != ObjectType::blob)
          throw Error("Missing rename blob");
        if (object->data.empty() || object->data.size() > 256 * 1024 ||
            object->data.find('\0') != std::string::npos)
          continue;
        if (object->data.size() > remaining)
          return false;
        remaining -= object->data.size();
        out.emplace_back(path, std::move(object->data));
      }
    return true;
  };
  if (removed.empty() || added.empty() ||
      !collect(base, removed, result, sources) || !collect(side, added, matched, destinations))
    return result;
  auto inventory = [](const std::string &text) {
    std::map<std::string_view, size_t> counts;
    for (auto line : lines(text))
      ++counts[line];
    return counts;
  };
  std::vector<std::map<std::string_view, size_t>> added_lines;
  for (const auto &candidate : destinations)
    added_lines.push_back(inventory(candidate.second));
  std::vector<std::vector<size_t>> by_source(sources.size());
  std::vector<size_t> by_destination(destinations.size());
  for (size_t i = 0; i < sources.size(); ++i) {
    const auto before = inventory(sources[i].second);
    for (size_t j = 0; j < destinations.size(); ++j) {
      size_t bytes = 0;
      for (const auto &[line, count] : before) {
        const auto entry = added_lines[j].find(line);
        if (entry != added_lines[j].end())
          bytes += line.size() * std::min(count, entry->second);
      }
      if (bytes * 5 < std::max(sources[i].second.size(), destinations[j].second.size()) * 3)
        continue;
      by_source[i].push_back(j);
      ++by_destination[j];
    }
  }
  for (size_t i = 0; i < sources.size(); ++i)
    if (by_source[i].size() == 1 && by_destination[by_source[i].front()] == 1)
      result.emplace(sources[i].first, destinations[by_source[i].front()].first);
  return result;
}

void relocate(Files &files, const std::string &from, const std::string &to) {
  auto node = files.extract(from);
  node.key() = to;
  node.mapped().path = to;
  files.insert(std::move(node));
}

std::vector<std::string> apply_renames(const Repository &repo, Files &base, Files &ours, Files &theirs) {
  const auto left = renames(repo, base, ours), right = renames(repo, base, theirs);
  std::set<std::string> sources;
  for (const auto *map : {&left, &right})
    for (const auto &[from, to] : *map)
      sources.insert(from);
  std::vector<std::string> conflicts;
  for (const auto &from : sources) {
    const auto a = left.find(from), b = right.find(from);
    const bool a_renamed = a != left.end(), b_renamed = b != right.end();
    const auto &to = a_renamed ? a->second : b->second;
    if ((a_renamed && b_renamed && b->second != to) || base.count(to) ||
        (!a_renamed && (!ours.count(from) || ours.count(to))) ||
        (!b_renamed && (!theirs.count(from) || theirs.count(to)))) {
      conflicts.push_back(from);
      continue;
    }
    relocate(base, from, to);
    if (!a_renamed)
      relocate(ours, from, to);
    if (!b_renamed)
      relocate(theirs, from, to);
  }
  return conflicts;
}

bool combine(const Repository &repo, const IndexEntry &base, IndexEntry &ours,
             const IndexEntry &theirs, size_t &budget) {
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
  constexpr size_t max_blob = 2 * 1024 * 1024;
  if (original->data.size() > max_blob || left->data.size() > max_blob || right->data.size() > max_blob)
    return false;
  const auto base_lines = lines(original->data);
  auto a = edits(base_lines, lines(left->data), budget);
  auto b = edits(base_lines, lines(right->data), budget);
  if (!a || !b)
    return false;
  a->insert(a->end(), std::make_move_iterator(b->begin()), std::make_move_iterator(b->end()));
  std::sort(a->begin(), a->end(), [](const Edit &x, const Edit &y) {
    return std::pair{x.first, x.last} < std::pair{y.first, y.last};
  });
  std::string combined;
  size_t cursor = 0;
  const Edit *previous = nullptr;
  for (const auto &change : *a) {
    if (previous && previous->first == change.first && previous->last == change.last) {
      if (previous->replacement != change.replacement)
        return false;
      continue;
    }
    if (change.first < cursor)
      return false;
    while (cursor < change.first)
      combined.append(base_lines[cursor++]);
    combined.append(change.replacement);
    cursor = change.last;
    previous = &change;
  }
  while (cursor < base_lines.size())
    combined.append(base_lines[cursor++]);
  ours.object_id = write_object(repo, "blob", combined);
  return true;
}
std::vector<std::string> merge_files(const Repository &repo, Files &merged, Files &other,
                                     Files &base, size_t &edit_budget) {
  auto conflicts = apply_renames(repo, base, merged, other);
  if (!conflicts.empty())
    return conflicts;
  std::set<std::string> paths;
  for (auto files : {&other, &base})
    for (auto &entry : *files)
      paths.insert(entry.first);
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
    } else if (!a || !b || !c || !combine(repo, *c, merged.at(path), *b, edit_budget))
      conflicts.push_back(path);
  }
  if (conflicts.empty()) {
    for (const auto &[path, entry] : merged) {
      const auto prefix = path + "/";
      const auto child = merged.lower_bound(prefix);
      if (child != merged.end() && child->first.compare(0, prefix.size(), prefix) == 0)
        conflicts.push_back(path);
    }
  }
  return conflicts;
}

// Build a virtual ancestor in memory, without publishing synthetic commits.
// History and diff budgets are shared across all levels of the criss-cross.
std::vector<std::string> virtual_base(const Repository &repo,
                                      const std::vector<std::string> &bases,
                                      Files &result, size_t &history_budget,
                                      size_t &edit_budget, unsigned depth = 0) {
  if (bases.size() == 1) {
    result = commit_files(repo, bases.front());
    return {};
  }
  if (bases.size() != 2 || depth >= 8)
    throw Error("Unsupported virtual merge base complexity");
  auto ancestors = merge_bases(repo, bases[0], bases[1], history_budget);
  Files base;
  auto conflicts = virtual_base(repo, ancestors, base, history_budget, edit_budget, depth + 1);
  if (!conflicts.empty())
    return conflicts;
  result = commit_files(repo, bases[0]);
  auto other = commit_files(repo, bases[1]);
  return merge_files(repo, result, other, base, edit_budget);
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
  size_t history_budget = 128 * 1024 * 1024;
  const auto bases = merge_bases(repo, ours, theirs, history_budget);
  const auto &common = bases.front();
  if (common == theirs)
    return {};
  if (common == ours && allow_fast_forward) {
    fast_forward(repo, theirs);
    return {};
  }
  auto merged = commit_files(repo, ours);
  auto other = commit_files(repo, theirs);
  size_t edit_budget = 16000000;
  if (bases.size() <= 2) {
    Files base;
    auto conflicts = virtual_base(repo, bases, base, history_budget, edit_budget);
    if (!conflicts.empty())
      return conflicts;
    conflicts = merge_files(repo, merged, other, base, edit_budget);
    if (!conflicts.empty())
      return conflicts;
  } else {
    // Larger sets still require unanimous clean results.
    const auto left_files = std::move(merged);
    for (const auto &id : bases) {
      auto candidate = left_files;
      auto right = other;
      auto base = commit_files(repo, id);
      const auto conflicts = merge_files(repo, candidate, right, base, edit_budget);
      if (!conflicts.empty())
        return conflicts;
      if (id == common)
        merged = std::move(candidate);
      else if (candidate.size() != merged.size() ||
               !std::equal(candidate.begin(), candidate.end(), merged.begin(),
                           [](const auto &a, const auto &b) {
                             return a.first == b.first && same(&a.second, &b.second);
                           }))
        throw Error("Independent merge bases produce different trees");
    }
  }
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
