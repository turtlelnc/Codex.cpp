static bool configure_provider(Options &opt, std::string &error) {
  if (opt.provider == "codex") {
    if (opt.model.empty())
      opt.model = "gpt-5.6-sol";
    opt.api_style = ApiStyle::Responses;
  } else if (opt.provider == "openai") {
    if (opt.base_url.empty())
      opt.base_url = getenv_or("OPENAI_BASE_URL", "https://api.openai.com");
    if (opt.model.empty())
      opt.model = getenv_or("OPENAI_MODEL", "gpt-5.6-sol");
    if (opt.api_key_env.empty())
      opt.api_key_env = "OPENAI_API_KEY";
    // Explicit --api still wins only when provider=custom; OpenAI preset uses Responses.
    opt.api_style = ApiStyle::Responses;
  } else if (opt.provider == "deepseek") {
    if (opt.base_url.empty())
      opt.base_url = getenv_or("DEEPSEEK_BASE_URL", "https://api.deepseek.com");
    if (opt.model.empty())
      opt.model = getenv_or("DEEPSEEK_MODEL", "deepseek-flash");
    if (opt.api_key_env.empty())
      opt.api_key_env = "DEEPSEEK_API_KEY";
    opt.api_style = ApiStyle::ChatCompletions;
  } else if (opt.provider == "custom") {
    if (opt.base_url.empty())
      opt.base_url = getenv_or("CODEX_CPP_BASE_URL");
    if (opt.model.empty())
      opt.model = getenv_or("CODEX_CPP_MODEL");
    if (opt.api_key_env.empty())
      opt.api_key_env = getenv_or("CODEX_CPP_API_KEY_ENV", "OPENAI_API_KEY");
    if (opt.base_url.empty() || opt.model.empty()) {
      error = "custom provider requires --base-url and --model (or CODEX_CPP_* env vars)";
      return false;
    }
  } else {
    error = "invalid provider: " + opt.provider;
    return false;
  }
  return true;
}
static void print_plain_banner(const Options &opt, const ApiClient &api) {
  std::cout << "codex-cpp  plain terminal mode\n"
            << "workspace: " << opt.root << "\n"
            << "provider:  " << opt.provider << " / " << api_style_name(api.style) << " / " << api.model
            << "\n"
            << "sandbox:   " << sandbox_name(opt.policy.sandbox) << "\n"
            << "type /help for commands\n\n";
}
