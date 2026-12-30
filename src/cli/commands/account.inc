CliSession::Action CliSession::account_command(const std::string &token, const std::string &args) {
  if (token == "/review") {
    std::string focus =
        args.empty()
            ? "Review the current workspace changes. Inspect the git diff, identify correctness or "
              "regression risks, and report concrete findings. Do not edit files unless explicitly asked."
            : "Review the current workspace changes with this focus: " + args;
    (void)run_turn(focus, true);
    return Action::Handled;
  }
  if (token == "/compact") {
    if (session.items.empty()) {
      say("Nothing to compact.");
      return Action::Handled;
    }
    if (tui)
      tui->render("working...");
    if (!compact_session(session, api, err))
      say(err.empty() ? "Compaction failed." : err, true);
    else
      say("Conversation compacted to " + std::to_string(session.context_bytes()) + " context bytes.");
    return Action::Handled;
  }
  if (token == "/title") {
    const std::string title = args.empty() ? "Codex C++" : safe_terminal_text(args);
    std::cout << "\x1b]0;" << title << "\x07" << std::flush;
    say("Terminal title set to " + title);
    return Action::Handled;
  }
  if (token == "/statusline") {
    if (args.empty()) {
      say("Usage: /statusline model,cwd[,thread,sandbox]  |  /statusline bar on|off");
      return Action::Handled;
    }
    if (args == "bar on" || args == "bar off") {
      if (tui)
        tui->set_bar_enabled(args == "bar on");
      say(args == "bar on" ? "Top bar enabled." : "Top bar hidden.");
      return Action::Handled;
    }
    std::string normalized = args;
    std::replace(normalized.begin(), normalized.end(), ',', ' ');
    auto items = split_words(normalized);
    if (tui)
      tui->set_statusline_items(items);
    say("Status line updated.");
    return Action::Handled;
  }
  if (token == "/logout") {
    if (opt.provider == "codex") {
      std::error_code ec;
      fs::remove(own_auth_path(), ec);
      say(ec ? "Could not remove local credentials." : "Signed out (local credentials removed).", bool(ec));
      return Action::Handled;
    }
    api.api_key.clear();
#if defined(_WIN32)
    if (!opt.api_key_env.empty())
      _putenv_s(opt.api_key_env.c_str(), "");
#else
    if (!opt.api_key_env.empty())
      unsetenv(opt.api_key_env.c_str());
#endif
    say("Cleared API credential from this process. Environment changes outside this process are "
        "unchanged.");
    return Action::Handled;
  }
  return Action::Unhandled;
}
