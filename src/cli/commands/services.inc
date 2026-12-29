CliSession::Action CliSession::services_command(const std::string &token, const std::string &args) {
  if (token == "/web") {
    try {
      if (args == "stop") {
        local_web.stop();
        if (local_web.paused) {
          std::string why;
          Session refreshed;
          if (init_session(refreshed, opt.root, opt.json, session.id, why, &session))
            session = std::move(refreshed);
          else
            throw std::runtime_error(why);
          conversation.project_memory = load_project_memory(opt.root);
          local_web.paused = false;
        }
        say("Web service stopped; terminal session reloaded.");
      } else if (args == "status")
        say(local_web.running() ? local_web.url : "Web service stopped");
      else if (args.empty() || args == "start" || args == "open") {
        const std::string notice = local_web.start(opt, args != "start");
        session.release_lock();
        say(notice);
      } else
        say("Usage: /web [start|open|status|stop]", true);
    } catch (const std::exception &e) {
      say(e.what(), true);
    }
    return Action::Handled;
  }
  if (token == "/update") {
    try {
      auto words = split_words(args);
      if (words.empty() || words[0] == "status")
        say(update_job.report());
      else if ((words[0] == "check" || words[0] == "download") && words.size() <= 2)
        say(update_job.start(words.size() == 2 ? words[1] : "latest", words[0] == "download"));
      else if (words[0] == "install" && words.size() == 1) {
        if (local_web.running())
          throw std::runtime_error("Use /web stop before installing an update");
        auto info = updater::status();
        if (plugin_string(info, "status") != "ready")
          throw std::runtime_error("No verified update ready");
        const auto question = "Install " + plugin_string(info, "tag") + " (" +
                              plugin_text(info, "sha256").substr(0, 12) +
                              ") and exit? Backup and portable data are retained.";
        bool confirmed =
            tui ? tui->choose(question, {"Cancel", "Install and exit"}) == 1 : approve(question, false);
        if (confirmed) {
          updater::schedule(false);
          say("Installer scheduled; exiting to release files and data locks.");
          return Action::Quit;
        }
      } else
        say("Usage: /update check|download [TAG] | status | install", true);
    } catch (const std::exception &e) {
      say(e.what(), true);
    }
    return Action::Handled;
  }
  return Action::Unhandled;
}
