// MCP stdio transport (2025-11-25 handshake). Only explicitly configured,
// user-owned servers are launched. stdout is reserved for JSON-RPC frames.
class McpServer {
public:
  std::string name;
  ManagedProcess process;
  int next_id = 1;
  std::string buffered;
  ProcessPolicy policy;
  explicit McpServer(std::string n) : name(std::move(n)) { policy.role = ProcessRole::Extension; }
  void stop() { process.stop(); }
  bool start(const std::vector<std::string> &command, const fs::path &cwd, std::string &error) {
    policy.workspace = cwd;
    if (!process.start(command, policy, error, false))
      return false;
    auto initialized = request("initialize",
                               "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{},\"clientInfo\":{"
                               "\"name\":\"codex-cpp\",\"version\":\"1\"}}",
                               error, 10);
    auto version = initialized ? initialized->get("protocolVersion") : nullptr;
    if (!version || (version->str() != "2025-11-25" && version->str() != "2025-06-18" &&
                     version->str() != "2025-03-26")) {
      if (error.empty())
        error = "unsupported MCP initialization";
      stop();
      return false;
    }
    if (!send("{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n", error, 5)) {
      stop();
      return false;
    }
    return true;
  }
  bool send(const std::string &frame, std::string &error, int timeout) {
    return process.send(frame, error, timeout);
  }
  std::optional<Json> request(const std::string &method, const std::string &params, std::string &error,
                              int timeout = 120, const std::function<void()> &on_tick = {},
                              bool watch_escape = false) {
    TerminalInputScope terminal_scope(watch_escape);
    const int id = next_id++;
    const auto frame = "{\"jsonrpc\":\"2.0\",\"id\":" + std::to_string(id) + ",\"method\":\"" +
                       json_escape(method) + "\",\"params\":" + params + "}\n";
    if (!send(frame, error, 5))
      return {};
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(timeout);
    auto tick = std::chrono::steady_clock::now();
    for (;;) {
      const auto newline = buffered.find('\n');
      if (buffered.size() > 1'000'000) {
        error = "MCP frame exceeds 1 MB";
        stop();
        return {};
      }
      if (newline != std::string::npos) {
        auto message = parse_json(buffered.substr(0, newline));
        buffered.erase(0, newline + 1);
        if (!message) {
          error = "invalid MCP JSON-RPC frame";
          stop();
          return {};
        }
        const auto mid = message->get("id");
        if (!mid || mid->value != std::to_string(id))
          continue;
        if (auto failure = message->get("error")) {
          error = "MCP error: " + plugin_string(*failure, "message");
          return {};
        }
        auto result = message->get("result");
        if (!result || result->kind != Json::Object) {
          error = "MCP response has no result";
          return {};
        }
        return *result;
      }
#if !defined(_WIN32)
      if (tui_interrupt_requested) {
        error = "Interrupted by Esc";
        stop();
        return {};
      }
#endif
      if (watch_escape && busy_input && busy_input("", 0)) {
        error = "Interrupted by Esc";
        stop();
        return {};
      }
      char bytes[4096];
      const int n = process.receive(bytes, sizeof bytes, 100);
      if (n < 0) {
        error = "MCP server closed output";
        return {};
      }
      if (n > 0)
        buffered.append(bytes, static_cast<size_t>(n));
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        error = "MCP request timed out";
        stop();
        return {};
      }
      if (on_tick && now - tick >= std::chrono::seconds(1)) {
        on_tick();
        tick = now;
      }
    }
  }
};
class McpTool final : public ToolRuntime {
  std::shared_ptr<McpServer> server_;
  std::string name_, remote_, schema_;

public:
  McpTool(std::shared_ptr<McpServer> server, std::string name, std::string remote, std::string description,
          const Json &schema)
      : server_(std::move(server)), name_(std::move(name)), remote_(std::move(remote)) {
    schema_ = "{\"type\":\"function\",\"name\":\"" + json_escape(name_) + "\",\"description\":\"" +
              json_escape(description) + "\",\"parameters\":" + json_dump(schema) + "}";
  }
  std::string name() const override { return name_; }
  std::string spec_json() const override { return schema_; }
  bool mutates() const override { return true; } // unknown external tools need approval
  ToolResult run(const std::string &args, const fs::path &root) override {
    return run_with_ui(args, root, {}, false);
  }
  ToolResult run_with_ui(const std::string &args, const fs::path &, const std::function<void()> &on_tick,
                         bool watch_escape) override {
    auto parsed = parse_json(args);
    if (!parsed || parsed->kind != Json::Object)
      return {2, "ERROR: invalid MCP tool arguments"};
    std::string err;
    auto result = server_->request(
        "tools/call", "{\"name\":\"" + json_escape(remote_) + "\",\"arguments\":" + json_dump(*parsed) + "}",
        err, 120, on_tick, watch_escape);
    if (!result)
      return {err == "Interrupted by Esc" ? 130 : 2, "ERROR: " + err};
    std::ostringstream out;
    std::vector<std::string> images;
    if (auto content = result->get("content"); content && content->kind == Json::Array)
      for (const auto &part : content->items) {
        auto type = part.get("type"), text = part.get("text");
        if (type && type->str() == "text" && text && text->kind == Json::String)
          out << text->value << '\n';
        else if (type && type->str() == "image") {
          auto data = part.get("data"), mime = part.get("mimeType");
          if (!data || !mime || data->kind != Json::String || data->value.empty() ||
              data->value.size() > 11'000'000 || images.size() >= 4 ||
              (mime->str() != "image/png" && mime->str() != "image/jpeg" && mime->str() != "image/webp" &&
               mime->str() != "image/gif") ||
              data->value.find_first_not_of(
                  "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=") != std::string::npos)
            return {2, "ERROR: unsupported or oversized MCP image"};
          images.push_back("data:" + mime->str() + ";base64," + data->value);
          out << "[MCP image forwarded to model]\n";
        } else if (type)
          out << "[MCP content type: " << type->str() << "]\n";
      }
    if (auto structured = result->get("structuredContent"))
      out << json_dump(*structured) << '\n';
    const auto is_error = result->get("isError");
    return {is_error && is_error->value == "true" ? 1 : 0, out.str(), std::move(images)};
  }
};
static std::string load_mcp_tools(const fs::path &config, const fs::path &root, ToolRouter &router,
                                  std::vector<std::shared_ptr<McpServer>> &servers,
                                  const std::string &prefix = "", const fs::path &plugin_dir = {}) {
  if (config.empty() || !fs::exists(config))
    return "";
  auto doc = parse_json(slurp(config, 2'000'000));
  const Json *definitions = doc ? doc->get("mcpServers") : nullptr;
  if (!definitions || definitions->kind != Json::Object)
    return "MCP config needs a mcpServers object";
  std::ostringstream report;
  size_t count = 0;
  for (const auto &[name, entry] : definitions->fields) {
    if (++count > 16) {
      report << "MCP server limit reached\n";
      break;
    }
    auto executable = entry.get("command"), args = entry.get("args");
    if (!executable || executable->kind != Json::String || (args && args->kind != Json::Array)) {
      report << name << ": invalid command/args\n";
      continue;
    }
    std::vector<std::string> command = {executable->value};
    bool valid = true;
    if (args)
      for (const auto &a : args->items) {
        if (a.kind != Json::String) {
          valid = false;
          break;
        }
        command.push_back(a.value);
      }
    const size_t argument_count = command.size();
    const auto helpers = entry.get("executables");
    if (helpers) {
      if (helpers->kind != Json::Array || helpers->items.size() > 16)
        valid = false;
      else
        for (const auto &helper : helpers->items) {
          if (helper.kind != Json::String) {
            valid = false;
            break;
          }
          command.push_back(helper.value);
        }
    }
    if (!valid || argument_count > 64) {
      report << name << ": invalid arguments\n";
      continue;
    }
    if (!plugin_dir.empty())
      for (auto &arg : command)
        for (const auto &[key, value] : std::map<std::string, std::string>{{"${plugin}", plugin_dir.string()},
                                                                           {"${workspace}", root.string()}}) {
          size_t pos = 0;
          while ((pos = arg.find(key, pos)) != std::string::npos) {
            arg.replace(pos, key.size(), value);
            pos += value.size();
          }
        }
    if (!plugin_dir.empty()) {
      const auto owner = plugin_dir.filename().string();
      if (auto p = plugins.find(owner))
        for (auto &arg : command)
          for (const auto &[key, value] : p->settings) {
            const auto token = "${config." + key + "}";
            size_t pos = 0;
            while ((pos = arg.find(token, pos)) != std::string::npos) {
              arg.replace(pos, token.size(), value);
              pos += value.size();
            }
          }
    }
    auto server = std::make_shared<McpServer>(prefix + name);
    server->policy.reads.push_back(config.parent_path());
    std::string err;
    for (size_t i = argument_count; i < command.size(); ++i) {
      auto path = process_executable(command[i]);
      std::error_code ec;
      auto permissions = fs::status(path, ec).permissions();
      if (path.empty() || ec ||
          (permissions & (fs::perms::owner_exec | fs::perms::group_exec | fs::perms::others_exec)) ==
              fs::perms::none) {
        valid = false;
        break;
      }
      server->policy.reads.push_back(path);
    }
    command.resize(argument_count);
    if (!valid) {
      report << name << ": invalid executable dependency\n";
      continue;
    }
    if (!server->start(command, root, err)) {
      report << name << ": " << err << '\n';
      continue;
    }
    servers.push_back(server);
    std::optional<std::string> cursor;
    size_t total = 0;
    for (int page = 0; page < 20; ++page) {
      auto result = server->request("tools/list",
                                    cursor ? "{\"cursor\":\"" + json_escape(*cursor) + "\"}" : "{}", err, 10);
      if (!result) {
        report << name << ": " << err << '\n';
        break;
      }
      const Json *tools = result->get("tools");
      if (!tools || tools->kind != Json::Array) {
        report << name << ": invalid tools/list\n";
        break;
      }
      for (const auto &tool : tools->items) {
        auto remote = tool.get("name"), description = tool.get("description"),
             schema = tool.get("inputSchema");
        if (!remote || remote->kind != Json::String || !schema || schema->kind != Json::Object)
          continue;
        std::string label = "mcp__" + prefix + name + "__" + remote->value;
        if (label.size() > 64 ||
            label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                std::string::npos)
          continue;
        if (router.find(label)) {
          report << "Tool name conflict: " << label << '\n';
          continue;
        }
        router.add_dynamic(std::make_unique<McpTool>(server, label, remote->value,
                                                     description ? description->str() : "MCP tool", *schema));
        ++total;
      }
      auto next = result->get("nextCursor");
      if (!next || next->kind != Json::String || next->value.empty())
        break;
      cursor = next->value;
    }
    report << name << ": " << total << " tools\n";
  }
  return report.str();
}
