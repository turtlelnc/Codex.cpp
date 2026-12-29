CliSession::Action CliSession::provider_command(const std::string &token, const std::string &args) {
  if (token == "/provider") {
    std::string selected = args;
    const std::vector<std::string> names = {"codex", "openai", "deepseek", "custom"};
    if (selected.empty()) {
      say("Current provider: " + opt.provider +
          "\nTo list, add or select saved providers, start codex-cpp --ui tui and enter /provider, or use "
          "WebUI > Settings > Providers." +
          std::string("\nUsage: /provider codex|openai|deepseek|custom. Custom uses the initial CLI "
                      "configuration or CODEX_CPP_BASE_URL, CODEX_CPP_MODEL and CODEX_CPP_API_KEY_ENV. "
                      "Supply saved keys through the masked provider form."));
      return Action::Handled;
    }
    if (std::find(names.begin(), names.end(), selected) == names.end()) {
      say("Unknown provider. Choose codex, openai, deepseek or custom.", true);
      return Action::Handled;
    }
    if (selected == opt.provider) {
      say("Provider already set to " + selected);
      return Action::Handled;
    }
    Options next;
    auto prior = provider_profiles.find(selected);
    if (prior != provider_profiles.end())
      next = prior->second.options;
    else {
      next.provider = selected;
      std::string error;
      if (!configure_provider(next, error)) {
        say(error, true);
        return Action::Handled;
      }
    }
    // Cache only after validation; never carry one provider's credentials to another.
    opt.model = api.model;
    opt.reasoning_effort = api.reasoning_effort;
    const std::string next_key =
        prior != provider_profiles.end() ? prior->second.key : getenv_or(next.api_key_env.c_str());
    const std::string next_id = prior != provider_profiles.end() ? prior->second.id : "cli";
    provider_profiles[opt.provider] = {opt, api.api_key, active_provider};
    active_provider = next_id;
    opt.provider = next.provider;
    opt.base_url = next.base_url;
    opt.model = next.model;
    opt.reasoning_effort = next.reasoning_effort;
    opt.api_style = next.api_style;
    opt.api_key_env = next.api_key_env;
    opt.no_api_key = next.no_api_key;
    api = ApiClient{};
    api.base_url = opt.base_url;
    api.model = opt.model;
    api.style = opt.api_style;
    api.reasoning_effort = opt.reasoning_effort;
    api.no_api_key = opt.no_api_key;
    api.api_key = opt.no_api_key ? "" : next_key;
    api.chatgpt_auth = opt.provider == "codex";
    api.wait_quota = api.chatgpt_auth && opt.wait_quota;
    while (!api.base_url.empty() && api.base_url.back() == '/')
      api.base_url.pop_back();
    reset_provider_cache();
    if (tui) {
      tui->set_quota_brief("");
      tui->set_status_details("");
      tui->set_provider(opt.provider);
      tui->set_model(api.model, api.reasoning_effort);
      if (tui->pinned_status())
        tui->set_pinned_status(pin_text());
    }
    say("Provider set to " + opt.provider + " (" + api.model +
        "). Conversation retained; use /model to choose a model.");
    if (!api.chatgpt_auth && !api.no_api_key && api.api_key.empty())
      say("No API key configured. Set " + opt.api_key_env + " before starting the program.", true);
    return Action::Handled;
  }
  return Action::Unhandled;
}
