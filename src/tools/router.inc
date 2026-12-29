class ToolRouter {
  std::map<std::string, ToolRuntime *> by_name_;
  std::vector<std::unique_ptr<ToolRuntime>> owned_;

public:
  template <class T> void add() {
    auto p = std::make_unique<T>();
    by_name_[p->name()] = p.get();
    owned_.push_back(std::move(p));
  }
  void add_dynamic(std::unique_ptr<ToolRuntime> p) {
    if (by_name_.count(p->name()))
      return;
    by_name_[p->name()] = p.get();
    owned_.push_back(std::move(p));
  }
  ToolRuntime *find(const std::string &name) const {
    auto it = by_name_.find(name);
    return it == by_name_.end() ? nullptr : it->second;
  }
  std::string specs_json() const {
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < owned_.size(); ++i) {
      if (i)
        o << ',';
      o << owned_[i]->spec_json();
    }
    o << ']';
    return o.str();
  }
  std::string chat_specs_json() const {
    // Responses API uses {type,name,description,parameters,...}; Chat
    // Completions nests the function fields below "function".
    std::ostringstream o;
    o << '[';
    for (size_t i = 0; i < owned_.size(); ++i) {
      if (i)
        o << ',';
      auto spec = parse_json(owned_[i]->spec_json());
      const auto name = at(spec ? &*spec : nullptr, "name"),
                 desc = at(spec ? &*spec : nullptr, "description"),
                 params = at(spec ? &*spec : nullptr, "parameters");
      o << "{\"type\":\"function\",\"function\":{\"name\":\""
        << json_escape(name ? name->str() : owned_[i]->name()) << "\",\"description\":\""
        << json_escape(desc ? desc->str() : "")
        << "\",\"parameters\":" << (params && params->kind == Json::Object ? json_dump(*params) : "{}")
        << "}}";
    }
    o << ']';
    return o.str();
  }
  ToolResult invoke(const FunctionCall &call, const fs::path &root, const RuntimePolicy &policy,
                    const Session &session,
                    const std::function<std::optional<bool>(const std::string &)> &approval_ui = {},
                    const std::function<void()> &on_tick = {}, bool watch_escape = false) const {
    ToolRuntime *tool = find(call.name);
    if (!tool)
      return {2, "ERROR: unknown tool: " + call.name};
    if (tool->is_shell() && policy.sandbox == SandboxMode::WorkspaceWrite)
      if (auto risk = external_hardlink_risk(root))
        return {126, "DENIED: " + *risk};
    if (tool->is_shell() && policy.sandbox != SandboxMode::DangerFullAccess &&
        !restricted_shell_command(root, "true", policy.sandbox))
      return {126, "DENIED: OS shell sandbox unavailable; restricted shell cannot run here"};
    // The shell may run under the read-only OS sandbox for inspection.
    // Its mutating() marker is conservative for approval, not a reason to
    // suppress all shell commands before the OS policy sees them.
    if (tool->mutates() && !tool->is_shell() && !policy.can_write())
      return {126, "DENIED: mutation disabled by read-only policy"};
    bool need =
        tool->is_shell() ? policy.needs_shell_approval() : (tool->mutates() && policy.needs_write_approval());
    if (need) {
      session.emit(EventKind::ApprovalRequested,
                   "{\"tool\":\"" + json_escape(call.name) + "\",\"call_id\":\"" + json_escape(call.call_id) +
                       "\",\"arguments\":\"" + json_escape(call.arguments) + "\"}");
      const std::string approval_text = call.name + ": " + call.arguments;
      const bool ok =
          approval_ui ? approval_ui(approval_text).value_or(false) : approve(approval_text, false);
      session.emit(EventKind::ApprovalDecision, std::string("{\"approved\":") + (ok ? "true}" : "false}"));
      if (!ok)
        return {126, "DENIED by user"};
    }
    session.emit(EventKind::ToolStarted, "{\"tool\":\"" + json_escape(call.name) + "\",\"call_id\":\"" +
                                             json_escape(call.call_id) + "\"}");
    ToolResult r;
    try {
      auto result =
          plugin_call("tool.execute",
                      plugin_object({{"name", plugin_string(call.name)},
                                     {"arguments", plugin_string(call.arguments)},
                                     {"workspace", plugin_string(root.u8string())}}),
                      [&](const Json &request, const plugin::Emit &) {
                        if (plugin_text(request, "name") != call.name ||
                            plugin_text(request, "workspace") != root.u8string() ||
                            plugin_text(request, "arguments") != call.arguments)
                          throw std::runtime_error("Tool identity/arguments changed after approval");
                        auto output =
                            tool->execute(call.arguments, root, policy.sandbox, on_tick, watch_escape);
                        Json images;
                        images.kind = Json::Array;
                        for (const auto &image : output.images)
                          images.items.push_back(plugin_string(image));
                        return plugin_object({{"exit_code", plugin_number(output.exit_code)},
                                              {"output", plugin_string(output.output)},
                                              {"images", images}});
                      });
      r.exit_code = plugin_integer(result, "exit_code");
      r.output = plugin_text(result, "output");
      if (auto images = result.get("images"); images && images->kind == Json::Array)
        for (const auto &image : images->items)
          if (image.kind == Json::String)
            r.images.push_back(image.str());
    } catch (const std::exception &e) {
      r = {2, std::string("Plugin tool failure: ") + e.what()};
    }
    session.emit(EventKind::ToolCompleted, "{\"tool\":\"" + json_escape(call.name) + "\",\"call_id\":\"" +
                                               json_escape(call.call_id) +
                                               "\",\"exit_code\":" + std::to_string(r.exit_code) + "}");
    return r;
  }
};
