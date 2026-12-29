// ---------- tools ----------
struct ToolResult {
  int exit_code;
  std::string output;
  std::vector<std::string> images;
  ToolResult(int code = 0, std::string text = {}, std::vector<std::string> pictures = {})
      : exit_code(code), output(std::move(text)), images(std::move(pictures)) {}
};
class ToolRuntime {
public:
  virtual ~ToolRuntime() = default;
  virtual std::string name() const = 0;
  virtual std::string spec_json() const = 0;
  virtual bool mutates() const { return false; }
  virtual bool is_shell() const { return false; }
  virtual ToolResult run(const std::string &args, const fs::path &root) = 0;
  virtual ToolResult execute(const std::string &args, const fs::path &root, SandboxMode,
                             const std::function<void()> &tick, bool watch) {
    return run_with_ui(args, root, tick, watch);
  }
  virtual ToolResult run_with_ui(const std::string &args, const fs::path &root, const std::function<void()> &,
                                 bool) {
    return run(args, root);
  }
};
static std::string one_arg_tool_spec(const char *name, const char *description, const char *argument) {
  return std::string(R"({"type":"function","name":")") + name + R"(","description":")" + description +
         R"(","parameters":{"type":"object","properties":{")" + argument +
         R"(":{"type":"string"}},"required":[")" + argument +
         R"("],"additionalProperties":false},"strict":true})";
}
static ToolResult run_path_tool(const std::string &args, const fs::path &root,
                                std::string (*action)(const fs::path &)) {
  auto p = json_string_field(args, "path");
  if (!p)
    return {2, "ERROR: missing path"};
  fs::path t = root / *p;
  if (!within_root(root, t) || sensitive_path(t))
    return {2, "ERROR: path is outside the granted workspace or protected"};
  if (auto risk = external_hardlink_risk(root))
    return {126, "DENIED: " + *risk};
  return {0, action(t)};
}
class ReadFileTool final : public ToolRuntime {
public:
  std::string name() const override { return "read_file"; }
  std::string spec_json() const override {
    return one_arg_tool_spec("read_file", "Read a UTF-8/text file inside the workspace.", "path");
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    return run_path_tool(args, root, [](const fs::path &p) { return slurp(p); });
  }
};
class ListDirTool final : public ToolRuntime {
public:
  std::string name() const override { return "list_dir"; }
  std::string spec_json() const override {
    return one_arg_tool_spec("list_dir", "List one directory inside the workspace.", "path");
  }
  ToolResult run(const std::string &args, const fs::path &root) override {
    return run_path_tool(args, root, list_dir);
  }
};
