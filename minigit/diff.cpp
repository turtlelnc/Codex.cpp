#include "diff.h"

#include "digest.h"
#include "index.h"
#include "status.h"

#include <algorithm>
#include <map>
#include <utility>

namespace minigit {
namespace {
namespace fs = std::filesystem;
constexpr std::size_t max_file = 2 * 1024 * 1024;
constexpr std::size_t max_paths = 100000;
constexpr std::uint32_t regular = 0100644, executable = 0100755;

bool permitted(std::string_view path,
               const std::function<bool(std::string_view)> &include) {
  const auto relative = fs::u8path(path.begin(), path.end());
  if (relative.empty() || relative.has_root_path())
    throw Error("Invalid repository path");
  for (const auto &component : relative) {
    auto name = component.u8string();
    for (auto &c : name)
      if (c >= 'A' && c <= 'Z')
        c = char(c - 'A' + 'a');
    if (name.empty() || name == "." || name == "..")
      throw Error("Invalid repository path");
    if (name == ".git" || name == ".codex-cpp" || name == ".codex_cpp")
      return false;
#if defined(_WIN32)
    if (name.find(':') != std::string::npos || name.back() == '.' ||
        name.back() == ' ')
      return false;
#endif
  }
  return !include || include(path);
}

using Entries = std::map<std::string, TreeEntry>;
void collect(const Repository &repo, std::string_view tree,
             const std::string &prefix, Entries &files,
             const std::function<bool(std::string_view)> &include,
             std::size_t depth, std::size_t &visited) {
  if (depth > 128)
    throw Error("Git tree exceeds diff depth limit");
  auto entries = read_tree(repo, tree);
  if (!entries)
    throw Error("Missing Git tree");
  for (auto &entry : *entries) {
    if (++visited > max_paths)
      throw Error("Git tree exceeds diff path limit");
    const auto path = prefix + entry.name;
    if (!permitted(path, include))
      continue;
    if (entry.mode == 0040000)
      collect(repo, entry.object_id, path + "/", files, include, depth + 1,
              visited);
    else
      files.emplace(path, std::move(entry));
  }
}

std::string blob(const Repository &repo, const std::string &id) {
  const auto object = read_object(repo, id);
  if (!object || object->type != ObjectType::blob)
    throw Error("Missing Git blob");
  return object->data;
}

std::string quote(const std::string &path) {
  std::string out;
  bool quoted = false;
  for (unsigned char c : path) {
    if (c == '"' || c == '\\') {
      quoted = true;
      out += '\\';
      out += static_cast<char>(c);
    } else if (c < 32 || c >= 127) {
      quoted = true;
      out += '\\';
      out += char('0' + (c >> 6));
      out += char('0' + ((c >> 3) & 7));
      out += char('0' + (c & 7));
    } else
      out += static_cast<char>(c);
  }
  return quoted ? '"' + out + '"' : out;
}

std::string blob_id(std::string_view text, std::size_t hex_size) {
  auto header = "blob " + std::to_string(text.size()) + '\0';
  constexpr char hex[] = "0123456789abcdef";
  std::string result;
  for (unsigned char c : object_storage::digest(header, hex_size / 2, text)) {
    result += hex[c >> 4];
    result += hex[c & 15];
  }
  return result;
}

struct Edit {
  char action;
  std::string_view line;
};

std::vector<std::string_view> lines(std::string_view text) {
  std::vector<std::string_view> result;
  while (!text.empty()) {
    const auto until = text.find('\n');
    const auto length = until == text.npos ? text.size() : until + 1;
    result.push_back(text.substr(0, length));
    text.remove_prefix(length);
  }
  return result;
}

std::vector<Edit> edits(std::string_view before, std::string_view after) {
  const auto old = lines(before), next = lines(after);
  std::vector<Edit> result;
  std::size_t start = 0, old_end = old.size(), new_end = next.size();
  while (start < old_end && start < new_end && old[start] == next[start]) {
    result.push_back({' ', old[start]});
    ++start;
  }
  while (old_end > start && new_end > start &&
         old[old_end - 1] == next[new_end - 1]) {
    --old_end;
    --new_end;
  }
  const auto n = old_end - start, m = new_end - start;
  if (n && m && n <= 1000000 / m) {
    const auto columns = m + 1;
    std::vector<unsigned int> lcs((n + 1) * columns);
    for (std::size_t i = n; i-- > 0;)
      for (std::size_t j = m; j-- > 0;)
        lcs[i * columns + j] = old[start + i] == next[start + j]
                                   ? 1 + lcs[(i + 1) * columns + j + 1]
                                   : std::max(lcs[(i + 1) * columns + j],
                                              lcs[i * columns + j + 1]);
    std::size_t i = 0, j = 0;
    while (i < n || j < m) {
      if (i < n && j < m && old[start + i] == next[start + j]) {
        result.push_back({' ', old[start + i++]});
        ++j;
      } else if (i < n && (j == m || lcs[(i + 1) * columns + j] >=
                                         lcs[i * columns + j + 1]))
        result.push_back({'-', old[start + i++]});
      else
        result.push_back({'+', next[start + j++]});
    }
  } else {
    for (auto i = start; i < old_end; ++i)
      result.push_back({'-', old[i]});
    for (auto j = start; j < new_end; ++j)
      result.push_back({'+', next[j]});
  }
  for (auto i = old_end; i < old.size(); ++i)
    result.push_back({' ', old[i]});
  return result;
}

struct Output {
  DiffResult &result;
  std::size_t limit;
  bool append(std::string_view text) {
    if (text.size() > limit - result.text.size()) {
      result.truncated = true;
      return false;
    }
    result.text.append(text);
    return true;
  }
};

std::string range(std::size_t preceding, std::size_t count) {
  return std::to_string(preceding + (count != 0)) +
         (count == 1 ? "" : "," + std::to_string(count));
}

void hunks(Output &out, std::string_view old, std::string_view next) {
  const auto diff = edits(old, next);
  std::size_t cursor = 0, old_pos = 0, new_pos = 0;
  while (cursor < diff.size()) {
    auto first = cursor;
    while (first < diff.size() && diff[first].action == ' ')
      ++first;
    if (first == diff.size())
      break;
    const auto start = std::max(cursor, first > 3 ? first - 3 : 0);
    old_pos += start - cursor;
    new_pos += start - cursor;
    auto last = first;
    for (auto i = first + 1; i < diff.size() && i - last <= 7; ++i)
      if (diff[i].action != ' ')
        last = i;
    const auto end = std::min(diff.size(), last + 4);
    std::size_t old_count = 0, new_count = 0;
    for (auto i = start; i < end; ++i) {
      old_count += diff[i].action != '+';
      new_count += diff[i].action != '-';
    }
    if (!out.append("@@ -" + range(old_pos, old_count) + " +" +
                    range(new_pos, new_count) + " @@\n"))
      return;
    for (auto i = start; i < end; ++i) {
      if (!out.append(std::string(1, diff[i].action) +
                      std::string(diff[i].line)))
        return;
      if (diff[i].line.back() != '\n' &&
          !out.append("\n\\ No newline at end of file\n"))
        return;
    }
    old_pos += old_count;
    new_pos += new_count;
    cursor = end;
  }
}

} // namespace

DiffResult worktree_diff(const Repository &repo,
                         const std::function<bool(std::string_view)> &include,
                         std::size_t limit) {
  if (!repo.work_tree())
    throw Error("Git diff requires a worktree");
  DiffResult result;
  result.head = repo.head().object_id.value_or("");
  Entries files;
  if (!result.head.empty()) {
    const auto tree = commit_tree(repo, result.head);
    if (!tree)
      throw Error("HEAD does not name a commit");
    std::size_t visited = 0;
    collect(repo, *tree, "", files, include, 0, visited);
  }
  std::map<std::string, IndexEntry> index;
  auto raw = read_index(repo);
  if (raw.entries.size() > max_paths)
    throw Error("Git index exceeds diff path limit");
  for (auto &entry : raw.entries) {
    if (!permitted(entry.path, include))
      continue;
    if (entry.mode != regular && entry.mode != executable)
      throw Error("Linked index entries denied");
    if (entry.stage != 0)
      throw Error("Unmerged index entries denied");
    files.try_emplace(entry.path);
    auto path = entry.path;
    index.emplace(std::move(path), std::move(entry));
  }
  Output out{result, limit};
  std::size_t total_bytes = 0;
  for (const auto &[path, entry] : files) {
    const bool existed = entry.mode != 0;
    if (existed && entry.mode != regular && entry.mode != executable)
      throw Error("Linked tree entries denied");
    auto found = index.find(path);
    std::optional<WorktreeEntry> current;
    if (found != index.end()) {
      try {
        current =
            read_worktree_entry(repo, path, found->second.mode, max_file, true);
      } catch (const WorktreeFileLimit &) {
        result.truncated = true;
        break;
      }
      if (current && current->mode != regular && current->mode != executable)
        throw Error("Linked worktree entries denied");
      if (!current && found->second.skip_worktree)
        current = WorktreeEntry{found->second.mode,
                                blob(repo, found->second.object_id)};
    }
    if (!existed && !current)
      continue;
    const auto old = existed ? blob(repo, entry.object_id) : std::string{};
    const auto next =
        current ? std::string_view(current->data) : std::string_view{};
    total_bytes += old.size() + next.size();
    if (old.size() > max_file || next.size() > max_file ||
        total_bytes > 128 * 1024 * 1024) {
      result.truncated = true;
      break;
    }
    if (existed && current && old == next && entry.mode == current->mode)
      continue;
    const auto a = quote("a/" + path), b = quote("b/" + path);
    if (!out.append("diff --git " + a + " " + b + "\n"))
      break;
    auto mode = [](std::uint32_t value) {
      return value == executable ? "100755" : "100644";
    };
    if (!existed) {
      if (!out.append(std::string("new file mode ") + mode(current->mode) +
                      "\n"))
        break;
    } else if (!current) {
      if (!out.append(std::string("deleted file mode ") + mode(entry.mode) +
                      "\n"))
        break;
    } else if (entry.mode != current->mode) {
      if (!out.append(std::string("old mode ") + mode(entry.mode) +
                      "\nnew mode " + mode(current->mode) + "\n"))
        break;
    }
    if (old == next && existed && current)
      continue;
    const auto old_id = existed ? entry.object_id.substr(0, 7) : "0000000";
    const auto next_id =
        current ? blob_id(next, repo.object_id_hex_size()).substr(0, 7)
                : "0000000";
    std::string header = "index " + old_id + ".." + next_id;
    if (existed && current && entry.mode == current->mode)
      header += std::string(" ") + mode(entry.mode);
    if (!out.append(header + "\n"))
      break;
    const std::string old_name = existed ? a : "/dev/null",
                      new_name = current ? b : "/dev/null";
    if (old.find('\0') != old.npos || next.find('\0') != next.npos) {
      if (!out.append("Binary files " + old_name + " and " + new_name +
                      " differ\n"))
        break;
    } else if (old != next) {
      if (!out.append("--- " + old_name + "\n+++ " + new_name + "\n"))
        break;
      hunks(out, old, next);
      if (result.truncated)
        break;
    }
  }
  return result;
}

} // namespace minigit
