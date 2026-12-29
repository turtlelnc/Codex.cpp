CliSession::Action CliSession::plugins_command(const std::string &token, const std::string &args) {
  if (token == "/plugin-permissions") {
    try {
      if (!isolated_tool)
        say("Enable an isolated plugin to manage its permissions.");
      else {
        isolated_tool->permissions.set_session(session.id);
        say(isolated_tool->permissions.manage(args));
      }
    } catch (const std::exception &e) {
      say(e.what(), true);
    }
    return Action::Handled;
  }
  if (token == "/plugin") {
    std::string report;
    for (const auto &service : plugin_runtime().inspect())
      report += service.name + " -> " + service.owner + "\n";
    say(report);
    return Action::Handled;
  }
  if (token == "/plugins") {
    const auto space = args.find(' ');
    const auto action = args.substr(0, space);
    const auto value = space == std::string::npos ? std::string() : trim(args.substr(space + 1));
    if (args.empty() || action == "list")
      say(plugins.list() + "\n/plugins info ID | install PATH | update PATH | check PATH | enable ID | "
                           "disable ID | config ID KEY VALUE | reset ID KEY | open ID | uninstall ID");
    else if (action == "info")
      say(plugins.describe(value));
    else if ((action == "install" || action == "update") && !value.empty())
      say(plugins.install(fs::absolute(value), action == "update"));
    else if (action == "check" && !value.empty()) {
      std::string error;
      auto p = PluginRegistry::read(fs::absolute(value), error);
      say(p ? "Valid plugin API 1: " + p->id + " " + p->version : error, !p);
    } else if ((action == "enable" || action == "disable") && plugin_id(value)) {
      std::string error;
      const bool ok = plugins.set_enabled(value, action == "enable", error);
      say(ok ? "Saved. Restart to apply. Enabled MCP plugins may run local programs." : error, !ok);
    } else if (action == "config" || action == "reset") {
      auto words = split_words(value);
      if (words.size() < 2)
        say("Usage: /plugins config ID KEY VALUE | reset ID KEY", true);
      else {
        std::string error;
        std::optional<std::string> setting;
        if (action == "config") {
          const auto first = value.find_first_of(" \t"), key = value.find_first_not_of(" \t", first),
                     last = value.find_first_of(" \t", key);
          if (last == std::string::npos) {
            say("Missing value.", true);
            return Action::Handled;
          }
          setting = trim(value.substr(last));
        }
        const bool ok = plugins.config(words[0], words[1], setting, error);
        say(ok ? "Configuration saved. Restart to apply." : error, !ok);
      }
    } else if (action == "uninstall")
      say(plugins.uninstall(value));
    else if (action == "open") {
      auto p = plugins.find(value);
      if (!p || !p->enabled)
        say("Plugin is not active.", true);
      else if (!tui)
        say(plugins.describe(value));
      else {
        std::vector<std::string> options;
        for (const auto &c : p->commands)
          options.push_back(c.name + "  " + c.description);
        const int choice = tui->plugin_menu(value, options);
        if (choice >= 0)
          run_turn(plugins.expand(p->commands[static_cast<size_t>(choice)].name, ""));
      }
    } else
      say("Unknown plugin action. Use /plugins for available actions.", true);
    return Action::Handled;
  }
  if (auto prompt = plugins.expand(token, args); !prompt.empty()) {
    run_turn(prompt);
    return Action::Handled;
  }
  if (token == "/skills") {
    const auto list = skills_manifest(opt.root);
    say(list.empty() ? "No skills found in .agents/skills or ~/.codex/skills." : list);
    return Action::Handled;
  }
  if (token == "/mcp") {
    say(mcp_report.empty() ? "No MCP servers configured. Use --mcp-config PATH or ~/.codex-cpp/mcp.json."
                           : mcp_report);
    return Action::Handled;
  }
  return Action::Unhandled;
}
