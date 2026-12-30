CliSession::Action CliSession::model_command(const std::string &token, const std::string &args) {
  if (token == "/login" || token == "/auth") {
    if (opt.provider != "codex") {
      say("Use --provider codex for ChatGPT subscription sign-in.", true);
      return Action::Handled;
    }
    if (token == "/login") {
      if (!args.empty() && args != "device") {
        say("Usage: /login [device]", true);
        return Action::Handled;
      }
      std::string login_error;
      bool ok;
      if (tui) {
        tui->render("waiting for device authorization...");
        tui->quiet_input(true);
        ok = own_device_login(login_error, [&](const std::string &notice) {
          tui->add_system(notice);
          tui->render("waiting for device authorization...");
        });
        tui->quiet_input(false);
      } else
        ok = own_device_login(login_error);
      say(ok ? "Signed in." : login_error, !ok);
    } else {
      auto auth = load_auth();
      say(auth ? "Signed in to ChatGPT (local credentials)." : "Not signed in.", !auth);
    }
    return Action::Handled;
  }
  if (token == "/model") {
    std::string model = api.model, effort = api.reasoning_effort;
    auto words = split_words(args);
    if (!words.empty() && words[0] == "refresh") {
      catalog_loaded = false;
      words.erase(words.begin());
    }
    auto find_model = [&](const std::string &id) -> const ModelInfo * {
      for (const auto &m : model_catalog)
        if (m.id == id)
          return &m;
      return nullptr;
    };
    auto efforts_for = [&](const std::string &id) {
      const ModelInfo *info = find_model(id);
      return info && !info->efforts.empty() ? info->efforts
                                            : std::vector<std::string>{"low", "medium", "high", "xhigh"};
    };
    auto valid_effort = [&](const std::string &id, const std::string &e) {
      if (e == "none")
        return true;
      const ModelInfo *info = find_model(id);
      if (info && !info->efforts.empty())
        return std::find(info->efforts.begin(), info->efforts.end(), e) != info->efforts.end();
      return e == "low" || e == "medium" || e == "high" || e == "xhigh" || e == "max" || e == "ultra";
    };
    auto shorten = [](std::string text, size_t n) {
      if (text.size() <= n)
        return text;
      while (n > 0 && (static_cast<unsigned char>(text[n]) & 0xC0) == 0x80)
        --n;
      return text.substr(0, n) + "…";
    };
    if (words.empty()) {
      const bool have = load_catalog(false);
      if (!tui) {
        std::ostringstream list;
        if (have)
          for (const auto &m : model_catalog) {
            list << m.id;
            if (!m.efforts.empty()) {
              list << "  [";
              for (size_t i = 0; i < m.efforts.size(); ++i)
                list << (i ? " " : "") << m.efforts[i];
              list << "]";
            }
            list << '\n';
          }
        else
          list << model_err << '\n';
        list << "Usage: /model MODEL [EFFORT] | /model EFFORT | /model refresh";
        say(list.str());
        return Action::Handled;
      }
      if (have) {
        std::vector<std::string> labels;
        size_t selected = 0;
        for (size_t i = 0; i < model_catalog.size(); ++i) {
          const auto &m = model_catalog[i];
          if (m.id == model)
            selected = i;
          labels.push_back(m.id + (m.id == api.model ? " (current)" : "") +
                           (m.description.empty() ? "" : "  " + shorten(m.description, 44)));
        }
        const int c = tui->choose("Choose model", labels, selected);
        if (c < 0)
          return Action::Handled;
        model = model_catalog[static_cast<size_t>(c)].id;
      } else
        say("Model list unavailable (" + model_err + "); changing effort only.", true);
      const ModelInfo *info = find_model(model);
      const auto efs = efforts_for(model);
      std::vector<std::string> labels;
      size_t selected = 0;
      for (size_t i = 0; i < efs.size(); ++i) {
        labels.push_back(efs[i] + (info && efs[i] == info->default_effort ? " (model default)" : ""));
        if (efs[i] == (model == api.model ? api.reasoning_effort : info ? info->default_effort : ""))
          selected = i;
      }
      labels.push_back("none (omit reasoning effort)");
      const int c = tui->choose("Choose reasoning effort for " + model, labels, selected);
      if (c < 0)
        return Action::Handled;
      effort = static_cast<size_t>(c) < efs.size() ? efs[static_cast<size_t>(c)] : "none";
    } else {
      bool only_effort = false;
      if (words.size() == 1) {
        const auto &w = words[0];
        only_effort = w == "none" || w == "low" || w == "medium" || w == "high" || w == "xhigh" ||
                      w == "max" || w == "ultra";
      }
      if (only_effort) {
        load_catalog(false);
        effort = words[0];
      } else {
        model = words[0];
        if (words.size() > 1) {
          load_catalog(false);
          effort = words[1];
        } else if (!effort.empty()) {
          load_catalog(false);
          if (!valid_effort(model, effort))
            effort.clear();
        }
      }
    }
    if (!effort.empty() && !valid_effort(model, effort)) {
      const auto efs = efforts_for(model);
      std::string known;
      for (const auto &e : efs)
        known += (known.empty() ? "" : ", ") + e;
      say("Invalid reasoning effort for " + model + ": " + effort + " (supported: " + known + ")", true);
      return Action::Handled;
    }
    if (effort == "none")
      effort.clear();
    api.model = model;
    api.reasoning_effort = effort;
    opt.model = model;
    opt.reasoning_effort = effort;
    if (tui)
      tui->set_model(model, effort);
    say("Model set to " + model + (effort.empty() ? "" : " (" + effort + ")"));
    return Action::Handled;
  }
  return Action::Unhandled;
}
