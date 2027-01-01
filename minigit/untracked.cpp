#include "untracked.h"
#include "index.h"
#include <fstream>
#include <set>
#ifndef _WIN32
#include <fnmatch.h>
#endif

namespace minigit {
namespace {
namespace fs = std::filesystem;
struct Rule {
  std::string pattern;
  std::size_t base;
  bool negative, directory, anchored;
};

void load_rules(std::vector<Rule> &rules, const fs::path &file,
                std::size_t base) {
  if (!fs::is_regular_file(fs::symlink_status(file)))
    return;
  if (fs::file_size(file) > 1024 * 1024 || fs::hard_link_count(file) != 1)
    throw Error("Unsupported ignore file");
  std::ifstream input(file, std::ios::binary);
  if (!input)
    throw Error("Cannot open ignore file");
  std::string line;
  while (std::getline(input, line)) {
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    while (!line.empty() && line.back() == ' ' &&
           (line.size() < 2 || line[line.size() - 2] != '\\'))
      line.pop_back();
    if (line.empty() || line.front() == '#')
      continue;
    const bool negative = line.front() == '!';
    if (negative)
      line.erase(0, 1);
    const bool directory = !line.empty() && line.back() == '/';
    if (directory)
      line.pop_back();
    const bool anchored = line.find('/') != std::string::npos;
    if (!line.empty() && line.front() == '/')
      line.erase(0, 1);
    if (line.size() > 4096 || rules.size() >= 65536)
      throw Error("Too many or long ignore patterns");
    if (!line.empty())
      rules.push_back({line, base, negative, directory, anchored});
  }
  if (input.bad())
    throw Error("Cannot read ignore file");
}

bool component(const std::string &pattern, const std::string &name) {
#ifndef _WIN32
  return fnmatch(pattern.c_str(), name.c_str(), 0) == 0;
#else
  std::size_t i = 0, j = 0, star = std::string::npos, retry = 0;
  while (j < name.size()) {
    if (i < pattern.size() && pattern[i] == '*') {
      star = i++;
      retry = j;
    } else if (i < pattern.size() &&
               (pattern[i] == '?' || pattern[i] == name[j])) {
      ++i;
      ++j;
    } else if (star != std::string::npos) {
      i = star + 1;
      j = ++retry;
    } else
      return false;
  }
  return pattern.find_first_not_of('*', i) == std::string::npos;
#endif
}

// A complete ** segment consumes zero or more directory components.
bool matches(const Rule &rule, const std::string &path) {
  if (!rule.anchored)
    return component(rule.pattern, path.substr(path.rfind('/') + 1));
  std::size_t i = 0, j = rule.base, star = std::string::npos, retry = 0;
  while (j < path.size()) {
    const auto end = rule.pattern.find('/', i), slash = path.find('/', j);
    auto part = rule.pattern.substr(i, end - i);
    if (part == "**") {
      if (end == std::string::npos)
        return true;
      star = i = end + 1;
      retry = j;
      continue;
    }
    if ((end == std::string::npos) == (slash == std::string::npos) &&
        component(part, path.substr(j, slash - j))) {
      if (end == std::string::npos)
        return true;
      i = end + 1;
      j = slash + 1;
    } else {
      if (star == std::string::npos)
        return false;
      auto next = path.find('/', retry);
      if (next == std::string::npos)
        return false;
      i = star;
      j = retry = next + 1;
    }
  }
  return false;
}

bool excluded(const std::vector<Rule> &rules, const std::string &path,
              bool directory) {
  for (auto it = rules.rbegin(); it != rules.rend(); ++it)
    if ((!it->directory || directory) && matches(*it, path))
      return !it->negative;
  return false;
}

struct Scan {
  const std::function<bool(std::string_view)> &include;
  std::set<std::string> tracked;
  std::map<std::string, unsigned> changes;
  std::vector<Rule> rules;
  std::size_t visited = 0;

  void walk(const fs::path &dir, const std::string &prefix, unsigned depth) {
    if (depth > 128)
      throw Error("Worktree too deep");
    const auto saved = rules.size();
    load_rules(rules, dir / ".gitignore", prefix.size());
    for (const auto &entry : fs::directory_iterator(dir)) {
      if (++visited > 1000000)
        throw Error("Worktree too large");
      const auto name = entry.path().filename().u8string();
      const auto path = prefix + name;
      if (name == ".git" || (include && !include(path)))
        continue;
      const bool directory = fs::is_directory(entry.symlink_status());
      if (excluded(rules, path, directory))
        continue;
      if (directory && !fs::exists(fs::symlink_status(entry.path() / ".git")))
        walk(entry.path(), path + "/", depth + 1);
      else if (!tracked.count(path))
        changes[path + (directory ? "/" : "")] |= wt_new;
    }
    rules.resize(saved);
  }
};
} // namespace

bool ignored_file(const Repository &repo, const std::string &path) {
  if (!repo.work_tree())
    throw Error("Missing worktree");
  std::vector<Rule> rules;
  const auto info = repo.common_dir() / "info";
  if (fs::is_directory(fs::symlink_status(info)))
    load_rules(rules, info / "exclude", 0);
  auto dir = *repo.work_tree();
  for (size_t base = 0;;) {
    load_rules(rules, dir / ".gitignore", base);
    const auto end = path.find('/', base);
    if (end == path.npos)
      return excluded(rules, path, false);
    auto part = path.substr(base, end - base);
    if (part.empty() || part == "." || part == "..")
      throw Error("Invalid ignore path");
    dir /= part;
    if (fs::is_symlink(fs::symlink_status(dir)))
      throw Error("Linked ignore path");
    if (excluded(rules, path.substr(0, end), true))
      return true;
    base = end + 1;
  }
}

std::vector<StatusEntry>
worktree_status(const Repository &repo,
                const std::function<bool(std::string_view)> &include,
                bool restrict_links) {
  if (!repo.work_tree())
    throw Error("Status requires a worktree");
  Scan scan{include, {}, {}, {}};
  const auto index = read_index(repo);
  for (const auto &entry : tracked_status(repo, index, include, restrict_links))
    scan.changes[entry.path] = entry.flags;
  for (const auto &entry : index.entries)
    scan.tracked.insert(entry.path);
  const auto info = repo.common_dir() / "info";
  if (fs::is_directory(fs::symlink_status(info)))
    load_rules(scan.rules, info / "exclude", 0);
  scan.walk(*repo.work_tree(), "", 0);
  std::vector<StatusEntry> result;
  for (const auto &entry : scan.changes)
    result.push_back({entry.first, entry.second});
  return result;
}
} // namespace minigit
