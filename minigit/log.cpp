#include "log.h"
#include "object.h"
#include "shallow.h"

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <queue>
#include <unordered_map>

namespace minigit {
namespace {

constexpr std::size_t history_limit = 100000;
constexpr std::size_t edge_limit = 500000;

bool object_id(std::string_view value, std::size_t length) {
  return value.size() == length &&
         value.find_first_not_of("0123456789abcdefABCDEF") == value.npos;
}

std::string resolve(const Repository &repository, std::string_view name) {
  if (name.empty())
    name = "HEAD";
  if (object_id(name, repository.object_id_hex_size())) {
    std::string id(name);
    for (auto &ch : id)
      if (ch >= 'A' && ch <= 'F')
        ch = static_cast<char>(ch - 'A' + 'a');
    return id;
  }
  if (name == "HEAD" || name.substr(0, 5) == "refs/") {
    if (auto id = repository.resolve_ref(name))
      return *id;
  } else {
    for (const char *prefix :
         {"refs/", "refs/tags/", "refs/heads/", "refs/remotes/"})
      if (auto id =
              repository.resolve_ref(std::string(prefix) + std::string(name)))
        return *id;
    if (auto id = repository.resolve_ref("refs/remotes/" + std::string(name) +
                                         "/HEAD"))
      return *id;
  }
  throw Error("Git log reference not found: " + std::string(name));
}

Object load(const Repository &repository, std::string_view id) {
  auto object = read_object(repository, id);
  if (!object)
    throw Error("Missing Git history object: " + std::string(id));
  return std::move(*object);
}

void peel(const Repository &repository, std::string &id) {
  for (unsigned depth = 0; depth < 32; ++depth) {
    const auto object = load(repository, id);
    if (object.type == ObjectType::commit)
      return;
    if (object.type != ObjectType::tag)
      break;
    const auto target =
        std::string_view(object.data).substr(0, object.data.find('\n'));
    if (target.substr(0, 7) != "object " ||
        !object_id(target.substr(7), repository.object_id_hex_size()))
      throw Error("Invalid Git tag target: " + id);
    id = target.substr(7);
  }
  throw Error("Git log reference does not resolve to a commit");
}

bool whitespace(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\v' ||
         ch == '\f';
}

std::string summarize(std::string_view message) {
  const auto nul = message.find('\0');
  message = message.substr(0, nul);
  while (!message.empty() && message.front() == '\n')
    message.remove_prefix(1);
  std::string result;
  for (std::size_t pos = 0; pos < message.size() && result.size() < 1000;) {
    if (!whitespace(message[pos])) {
      result += message[pos++];
      if (result.size() == 1000 && pos < message.size() &&
          (static_cast<unsigned char>(message[pos]) & 0xc0) == 0x80) {
        while (!result.empty() &&
               (static_cast<unsigned char>(result.back()) & 0xc0) == 0x80)
          result.pop_back();
        if (!result.empty())
          result.pop_back();
        break;
      }
      continue;
    }
    const auto start = pos;
    unsigned newlines = 0;
    while (pos < message.size() && whitespace(message[pos]))
      newlines += message[pos++] == '\n';
    if (newlines > 1 || pos == message.size())
      break;
    if (newlines == 1)
      result += ' ';
    else
      result.append(
          message.substr(start, std::min(pos - start, 1000 - result.size())));
  }
  return result;
}

struct Commit {
  std::vector<std::string> parents;
  std::int64_t time = 0;
  std::size_t children = 0;
  std::string summary;
};

Commit read_commit(const Repository &repository, const std::string &id,
                   const std::set<std::string> &boundary) {
  const auto object = load(repository, id);
  if (object.type != ObjectType::commit)
    throw Error("Expected a Git commit: " + id);
  std::string_view header(object.data);
  const auto end = header.find("\n\n");
  if (end == header.npos)
    throw Error("Missing Git commit message separator: " + id);
  Commit commit;
  commit.summary = summarize(header.substr(end + 2));
  header = header.substr(0, end);
  bool has_time = false;
  while (!header.empty()) {
    const auto newline = header.find('\n');
    const auto line = header.substr(0, newline);
    header.remove_prefix(newline == header.npos ? header.size() : newline + 1);
    if (line.substr(0, 7) == "parent ") {
      const auto parent = line.substr(7);
      if (!object_id(parent, repository.object_id_hex_size()) ||
          commit.parents.size() == edge_limit)
        throw Error("Invalid Git commit parent list: " + id);
      commit.parents.emplace_back(parent);
    } else if (line.substr(0, 10) == "committer ") {
      const auto zone = line.rfind(' ');
      const auto space = line.rfind(' ', zone - 1);
      if (space == line.npos || space < 10)
        throw Error("Invalid Git committer time: " + id);
      const auto parsed = std::from_chars(line.data() + space + 1,
                                          line.data() + zone, commit.time);
      if (parsed.ec != std::errc{} || parsed.ptr != line.data() + zone)
        throw Error("Invalid Git committer time: " + id);
      has_time = true;
    }
  }
  if (!has_time)
    throw Error("Missing Git committer time: " + id);
  if (boundary.count(id))
    commit.parents.clear();
  return commit;
}

std::string log_start(const Repository &repository,
                      std::string_view reference, const std::set<std::string> &boundary) {
  const auto suffix = reference.find_first_of("^~");
  auto id = resolve(repository, reference.substr(0, suffix));
  peel(repository, id);
  if (suffix == reference.npos)
    return id;
  reference.remove_prefix(suffix);
  std::size_t steps = 0;
  while (!reference.empty()) {
    const auto operation = reference.front();
    reference.remove_prefix(1);
    if (operation == '^' && reference.substr(0, 8) == "{commit}") {
      reference.remove_prefix(8);
      continue;
    }
    if (operation == '^' && reference.substr(0, 2) == "{}") {
      reference.remove_prefix(2);
      continue;
    }
    if (operation != '^' && operation != '~')
      throw Error("Invalid Git log ancestor expression");
    std::size_t count = 1;
    const auto digits = reference.find_first_not_of("0123456789");
    const auto argument = reference.substr(0, digits);
    if (!argument.empty()) {
      const auto parsed = std::from_chars(
          argument.data(), argument.data() + argument.size(), count);
      if (parsed.ec != std::errc{})
        throw Error("Invalid Git log ancestor count");
      reference.remove_prefix(argument.size());
    }
    if (count == 0)
      continue;
    const std::size_t hops = operation == '^' ? 1 : count;
    const std::size_t parent = operation == '^' ? count - 1 : 0;
    if (hops > history_limit - steps)
      throw Error("Git log ancestor expression exceeds its history limit");
    steps += hops;
    for (std::size_t hop = 0; hop < hops; ++hop) {
      auto commit = read_commit(repository, id, boundary);
      if (parent >= commit.parents.size())
        throw Error("Git log ancestor does not exist");
      id = std::move(commit.parents[parent]);
    }
  }
  return id;
}

} // namespace

std::vector<LogEntry> read_log(const Repository &repository,
                               std::string_view reference, std::size_t limit) {
  if (limit == 0)
    return {};
  const auto boundary = read_shallow(repository);
  auto start = log_start(repository, reference, boundary);
  std::vector<LogEntry> result;
  while (result.size() < limit && result.size() < history_limit) {
    auto commit = read_commit(repository, start, boundary);
    if (commit.parents.size() > 1 && result.size() + 1 < limit)
      break;
    result.push_back({start, std::move(commit.summary)});
    if (commit.parents.empty() || result.size() == limit)
      return result;
    start = std::move(commit.parents.front());
  }
  if (result.size() == history_limit)
    throw Error("Git log exceeds its history limit");
  std::unordered_map<std::string, Commit> commits;
  std::vector<std::string> pending{start};
  commits.try_emplace(start);
  std::size_t edge_count = 0;
  for (std::size_t current = 0; current < pending.size(); ++current) {
    const auto &id = pending[current];
    auto &commit = commits.at(id);
    auto parsed = read_commit(repository, id, boundary);
    parsed.children = commit.children;
    commit = std::move(parsed);
    if (commit.parents.size() > edge_limit - edge_count)
      throw Error("Git log exceeds its parent limit");
    edge_count += commit.parents.size();
    for (const auto &parent : commit.parents) {
      auto found = commits.try_emplace(parent);
      if (found.second) {
        if (pending.size() >= history_limit - result.size())
          throw Error("Git log exceeds its history limit");
        pending.push_back(parent);
      }
      ++found.first->second.children;
    }
  }
  struct Ready {
    const std::string *id;
    Commit *commit;
    std::size_t order;
    bool operator<(const Ready &other) const {
      if (commit->time != other.commit->time)
        return commit->time < other.commit->time;
      return order > other.order;
    }
  };
  if (commits.at(start).children)
    throw Error("Git commit history contains a cycle");
  std::priority_queue<Ready> ready;
  std::size_t order = 0;
  ready.push({&start, &commits.at(start), order++});
  const auto prefix_size = result.size();
  while (!ready.empty() && result.size() < limit) {
    const auto next = ready.top();
    ready.pop();
    result.push_back({*next.id, std::move(next.commit->summary)});
    for (const auto &parent : next.commit->parents) {
      auto &entry = commits.at(parent);
      if (--entry.children == 0)
        ready.push({&parent, &entry, order++});
    }
  }
  if (result.size() < limit && result.size() - prefix_size != commits.size())
    throw Error("Git commit history contains a cycle");
  return result;
}

} // namespace minigit
