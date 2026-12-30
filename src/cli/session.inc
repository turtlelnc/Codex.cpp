class CliSession {
  Options &opt;
  std::string &err;
  char **argv;
  Session session;
  ToolRouter router;
  std::vector<std::shared_ptr<McpServer>> mcp_servers;
  std::string mcp_report;
  ApiClient api;
  std::optional<TuiRenderer> tui;
  std::unique_ptr<TeamConsole> team_console;
  LocalWebBridge local_web;
  updater::Background update_job;
  std::optional<FrontendBridge> frontend;
  TurnState conversation{opt.design};
  struct ProviderProfile {
    Options options;
    std::string key, id;
  };
  std::map<std::string, ProviderProfile> provider_profiles;
  std::string active_provider = "cli";
  isolated_plugin::ReadTool *isolated_tool = nullptr;

  std::vector<ModelInfo> model_catalog;
  bool catalog_loaded = false;
  std::string model_err;
  using QuotaResult = std::pair<std::optional<CodexQuota>, std::string>;
  std::future<QuotaResult> quota_job;
  std::string quota_brief, quota_report, quota_error, quota_updated;
  bool quota_status_visible = false, quota_tried = false;
  std::chrono::steady_clock::time_point quota_at{};
  std::vector<std::string> input_history;
  TurnRunner run_turn{opt, session, api, router, nullptr, tui, frontend, conversation, err, isolated_tool};

public:
  CliSession(Options &options, std::string &error, char **arguments)
      : opt(options), err(error), argv(arguments) {}
  CliSession(const CliSession &) = delete;
  CliSession &operator=(const CliSession &) = delete;
  int run(int argc, std::optional<isolated_plugin::ManifestModule> &isolated_manifest);

private:
  bool start_frontend();
  int interact();
  void say(const std::string &text, bool is_error = false);
  bool fresh_session();
  bool load_catalog(bool force);
  std::string pin_text();
  void accept_quota(QuotaResult result);
  void refresh_bar(bool allow_quota);
  void reset_provider_cache();
  enum class Action { Unhandled, Handled, Quit };
  Action dispatch(const std::string &token, const std::string &args);
  Action general_command(const std::string &token, const std::string &args);
  Action provider_command(const std::string &token, const std::string &args);
  Action status_command(const std::string &token, const std::string &args);
  Action services_command(const std::string &token, const std::string &args);
  Action plugins_command(const std::string &token, const std::string &args);
  Action model_command(const std::string &token, const std::string &args);
  Action preferences_command(const std::string &token, const std::string &args);
  Action sessions_command(const std::string &token, const std::string &args);
  Action workspace_command(const std::string &token, const std::string &args);
  Action display_command(const std::string &token, const std::string &args);
  Action account_command(const std::string &token, const std::string &args);
};

int CliSession::run(int argc, std::optional<isolated_plugin::ManifestModule> &isolated_manifest) {
  plugins.load();
  if (opt.session_backend != "jsonl") {
    if (opt.interactive || (opt.prompt.empty() && !opt.continue_turn) ||
        (opt.session_backend=="memory" && opt.resume)) {
      std::cerr << "Alternate stores require a one-shot task. Memory sessions cannot resume.\n";
      return 2;
    }
    if (opt.session_backend=="memory") session.store=std::make_shared<MemorySessionStore>();
#ifdef CODEX_SQLITE
    else session.store=std::make_shared<SqliteSessionStore>(project_session_root(opt.root)/"sessions.db");
#endif
  }
  if (!init_session(session, opt.root, opt.json, opt.resume, err)) {
    std::cerr << err << '\n';
    return 2;
  }
  conversation.project_memory = load_project_memory(opt.root);
  auto report = register_tools(router, opt, mcp_servers, isolated_manifest, isolated_tool);
  if (!report)
    return 2;
  mcp_report = std::move(*report);
  configure_api(api, opt);
  router.add_dynamic(std::make_unique<PreviewTool>());

  auto design_reviewer = std::make_unique<DesignReviewTool>(api);
  run_turn.design_review = design_reviewer.get();
  router.add_dynamic(std::move(design_reviewer));
  while (!api.base_url.empty() && api.base_url.back() == '/')
    api.base_url.pop_back();
  const bool interactive = opt.interactive || (opt.prompt.empty() && !opt.continue_turn);
  if (interactive && !opt.json) {
    bool explicit_provider = false;
    for (int i = 1; i < argc; ++i) {
      std::string arg = argv[i];
      if (arg == "--")
        break;
      if (std::set<std::string>{"--provider", "--base-url", "--model", "--api", "--api-key-env",
                                "--no-api-key"}
              .count(arg))
        explicit_provider = true;
    }
    if (!explicit_provider && getenv_or("CODEX_CPP_BASE_URL").empty() && getenv_or("CODEX_CPP_MODEL").empty())
      try {
        if (fs::exists(own_auth_path().parent_path() / "web-providers.json")) {
          native_web::App saved(opt.root, native_web::executable(argv[0]), own_auth_path().parent_path(), opt,
                                false);
          apply_settings_provider(saved, opt, api);
          active_provider = saved.active;
        } else if (opt.provider == "codex")
          active_provider = "codex";
      } catch (const std::exception &e) {
        std::cerr << "[settings] " << e.what() << '\n';
        return 2;
      }
  }
  bool use_tui = false;
  if (interactive && !opt.json) {
    const bool vt = enable_and_detect_vt();
    if (opt.ui_mode == UiMode::Tui && !vt) {
      std::cerr
          << "[ui] TUI requested but this terminal has no usable VT support; falling back to plain mode.\n";
    }
    use_tui = (opt.ui_mode == UiMode::Tui && vt) || (opt.ui_mode == UiMode::Auto && vt);
  }
#if !defined(_WIN32)
  if (use_tui || opt.wait_quota) {
    struct sigaction action{};
    action.sa_handler = request_tui_interrupt;
    sigemptyset(&action.sa_mask);
    action.sa_flags = 0; // wake blocking terminal reads for orderly cleanup
    sigaction(SIGINT, &action, nullptr);
    sigaction(SIGTERM, &action, nullptr);
  }
#endif
  if (interactive && !opt.json && use_tui) {
    tui.emplace(opt.root, opt.provider, api.model, sandbox_name(opt.policy.sandbox));
    tui->set_model(api.model, api.reasoning_effort);
    tui->render();
  } else if (interactive && !opt.json) {
    print_plain_banner(opt, api);
  }
  if (!opt.frontend.empty()) {
    auto plugin = plugins.find(opt.frontend);
    if (!tui || !plugin || !plugin->enabled || !plugin->manifest.get("frontend")) {
      std::cerr << "Frontend requires an active frontend plugin and a TTY.\n";
      return 2;
    }
    frontend.emplace(*tui);
  }
  plugins.display = [&](const std::string &id, const std::string &kind, const std::string &text) {
    if (tui) {
      tui->plugin_ui(id, kind, text);
      tui->render_idle();
    } else if (opt.json)
      std::cout << "{\"type\":\"plugin.ui\",\"plugin\":\"" << json_escape(id) << "\",\"kind\":\"" << kind
                << "\",\"text\":\"" << json_escape(text) << "\"}\n";
    else
      std::cout << "[" << id << " " << kind << "] " << safe_terminal_text(text) << '\n';
  };
  struct PluginDisplayScope {
    ~PluginDisplayScope() { plugins.display = {}; }
  } plugin_display_scope;
  plugins.event("session.started", opt.root);
  struct SessionExitNotice {
    Session &session;
    std::optional<TuiRenderer> &tui;
    std::optional<FrontendBridge> &frontend;
    bool enabled;
    ~SessionExitNotice() {
      session_observer = {};
      frontend.reset();
      tui.reset();
      if (enabled && (!session.transcript.empty() || !session.items.empty()) &&
          (session.lease && session.store->exists(session.events_path)))
        std::cout << "Session ID: " << session.id << '\n';
    }
  } exit_notice{session, tui, frontend, !opt.json};
  std::string first_prompt;
  if (!opt.prompt.empty()) {
    for (size_t i = 0; i < opt.prompt.size(); ++i) {
      if (i)
        first_prompt += ' ';
      first_prompt += opt.prompt[i];
    }
  }
  if (opt.images.size() > 4) {
    std::cerr << "Maximum four images per turn.\n";
    return 2;
  }
  for (const auto &image : opt.images) {
    const fs::path file = image.is_absolute() ? image : opt.root / image;
    auto url = image_data_url(file, err);
    if (!url) {
      std::cerr << "image " << file << ": " << err << '\n';
      return 2;
    }
    conversation.pending_images.emplace_back(file.string(), std::move(*url));
  }
  if (tui)
    tui->set_tick([&] { refresh_bar(true); });
  if (frontend && !start_frontend())
    return 2;
  if (opt.continue_turn) {
    const auto pending = session.pending_turn();
    if (pending.first.empty()) {
      std::cerr << "No unfinished turn.\n";
      return 2;
    }
    int rc = run_turn(pending.first, false, true);
    if (!interactive || rc != 0)
      return rc;
  } else if (opt.resume && !session.pending_turn().first.empty())
    std::cerr << "[session] unfinished turn available; use /continue or --resume " << session.id
              << " --continue\n";
  if (!first_prompt.empty()) {
    int rc = run_turn(first_prompt);
#if !defined(_WIN32)
    if (tui_interrupt_requested)
      return 130;
#endif
    if (!interactive || rc != 0)
      return rc;
  }
  if (!interactive)
    return 0;
  return interact();
}
#include "frontend.inc"
#include "status.inc"
#include "interactive.inc"
#include "commands/general.inc"
#include "commands/provider.inc"
#include "commands/status.inc"
#include "commands/services.inc"
#include "commands/plugins.inc"
#include "commands/model.inc"
#include "commands/preferences.inc"
#include "commands/sessions.inc"
#include "commands/workspace.inc"
#include "commands/display.inc"
#include "commands/account.inc"
