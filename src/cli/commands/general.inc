CliSession::Action CliSession::general_command(const std::string &token, const std::string &args) {
  if (token == "/help") {
    std::ostringstream h;
    for (const auto &command : slash_commands()) {
      const std::string name = command.name;
      if (name == "/sessions" || name == "/history" || name == "/quit")
        continue;
      h << name << "  " << command.description;
      h << '\n';
    }
    say(h.str());
    return Action::Handled;
  }
  if (token == "/history") {
    std::ostringstream h;
    for (size_t i = 0; i < input_history.size(); ++i)
      h << (i + 1) << ": " << input_history[i] << "\n";
    say(h.str().empty() ? "No input history." : h.str());
    return Action::Handled;
  }
  if (token == "/undo") {
    if (!args.empty()) {
      say("Usage: /undo", true);
      return Action::Handled;
    }
    if (!opt.policy.can_write()) {
      say("Undo is disabled under read-only policy.", true);
      return Action::Handled;
    }
    const auto result = file_undo.undo(opt.root);
    if (result.exit_code == 0)
      conversation.project_memory = load_project_memory(opt.root);
    say(result.output, result.exit_code != 0);
    return Action::Handled;
  }
  if (token == "/sessions") {
    auto ids = session_ids(opt.root);
    std::ostringstream out;
    for (const auto &id : ids)
      out << (id == session.id ? "› " : "  ") << id << '\n';
    say(out.str().empty() ? "No saved sessions." : out.str());
    return Action::Handled;
  }
  if (token == "/continue") {
    const auto pending = session.pending_turn();
    if (pending.first.empty())
      say("No unfinished turn.");
    else
      run_turn(pending.first, false, true);
    return Action::Handled;
  }
  if (token == "/memory") {
    const fs::path file = opt.root / "Memory.md";
    std::error_code ec;
    if (!within_root(opt.root, file)) {
      say("Memory.md escapes the workspace", true);
      return Action::Handled;
    }
    if (fs::exists(file, ec) && (!fs::is_regular_file(file, ec) || fs::file_size(file, ec) > 16384)) {
      say("Memory.md must be a text file of at most 16 KiB", true);
      return Action::Handled;
    }
    const std::string prior = fs::exists(file, ec) ? slurp(file, 16384) : "";
    if (args.empty()) {
      conversation.project_memory = prior;
      say(prior.empty() ? "No project memory. Use /memory TEXT to append a note." : prior);
      return Action::Handled;
    }
    if (!opt.policy.can_write()) {
      say("Memory is read-only under the current policy", true);
      return Action::Handled;
    }
    const std::string content = (prior.empty() ? "# Project memory\n" : prior) +
                                (prior.empty() || prior.back() == '\n' ? "" : "\n") + "- " + args + "\n";
    if (content.size() > 16384) {
      say("Memory.md is limited to 16 KiB; edit it to remove stale notes", true);
      return Action::Handled;
    }
    WriteFileTool writer;
    const auto result =
        writer.run("{\"path\":\"Memory.md\",\"content\":\"" + json_escape(content) + "\"}", opt.root);
    if (result.exit_code == 0)
      conversation.project_memory = content;
    say(result.output, result.exit_code != 0);
    return Action::Handled;
  }
  if (token == "/team") {
    if (!tui) {
      say("Team settings require TUI mode. Use --ui tui, or codex-cpp web and the Team button.");
      return Action::Handled;
    }
    if (!team_console)
      team_console = std::make_unique<TeamConsole>(argv[0]);
    team_console->open(*tui);
    return Action::Handled;
  }
  return Action::Unhandled;
}
