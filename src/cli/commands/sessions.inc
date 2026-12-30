CliSession::Action CliSession::sessions_command(const std::string &token, const std::string &args) {
  if (token == "/rename") {
    if (args.empty()) {
      say("Usage: /rename NAME");
      return Action::Handled;
    }
    std::string local_err;
    if (!write_session_name(session, args, local_err)) {
      say(local_err, true);
      return Action::Handled;
    }
    if (tui)
      tui->set_thread_name(args);
    say("Thread renamed to " + args);
    return Action::Handled;
  }
  if (token == "/new" || token == "/clear" || token == "/clear(new)") {
    if (fresh_session())
      say("Started a new chat: " + session.id);
    return Action::Handled;
  }
  if (token == "/resume") {
    std::string id = args;
    if (id.empty() && tui) {
      auto ids = session_ids(opt.root);
      if (ids.empty()) {
        say("No saved sessions.");
        return Action::Handled;
      }
      int c = tui->choose("Resume a saved chat", ids, 0);
      if (c < 0)
        return Action::Handled;
      id = ids[static_cast<size_t>(c)];
    }
    if (id.empty()) {
      say("Usage: /resume SESSION_ID");
      return Action::Handled;
    }
    Session resumed;
    std::string local_err;
    if (!init_session(resumed, opt.root, opt.json, id, local_err, &session)) {
      say(local_err, true);
      return Action::Handled;
    }
    session = std::move(resumed);
    if (isolated_tool)
      isolated_tool->permissions.set_session(session.id);
    conversation.project_memory = load_project_memory(opt.root);
    conversation.clear_draft();
    if (tui) {
      tui->set_thread_name("");
      tui->reset_transcript();
    }
    say("Resumed " + id + " (" + std::to_string(session.transcript.size()) + " transcript bytes)");
    return Action::Handled;
  }
  if (token == "/fork") {
    const std::string old = session.id;
    const auto prior_items = session.items;
    Session forked;
    std::string local_err;
    if (!init_session(forked, opt.root, opt.json, std::nullopt, local_err)) {
      say(local_err, true);
      return Action::Handled;
    }
    std::error_code copy_error;
    if (fs::exists(session.items_path))
      fs::copy_file(session.items_path, forked.items_path, fs::copy_options::overwrite_existing, copy_error);
    if (copy_error) {
      say("Could not fork full session journal: " + copy_error.message(), true);
      return Action::Handled;
    }
    forked.items = prior_items;
    forked.estimated_tokens = session.estimated_tokens;
    if (fs::exists(session.transcript_path))
      fs::copy_file(session.transcript_path, forked.transcript_path, fs::copy_options::overwrite_existing,
                    copy_error);
    if (copy_error) {
      say("Could not copy full session transcript: " + copy_error.message(), true);
      return Action::Handled;
    }
    forked.transcript = transcript_tail(forked.transcript_path);
    forked.append_transcript("\n[forked session]\n");
    session = std::move(forked);
    if (isolated_tool)
      isolated_tool->permissions.set_session(session.id);
    conversation.project_memory = load_project_memory(opt.root);
    if (tui) {
      tui->set_thread_name("fork");
      tui->reset_transcript();
    }
    say("Forked " + old + " → " + session.id);
    return Action::Handled;
  }
  if (token == "/archive") {
    std::string local_err;
    if (!archive_session_files(session, local_err)) {
      say(local_err, true);
      return Action::Handled;
    }
    say("Archived session " + session.id);
    return Action::Quit;
  }
  if (token == "/delete") {
    bool ok = false;
    if (tui)
      ok = tui->choose("Permanently delete this session?", {"Cancel", "Delete permanently"}, 0) == 1;
    else
      ok = approve("permanently delete session " + session.id, false);
    if (!ok) {
      say("Delete cancelled.");
      return Action::Handled;
    }
    std::string local_err;
    if (!delete_session_files(session, local_err)) {
      say(local_err, true);
      return Action::Handled;
    }
    say("Deleted session " + session.id);
    return Action::Quit;
  }
  return Action::Unhandled;
}
