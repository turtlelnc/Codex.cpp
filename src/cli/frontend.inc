bool CliSession::start_frontend() {
  frontend->state = [this]() {
    const auto transcript = session.transcript.size() > 24000
                                ? session.transcript.substr(session.transcript.size() - 24000)
                                : session.transcript;
    return "{\"session_id\":\"" + json_escape(session.id) + "\",\"model\":\"" + json_escape(api.model) +
           "\",\"workspace\":\"" + json_escape(opt.root.string()) +
           "\",\"busy\":" + (frontend->busy ? "true" : "false") +
           ",\"isolated\":" + (execution.unsafe ? "false" : "true") + ",\"transcript\":\"" +
           json_escape(transcript) + "\",\"columns\":" + std::to_string(terminal_columns()) +
           ",\"rows\":" + std::to_string(terminal_rows() > 2 ? terminal_rows() - 2 : 0) + "}";
  };
  frontend->dispatch = [this](const std::string &method, const Json &params) -> std::string {
    if (method == "session.list") {
      std::string out = "[";
      for (const auto &id : session_ids(opt.root)) {
        if (out.size() > 1)
          out += ",";
        out += "\"" + json_escape(id) + "\"";
      }
      return out + "]";
    }
    if (method == "session.create" || method == "session.resume") {
      std::optional<std::string> id;
      if (method == "session.resume") {
        id = plugin_string(params, "id");
        if (id->empty())
          throw std::runtime_error("missing session id");
      }
      Session next;
      std::string why;
      if (!init_session(next, opt.root, opt.json, id, why, &session))
        throw std::runtime_error(why);
      session = std::move(next);
      if (isolated_tool)
        isolated_tool->permissions.set_session(session.id);
      frontend->actions.clear();
      frontend->steering.clear();
      conversation.project_memory = load_project_memory(opt.root);
      conversation.clear_draft();
      tui->reset_transcript();
      plugins.event("session.started", opt.root);
      return frontend->state();
    }
    if (method == "model.select") {
      const auto model = plugin_string(params, "model");
      if (model.empty() || model.size() > 128 || safe_terminal_text(model) != model)
        throw std::runtime_error("invalid model");
      const auto effort = plugin_string(params, "effort");
      if (!effort.empty() && effort != "none" && effort != "minimal" && effort != "low" &&
          effort != "medium" && effort != "high" && effort != "xhigh" && effort != "max" && effort != "ultra")
        throw std::runtime_error("invalid reasoning effort");
      api.model = model;
      api.reasoning_effort = effort;
      tui->set_model(api.model, api.reasoning_effort);
      return frontend->state();
    }
    if (method == "model.list") {
      std::string why;
      auto models = read_models(api, why);
      if (!models)
        throw std::runtime_error(why);
      std::string out = "[";
      for (const auto &model : *models) {
        if (out.size() > 1)
          out += ",";
        out += "\"" + json_escape(model.id) + "\"";
      }
      return out + "]";
    }
    const std::map<std::string, std::string> files = {
        {"fs.read", "read_file"}, {"fs.list", "list_dir"}, {"fs.write", "write_file"}};
    auto file = files.find(method);
    if (file != files.end()) {
      FunctionCall call{file->second, random_id("frontend"), json_dump(params)};
      auto result =
          router.invoke(call, opt.root, opt.policy, session,
                        [&](const std::string &text) -> std::optional<bool> { return tui->approval(text); });
      if (result.exit_code)
        throw std::runtime_error(result.output);
      return "{\"text\":\"" + json_escape(result.output.substr(0, 40000)) +
             "\",\"truncated\":" + (result.output.size() > 40000 ? "true" : "false") + "}";
    }
    throw std::runtime_error("method not available to frontend");
  };
  const auto plugin = plugins.find(opt.frontend);
  if (!frontend->start(*plugin)) {
    std::cerr << frontend->error << '\n';
    return false;
  }
  session_observer = [this](const std::string &payload) {
    if (frontend && frontend->active)
      frontend->event("runtime", payload);
  };
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
  while (frontend->active && !frontend->initialized && std::chrono::steady_clock::now() < deadline)
    frontend->pump(50);
  if (!frontend->initialized) {
    std::cerr << "Frontend handshake failed: " << frontend->error << '\n';
    return false;
  }
  return true;
}
