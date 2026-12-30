static std::vector<std::pair<std::string, fs::path>> available_skills(const fs::path &root) {
  std::map<std::string, fs::path> found;
  const std::vector<fs::path> bases = {fs::path(getenv_or("HOME")) / ".codex" / "skills",
                                       root / ".agents" / "skills"};
  for (const auto &base : bases) {
    std::error_code ec;
    if (!fs::is_directory(base, ec))
      continue;
    for (const auto &entry : fs::directory_iterator(base, ec)) {
      const std::string name = entry.path().filename().string();
      if (name.empty() ||
          name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
              std::string::npos)
        continue;
      fs::path file = entry.path() / "SKILL.md";
      if (entry.is_directory(ec) && fs::is_regular_file(file, ec) && within_root(base, file))
        found[name] = file;
    }
  }
  for (const auto &plugin : plugins.entries)
    if (plugin.enabled) {
      auto base = plugin.dir / "skills";
      std::error_code ec;
      if (!fs::is_directory(base, ec))
        continue;
      for (const auto &e : fs::directory_iterator(base, ec)) {
        const auto name = e.path().filename().string();
        const auto file = e.path() / "SKILL.md";
        if (plugin_id(name) && fs::is_regular_file(file, ec) && within_root(plugin.dir, file))
          found[plugin.id + ":" + name] = file;
      }
    }
  return {found.begin(), found.end()};
}
static std::string skills_manifest(const fs::path &root) {
  std::ostringstream out;
  out << "plugin-creator: Create, build and verify Plugin C/C++ or WebUI plugins; read this skill when asked "
         "to make a plugin.\n"
      << "miniweb-computer-use: Interact with, observe, and verify local HTML using the computer_use tool.\n";
  for (const auto &[name, path] : available_skills(root)) {
    std::string body = slurp(path, 4096), description;
    std::istringstream in(body);
    std::string line;
    while (std::getline(in, line))
      if (line.rfind("description:", 0) == 0) {
        description = trim(line.substr(12));
        break;
      }
    out << name << ": " << description << '\n';
  }
  return out.str();
}
class ReadSkillTool final : public ToolRuntime {
public:
  std::string name() const override { return "read_skill"; }
  std::string spec_json() const override {
    return one_arg_tool_spec(
        "read_skill",
        "Read an available project or user skill by name. The skill list is in the session context.", "name");
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    auto wanted = json_string_field(args, "name");
    if (!wanted)
      return {2, "ERROR: missing name"};
    if (*wanted == "miniweb-computer-use")
      return {0, std::string(codex_resource("miniweb-computer-use/SKILL.md"))};
    if (*wanted == "plugin-creator")
      return {0, std::string(codex_resource("plugin-creator/SKILL.md"))};
    for (const auto &[name, path] : available_skills(root))
      if (name == *wanted)
        return {0, slurp(path, 100000)};
    return {2, "ERROR: skill not found: " + *wanted};
  }
};
// Process-local history deliberately stores the user's working bytes, never Git HEAD.
class FileUndoHistory {
  struct Entry {
    fs::path root, path, resolved;
    bool existed;
    std::string before, after;
  };
  std::vector<Entry> entries;
  static constexpr size_t limit = 16 * 1024 * 1024;
  static bool read(const fs::path &path, std::string &bytes) {
    std::error_code ec;
    const auto size = fs::file_size(path, ec);
    if (ec || size > limit)
      return false;
    std::ifstream input(path, std::ios::binary);
    if (!input)
      return false;
    bytes.assign(std::istreambuf_iterator<char>(input), {});
    return !input.bad() && bytes.size() == size;
  }

public:
  ToolResult write(const fs::path &root, const fs::path &path, const std::string &content) {
    std::error_code ec;
    Entry entry{fs::weakly_canonical(root),
                fs::absolute(path).lexically_normal(),
                fs::weakly_canonical(path),
                false,
                {},
                content};
    if (content.size() > limit)
      return {2, "ERROR: undo supports files up to 16 MiB"};
    auto status = fs::symlink_status(path, ec);
    if (ec && ec != std::errc::no_such_file_or_directory)
      return {2, "ERROR: cannot inspect undo target"};
    if (fs::is_symlink(status))
      return {126, "DENIED: undo does not follow file symlinks"};
    entry.existed = fs::exists(status);
    if (entry.existed && (!fs::is_regular_file(status) || !read(path, entry.before)))
      return {2, "ERROR: cannot checkpoint file (must be readable and at most 16 MiB)"};
    std::string error;
    // Register before writing so even a partial write retains the original bytes.
    entries.push_back(std::move(entry));
    if (!write_all(path, content, error)) {
      auto &saved = entries.back();
      std::string actual;
      if (read(path, actual))
        saved.after = std::move(actual);
      return {2, "ERROR: " + error + "; original retained for /undo"};
    }
    size_t bytes = 0;
    for (const auto &saved : entries)
      bytes += saved.before.size() + saved.after.size();
    while (entries.size() > 1 && (entries.size() > 20 || bytes > 32 * 1024 * 1024)) {
      bytes -= entries.front().before.size() + entries.front().after.size();
      entries.erase(entries.begin());
    }
    return {0, "OK: wrote " + std::to_string(content.size()) + " bytes; /undo available"};
  }
  ToolResult undo(const fs::path &root) {
    if (entries.empty())
      return {0, "No file writes to undo in this process."};
    const auto &saved = entries.back();
    std::error_code ec;
    if (fs::weakly_canonical(root) != saved.root)
      return {2, "Latest checkpoint belongs to another workspace."};
    if (!within_root(root, saved.path) || sensitive_path(saved.path) ||
        fs::weakly_canonical(saved.path) != saved.resolved)
      return {126, "DENIED: checkpoint path changed or is protected"};
    auto status = fs::symlink_status(saved.path, ec);
    if (ec || !fs::is_regular_file(status) || fs::hard_link_count(saved.path, ec) != 1 || ec)
      return {126, "DENIED: checkpoint target is missing, linked or not a regular file"};
    std::string current;
    if (!read(saved.path, current) || current != saved.after)
      return {2, "Undo refused: file changed since the recorded write; your edits were preserved."};
    std::string error;
    if (saved.existed) {
      if (!write_all(saved.path, saved.before, error))
        return {2, "Undo failed: " + error};
    } else if (!fs::remove(saved.path, ec) || ec)
      return {2, "Undo failed: cannot remove created file"};
    const auto name = saved.path.filename().string();
    entries.pop_back();
    return {0, "Undid write_file: " + name};
  }
};
static FileUndoHistory file_undo;
class WriteFileTool final : public ToolRuntime {
public:
  std::string name() const override { return "write_file"; }
  bool mutates() const override { return true; }
  std::string spec_json() const override {
    return R"({"type":"function","name":"write_file","description":"Replace a text file inside the workspace with complete contents.","parameters":{"type":"object","properties":{"path":{"type":"string"},"content":{"type":"string"}},"required":["path","content"],"additionalProperties":false},"strict":true})";
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    auto p = json_string_field(args, "path");
    auto c = json_string_field(args, "content");
    if (!p || !c)
      return {2, "ERROR: missing path/content"};
    fs::path t = root / *p;
    if (!within_root(root, t) || sensitive_path(t))
      return {2, "ERROR: path is outside the granted workspace or protected"};
    std::error_code ec;
    if (fs::exists(t, ec) && fs::is_regular_file(t, ec) && fs::hard_link_count(t, ec) > 1)
      return {126, "DENIED: hardlinked target may modify an external file"};
    if (ec)
      return {126, "DENIED: cannot inspect target: " + ec.message()};
    return file_undo.write(root, t, *c);
  }
};
// A prompt-level policy cannot restrict a shell. The launcher must establish an
// OS boundary, and must refuse restricted execution if that boundary is absent.
static std::optional<std::string> restricted_shell_command(const fs::path &root, const std::string &command,
                                                           SandboxMode mode) {
  if (mode != SandboxMode::DangerFullAccess && !execution.unsafe && !sandbox_available())
    return {};
  return cd_prefix(root) + command;
}
class ShellTool final : public ToolRuntime {
public:
  std::string name() const override { return "shell"; }
  bool mutates() const override { return true; }
  bool is_shell() const override { return true; }
  std::string spec_json() const override {
    return one_arg_tool_spec(
        "shell",
        "Run a shell command for search, builds, tests and project commands. Prefer git_read/git_write for "
        "repository operations and apply_patch for edits; these work without a system git executable.",
        "command");
  }
  ToolResult execute(const std::string &args, const fs::path &root, SandboxMode mode,
                     const std::function<void()> &tick, bool watch) override {
    return run_interruptible(args, root, mode, tick, watch);
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    return run_interruptible(args, root, SandboxMode::WorkspaceWrite, {}, false);
  }
  ToolResult run_interruptible(const std::string &args, const fs::path &root, SandboxMode mode,
                               const std::function<void()> &on_tick, bool watch_escape) {
    auto c = json_string_field(args, "command");
    if (!c)
      return {2, "ERROR: missing command"};
    auto command = restricted_shell_command(root, *c, mode);
    if (!command)
      return {126, "DENIED: OS shell sandbox unavailable; choose danger-full-access explicitly only if you "
                   "trust the command"};
    auto r = run_capture_interruptible(*command, 200000, on_tick, watch_escape,
                                       ProcessPolicy::tool(root, mode == SandboxMode::WorkspaceWrite,
                                                           mode == SandboxMode::DangerFullAccess));
    return {r.exit_code, "exit_code=" + std::to_string(r.exit_code) + "\n" + r.output};
  }
};
static ToolResult run_libgit_tool(const std::string &, const std::string &, const fs::path &, bool,
                                  SandboxMode, const std::function<void()> & = {}, bool = false);
class ApplyPatchTool final : public ToolRuntime {
public:
  std::string name() const override { return "apply_patch"; }
  bool mutates() const override { return true; }
  std::string spec_json() const override {
    return one_arg_tool_spec("apply_patch",
                             "Apply a raw Git unified diff to workspace files. Start each file with diff "
                             "--git a/path b/path and use numbered @@ -old,count +new,count @@ hunks with "
                             "exact context. Omit Markdown fences and Begin Patch wrappers.",
                             "patch");
  }
  ToolResult execute(const std::string &args, const fs::path &root, SandboxMode mode,
                     const std::function<void()> &tick, bool watch) override {
    return run_with_policy(args, root, mode, tick, watch);
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    return run_with_policy(args, root, SandboxMode::WorkspaceWrite);
  }
  ToolResult run_with_policy(const std::string &args, const fs::path &root, SandboxMode mode,
                             const std::function<void()> &tick = {}, bool watch = false) {
    auto patch = json_string_field(args, "patch");
    if (!patch)
      return {2, "ERROR: missing patch"};
    return run_libgit_tool("apply_patch", args, root, true, mode, tick, watch);
  }
};
