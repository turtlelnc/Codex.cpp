// Model tools: a bounded JSON protocol to a separate OS-sandboxed worker.
namespace agent_git {
using namespace native_web;
std::string bounded_text(const std::string &value, size_t limit) {
  if (!valid_utf8(value))
    return "[Non-UTF-8 text omitted]";
  auto out = value.substr(0, limit);
  while (!valid_utf8(out))
    out.pop_back();
  return out;
}
void keys(const J &args, const std::set<std::string> &allowed) {
  require(args.kind == J::Object, "Expected argument object");
  for (const auto &item : args.fields)
    require(allowed.count(item.first), "Unknown Git argument");
}
std::string string_arg(const J &args, const std::string &key) {
  const auto *value = args.get(key);
  require(value && value->kind == J::String, "Missing string argument: " + key);
  require(value->value.find('\0') == std::string::npos, "NUL in Git argument");
  return value->value;
}
bool protected_path(const fs::path &path) {
  if (path.empty() || path.is_absolute() || path.has_root_name())
    return true;
  for (const auto &part : path) {
    auto name = lower(part.u8string());
    if (name == "." || name == ".." || name == ".git" || name == ".codex_cpp" || name == ".codex-cpp")
      return true;
#if defined(_WIN32)
    if (name.find(':') != std::string::npos || (!name.empty() && (name.back() == '.' || name.back() == ' ')))
      return true;
#endif
  }
  return false;
}
void safe_path(const fs::path &root, const std::string &name) {
  require(name.find('\0') == std::string::npos, "NUL in Git path");
  auto relative = fs::u8path(name);
  require(!protected_path(relative), "Protected or escaping Git path");
  require(within_root(root, root / relative) && !sensitive_path(root / relative),
          "Git path outside workspace or protected");
  fs::path current = root;
  for (const auto &part : relative) {
    current /= part;
    std::error_code error;
    auto status = fs::symlink_status(current, error);
    if (error == std::errc::no_such_file_or_directory)
      break;
    require(!error && !fs::is_symlink(status), "Linked Git path denied");
    if (fs::is_regular_file(status))
      require(fs::hard_link_count(current) == 1, "Hardlinked Git path denied");
  }
}
std::string patch_parse_location(const std::string &patch, const std::string &error) {
  size_t error_line = 0;
  const auto marker = error.rfind(" at line ");
  if (marker != std::string::npos) {
    std::istringstream number(error.substr(marker + 9));
    number >> error_line;
  }
  std::istringstream lines(patch);
  std::string line, file_header;
  size_t line_number = 0, header_line = 0;
  while (std::getline(lines, line)) {
    ++line_number;
    if (line.compare(0, 11, "diff --git ") == 0 ||
        line.compare(0, 16, "*** Update File:") == 0 ||
        (file_header.empty() && line.compare(0, 4, "--- ") == 0)) {
      file_header = line;
      header_line = line_number;
    }
    if (error_line && line_number >= error_line && !file_header.empty()) break;
  }
  if (file_header.empty()) return "";
  return " Patch file header at line " + std::to_string(header_line) + ": " +
      json_dump(str(bounded_text(file_header, 240))) + ".";
}

#include "agent_patch.inc"
int log_limit(const J &args) {
  const auto *limit = args.get("limit");
  require(limit && limit->kind == J::Other, "Expected integer limit");
  require(!limit->value.empty() && limit->value.size() <= 3 &&
              std::all_of(limit->value.begin(), limit->value.end(),
                          [](unsigned char c) { return std::isdigit(c); }),
          "Expected integer limit");
  int count = std::stoi(limit->value);
  require(count >= 1 && count <= 100, "limit must be 1..100");
  return count;
}
int operate(const fs::path &root, const std::string &tool, const J &args) {
  if (tool == "apply_patch") {
    apply(root, args);
    return 0;
  }
  bool write = tool == "git_write";
  require(write || tool == "git_read", "Unknown internal Git tool");
  keys(args, write ? std::set<std::string>{"operation", "reference", "target", "message", "paths"}
                   : std::set<std::string>{"operation", "reference", "limit"});
  auto op = string_arg(args, "operation"), reference = string_arg(args, "reference");
  if (write) {
    require(
        std::set<std::string>{"init", "stage", "stage_all", "commit", "branch", "checkout", "merge"}.count(
            op),
        "Unsupported Git write operation");
    require(string_arg(args, "message").size() <= 1000, "Commit message too long");
    require(args.get("paths") && args.get("paths")->kind == J::Array, "paths must be an array");
    for (const auto &path : args.get("paths")->items) {
      require(path.kind == J::String, "Invalid stage path");
      safe_path(root, path.str());
    }
    if (auto risk = external_hardlink_risk(root))
      throw std::runtime_error("DENIED: " + *risk);
  } else
    require(std::set<std::string>{"status", "diff", "log", "branches"}.count(op),
            "Unsupported Git read operation");
  if (op == "init") {
#if defined(_WIN32)
    throw std::runtime_error("Git writes are unavailable on Windows");
#else
    require(string_arg(args, "target").empty(), "init requires empty target");
    minigit::initialize(root, "sha1");
    fs::create_directory(root / ".git" / "info");
    std::string error;
    require(write_all(root / ".git" / "info" / "exclude", ".codex_cpp/\n.codex-cpp/\n", error),
            "Cannot exclude Agent metadata");
#endif
  }
  const auto metadata = root / ".git";
  require(fs::is_directory(fs::symlink_status(metadata)) &&
              !fs::exists(fs::symlink_status(metadata / "commondir")),
          "MiniGit requires a workspace-local .git directory");
  const auto repo = minigit::Repository::open(root);
  require(repo.work_tree() == root && repo.git_dir() == metadata && repo.common_dir() == metadata,
          "Git tools require the current workspace repository");
  const auto include = [&](std::string_view path) {
    return !protected_path(fs::u8path(path)) && !sensitive_path(root / fs::u8path(path));
  };
  const auto head_before = repo.head().object_id.value_or("");
  if (!write) {
    if (op == "diff") {
      const auto patch = minigit::worktree_diff(repo, [&](std::string_view path) {
        if (!include(path))
          return false;
        safe_path(root, std::string(path));
        return true;
      });
      const bool valid = valid_utf8(patch.text);
      std::cout << json_dump(obj({{"head", str(patch.head)},
                                  {"backend", str("minigit")},
                                  {"diff", str(valid ? patch.text : "[Non-UTF-8 diff omitted]")},
                                  {"truncated", boolean(patch.truncated || !valid)}}))
                << '\n';
      return 0;
    }
    if (op == "status") {
      const auto changes = minigit::worktree_status(repo, include, true);
      std::vector<J> entries;
      for (const auto &entry : changes) {
        if (entries.size() == 1000)
          break;
        require(valid_utf8(entry.path), "Non-UTF-8 Git path");
        entries.push_back(obj({{"path", str(entry.path)}, {"flags", number(entry.flags)}}));
      }
      std::cout << json_dump(obj({{"head", str(repo.head().object_id.value_or(""))},
                                  {"entries", arr(entries)},
                                  {"truncated", boolean(changes.size() > 1000)}}))
                << '\n';
      return 0;
    }
    if (op == "log") {
      const auto count = log_limit(args);
      const auto head = repo.head().object_id.value_or("");
      std::vector<J> commits;
      if (!head.empty())
        for (const auto &entry : minigit::read_log(repo, reference.empty() ? "HEAD" : reference, count))
          commits.push_back(
              obj({{"id", str(entry.id)}, {"summary", str(bounded_text(entry.summary, 1000))}}));
      std::cout << json_dump(obj({{"head", str(head)}, {"commits", arr(commits)}})) << '\n';
      return 0;
    }
    for (const auto &[name, id] : repo.branch_tips())
      std::cout << name << ' ' << id << '\n';
    return 0;
  }
#if defined(_WIN32)
  throw std::runtime_error("Git writes are unavailable on Windows");
#else
  require(string_arg(args, "target") == head_before, "HEAD changed; inspect and confirm exact target again");
  auto inspect_index = [&] {
    for (const auto &entry : minigit::read_index(repo).entries) {
      require(entry.mode == 0100644 || entry.mode == 0100755, "Linked index entries denied");
      safe_path(root, entry.path);
    }
  };
  auto require_clean = [&] {
    require(minigit::worktree_status(repo, include, true).empty(),
            "Commit or preserve current changes before checkout/merge");
    inspect_index();
  };
  auto inspect_commit = [&](const std::string &id) {
    const auto tree = minigit::commit_tree(repo, id);
    require(bool(tree), "Invalid source commit");
    std::size_t visited = 0;
    auto walk = [&](auto &&self, const std::string &oid, const std::string &prefix, int depth) -> void {
      require(depth <= 128, "Git tree exceeds depth limit");
      const auto entries = minigit::read_tree(repo, oid);
      require(bool(entries), "Missing Git tree");
      for (const auto &entry : *entries) {
        require(++visited <= 100000, "Git tree exceeds path limit");
        const auto path = prefix + entry.name;
        safe_path(root, path);
        if (entry.mode == 0040000)
          self(self, entry.object_id, path + "/", depth + 1);
        else
          require(entry.mode == 0100644 || entry.mode == 0100755, "Linked tree entries denied");
      }
    };
    walk(walk, *tree, "", 0);
  };
  if (op == "stage" || op == "stage_all") {
    std::vector<std::string> paths;
    if (op == "stage_all") {
      for (const auto &entry : minigit::worktree_status(repo, include, true))
        if (entry.flags & (minigit::wt_new | minigit::wt_modified | minigit::wt_deleted | minigit::wt_typechange)) {
          safe_path(root, entry.path);
          paths.push_back(entry.path);
        }
    } else {
      require(!args.get("paths")->items.empty(), "stage requires paths; use stage_all explicitly for all files");
      for (const auto &path : args.get("paths")->items)
        paths.push_back(path.str());
    }
    if (!paths.empty())
      minigit::stage(repo, paths);
  } else if (op == "commit") {
    const auto message = string_arg(args, "message");
    require(!trim(message).empty(), "Commit message required");
    inspect_index();
    minigit::commit(repo, message, "Codex.cpp", "codex@localhost");
  } else if (op == "branch") {
    require(!head_before.empty(), "Create an initial commit before branching");
    minigit::create_branch(repo, reference);
  } else if (op == "checkout") {
    require_clean();
    const auto target = repo.resolve_ref("refs/heads/" + reference);
    require(bool(target), "Unknown local branch");
    inspect_commit(*target);
    minigit::checkout(repo, reference);
  } else if (op == "merge") {
    require(reference.size() == repo.object_id_hex_size() &&
                std::all_of(reference.begin(), reference.end(),
                            [](unsigned char c) { return std::isxdigit(c); }),
            "merge requires an exact source commit SHA");
    require_clean();
    inspect_commit(reference);
    const auto conflicts = minigit::merge(repo, reference);
    if (!conflicts.empty()) {
      std::vector<J> paths;
      for (const auto &path : conflicts) {
        if (paths.size() == 100)
          break;
        paths.push_back(str(bounded_text(path, 240)));
      }
      std::cout << json_dump(obj({{"operation", str(op)}, {"head", str(head_before)},
                                  {"completed", boolean(false)}, {"conflicts", arr(paths)},
                                  {"truncated", boolean(conflicts.size() > paths.size())}})) << '\n';
      return 1;
    }
  }
  std::cout << json_dump(obj({{"operation", str(op)},
                              {"head", str(repo.head().object_id.value_or(""))},
                              {"completed", boolean(true)}})) << '\n';
  return 0;
#endif
}
} // namespace agent_git
int agent_git_main(int argc, char **argv) {
  try {
    require(argc == 3, "Invalid internal Agent Git invocation");
    std::string frame;
    char c;
    while (std::cin.get(c) && c != '\n') {
      require(frame.size() < 900000, "Git request too large");
      frame += c;
    }
    auto request = parse_json(frame);
    require(request && request->kind == J::Object, "Invalid Agent Git request");
    auto root = fs::canonical(fs::u8path(argv[2]));
    return agent_git::operate(root, text(*request, "tool"), field(*request, "arguments"));
  } catch (const std::exception &error) {
    std::cerr << "MiniGit tool: " << error.what() << '\n';
    return 2;
  }
}
ToolResult run_agent_tool(const std::string &tool, const std::string &arguments, const fs::path &root,
                          bool write, SandboxMode mode, const std::function<void()> &tick, bool watch) {
  try {
    if (write && mode == SandboxMode::ReadOnly)
      return {126, "DENIED: mutation disabled by read-only policy"};
    if (write)
      if (auto risk = external_hardlink_risk(root))
        return {126, "DENIED: " + *risk};
    auto parsed = parse_json(arguments);
    require(parsed && parsed->kind == J::Object, "Expected tool argument object");
    auto frame = json_dump(obj({{"tool", str(tool)}, {"arguments", *parsed}})) + "\n";
    require(frame.size() < 900000, "Tool request exceeds 900 KB");
    ManagedProcess worker;
    std::string why;
    auto policy = ProcessPolicy::tool(root, write, mode == SandboxMode::DangerFullAccess);
    require(worker.start({executable("codex-cpp").u8string(), "--native-agent-git", root.u8string()}, policy,
                         why, true),
            why);
    require(worker.send(frame, why), why);
    worker.close_input();
    ProcessInterruptMonitor interrupts(watch);
    std::string output;
    char buffer[8192];
    auto until = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (true) {
      if (interrupts.requested())
        return {130, "Interrupted; inspect workspace before retrying"};
      if (tick)
        tick();
      auto n = worker.receive(buffer, sizeof buffer, 100);
      if (n > 0) {
        output.append(buffer, static_cast<size_t>(n));
        require(output.size() <= 200000, "Git tool output exceeds limit; narrow the request");
      }
      if (n == -1)
        break;
      require(n != -2, "Git worker read failed");
      require(std::chrono::steady_clock::now() < until, "Git tool timed out");
    }
    int code = worker.wait(5000);
    return {code, "exit_code=" + std::to_string(code) + "\n" + output};
  } catch (const std::exception &error) {
    return {2, error.what()};
  }
}
