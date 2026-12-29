void CliSession::say(const std::string &text, bool is_error) {
  if (tui) {
    if (is_error)
      tui->add_error(text);
    else
      tui->add_system(text);
    tui->render();
  } else {
    std::cout << text;
    if (text.empty() || text.back() != '\n')
      std::cout << '\n';
  }
}
bool CliSession::fresh_session() {
  Session next;
  std::string local_err;
  if (!init_session(next, opt.root, opt.json, std::nullopt, local_err)) {
    say(local_err, true);
    return false;
  }
  session = std::move(next);
  if (isolated_tool)
    isolated_tool->permissions.set_session(session.id);
  conversation.project_memory = load_project_memory(opt.root);
  conversation.clear_draft();
  if (tui) {
    tui->set_thread_name("");
    tui->reset_transcript();
  }
  plugins.event("session.started", opt.root);
  return true;
}
CliSession::Action CliSession::dispatch(const std::string &token, const std::string &args) {
  // Registration order preserves the precedence of built-ins and plugin prompts.
  for (auto handler :
       {&CliSession::general_command, &CliSession::provider_command, &CliSession::status_command,
        &CliSession::services_command, &CliSession::plugins_command, &CliSession::model_command,
        &CliSession::preferences_command, &CliSession::sessions_command, &CliSession::workspace_command,
        &CliSession::display_command, &CliSession::account_command}) {
    auto action = (this->*handler)(token, args);
    if (action != Action::Unhandled)
      return action;
  }
  return Action::Unhandled;
}
int CliSession::interact() {
  for (;;) {
    std::string line;
    if (frontend && frontend->active) {
      while (frontend->active && !frontend->quit && frontend->actions.empty() && frontend->executions.empty())
        frontend->pump(50);
      if (frontend->quit)
        break;
      if (frontend->active && !frontend->executions.empty()) {
        auto request = std::move(frontend->executions.front());
        frontend->executions.erase(frontend->executions.begin());
        ToolResult result;
        {
          BusyInputScope scope(frontend, tui);
          FunctionCall call{"shell", random_id("frontend-exec"), json_dump(request.second)};
          result = router.invoke(
              call, opt.root, opt.policy, session,
              [&](const std::string &text) -> std::optional<bool> { return tui->approval(text); },
              [&]() { frontend->pump(); }, true);
        }
        frontend->reply(&request.first,
                        "{\"exit_code\":" + std::to_string(result.exit_code) + ",\"text\":\"" +
                            json_escape(result.output.substr(0, 40000)) +
                            "\",\"truncated\":" + (result.output.size() > 40000 ? "true" : "false") + "}");
        continue;
      }
      if (frontend->active && !frontend->actions.empty()) {
        line = frontend->actions.front().second;
        frontend->actions.erase(frontend->actions.begin());
        (void)run_turn(line);
        continue;
      }
      if (!frontend->switch_builtin) {
        std::cerr << frontend->error << '\n';
        return 3;
      }
    }
    if (frontend && frontend->quit)
      break;
    if (!opt.json && tui) {
      refresh_bar(false);
      line = tui->take_queued();
      if (line.empty())
        line = tui->read_line(input_history);
    } else {
      if (!opt.json)
        std::cout << "codex> " << std::flush;
      if (!std::getline(std::cin, line))
        break;
    }
#if !defined(_WIN32)
    if (tui_interrupt_requested)
      return 130;
#endif
    line = trim(line);
    if (line.empty())
      continue;
    if (input_history.empty() || input_history.back() != line)
      input_history.push_back(line);
    quota_status_visible = false;
    if (tui)
      tui->set_status_details("");
    std::string token = slash_command_token(line);
    std::string args = command_arguments(line);
    if (token != "/quit" && local_web.paused && !local_web.running()) {
      local_web.stop();
      std::string why;
      Session refreshed;
      if (!init_session(refreshed, opt.root, opt.json, session.id, why, &session)) {
        say("Cannot resume terminal session: " + why, true);
        continue;
      }
      session = std::move(refreshed);
      conversation.project_memory = load_project_memory(opt.root);
      local_web.paused = false;
      say("Web service ended; terminal session reloaded.");
    }
    if (local_web.running() && token != "/settings" && token != "/web" && token != "/quit" &&
        token != "/help" && token != "/status" && token != "/update") {
      say("WebUI is active; use it, or /web stop to resume terminal tasks.");
      continue;
    }
    if (token == "/tasks" || token == "/agents" || token == "/workflows" || token == "/checkpoints" ||
        (token == "/workflow" && args.empty())) {
      try {
        using namespace native_web;
        std::ostringstream out;
        if (token == "/tasks") {
          auto stream = session.store->open(session.events_path);
          std::string raw;
          std::deque<std::string> recent;
          while (std::getline(*stream, raw)) {
            if (raw.find("task.state") == std::string::npos)
              continue;
            auto event = parse_json(raw);
            if (!event || text(*event, "type") != "task.state")
              continue;
            auto info = field(*event, "payload");
            recent.push_back(text(*event, "timestamp") + " " + (text(info, "parent").empty() ? "" : "  > ") +
                             text(info, "agent") + " " + text(info, "status") + "  ~" +
                             field(info, "input_tokens").value + " in / " +
                             field(info, "output_tokens").value + " out");
            if (recent.size() > 50)
              recent.pop_front();
          }
          for (auto &row : recent)
            out << row << "\n";
        } else {
          auto home = own_auth_path().parent_path();
          auto config = field(load_preferences(home, opt.root), "agent_group");
          if (token == "/agents" && tui) {
            App app(opt.root, executable(argv[0]), home, opt, true);
            edit_agent_group(*tui, app);
            continue;
          }
          if (token == "/agents")
            out << RemoteTeamConsole::pretty(config);
          else {
            auto flows = field(config, "workflows");
            for (const auto &entry : flows.fields) {
              if (token == "/checkpoints") {
                auto path =
                    session.dir / (session.id + ".flow-" + digest(entry.first).substr(0, 16) + ".json");
                if (fs::exists(path)) {
                  auto saved = read_json(path);
                  out << entry.first << "  " << text(saved, "state") << "  "
                      << field(saved, "values").fields.size() << " steps\n";
                }
              } else
                out << entry.first << "  " << entry.second.items.size() << " steps\n";
            }
            out << "/workflow run NAME TASK  |  /workflow resume NAME";
          }
        }
        auto message = out.str().empty() ? "No tasks yet" : out.str();
        if (tui)
          RemoteTeamConsole::view(*tui, token, message);
        else
          say(message);
      } catch (const std::exception &e) {
        say(e.what(), true);
      }
      continue;
    }
    if (token == "/settings" || (token == "/provider" && args.empty() && tui)) {
      if (!tui) {
        say("Settings require TUI mode (--ui tui), or open WebUI. No model request was made.");
        continue;
      }
      const bool full_settings = token == "/settings";
      if (full_settings && !team_console)
        team_console = std::make_unique<TeamConsole>(argv[0]);
      const auto prior_id = active_provider;
      try {
        line = settings_console(*tui, opt, api, full_settings ? team_console.get() : nullptr,
                                native_web::executable(argv[0]), active_provider);
      } catch (const std::exception &e) {
        say(std::string("Settings: ") + e.what(), true);
        continue;
      }
      if (active_provider != prior_id)
        say("Provider set to " + opt.provider + " (" + api.model +
            "). Conversation retained; use /model to choose a model.");
      reset_provider_cache();
      tui->set_quota_brief("");
      tui->set_status_details("");
      if (tui->pinned_status())
        tui->set_pinned_status(pin_text());
      token = slash_command_token(line);
      args = command_arguments(line);
      if (line.empty())
        continue;
    }
    if (token == "/quit")
      break;
    const auto action = dispatch(token, args);
    if (action == Action::Quit)
      break;
    if (action == Action::Handled)
      continue;
    if (!token.empty() && !(token=="/workflow" && !args.empty())) {
      const SlashCommandDef *command = find_slash_command(token);
      const std::string message =
          command
              ? (std::string(command->name) +
                 " requires a Codex capability that this standalone C++ runtime does not currently provide.")
              : ("Unknown command: " + token);
      say(message, true);
      continue;
    }
    int rc = run_turn(line);
#if !defined(_WIN32)
    if (tui_interrupt_requested)
      return 130;
#endif
    if (rc != 0) {
      if (tui) {
        tui->add_error("turn failed with code " + std::to_string(rc));
        tui->render();
      } else {
        std::cout << "turn failed with code " << rc << '\n';
      }
    }
  }
  return 0;
}
