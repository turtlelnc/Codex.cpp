static int run_cli(int argc, char **argv, std::optional<isolated_plugin::ManifestModule> &isolated_manifest) {
  std::string err;
  auto parsed = parse_options(argc, argv, err);
  if (!parsed) {
    std::cerr << err << '\n';
    return 2;
  }
  Options opt = *parsed;
  session_store_override = opt.session_store;
  execution.initialize(opt.root);
  execution.unsafe = opt.unsafe_execution;
  if (execution.unsafe)
    std::cerr << "[UNSAFE] OS process isolation disabled for this run.\n";
  if (!opt.frontend.empty() && opt.policy.sandbox == SandboxMode::DangerFullAccess && !opt.unsafe_execution) {
    std::cerr << "--frontend with danger-full-access requires explicit --unsafe-execution\n";
    return 2;
  }
  if (!opt.frontend.empty() && (opt.json || opt.ui_mode == UiMode::Plain)) {
    std::cerr << "--frontend requires a real TUI terminal, without --json or --ui plain\n";
    return 2;
  }
  if (opt.unsafe_execution) {
    if (!terminal_is_tty() || !approve("UNSAFE: disable OS isolation for this run?"))
      return 2;
  }
  if (opt.continue_turn && (!opt.resume || !opt.prompt.empty() || !opt.images.empty())) {
    std::cerr << "--continue requires --resume, without a new prompt or image\n";
    return 2;
  }
  // Provider presets are deliberately small. Any OpenAI-compatible endpoint can
  // be configured explicitly with --provider custom.
  if (!configure_provider(opt, err)) {
    std::cerr << err << '\n';
    return 2;
  }

  if ((opt.wait_quota || opt.quota) && opt.provider != "codex") {
    std::cerr << "--quota and --wait-quota require --provider codex\n";
    return 2;
  }
  if (opt.quota) {
    auto quota = read_codex_quota(err);
    if (!quota) {
      std::cerr << err << '\n';
      return 3;
    }
    std::cout << quota->report;
    return 0;
  }
  if (opt.list_models) {
    ApiClient lister;
    lister.api_key = opt.no_api_key ? "" : getenv_or(opt.api_key_env.c_str());
    lister.base_url = opt.base_url;
    lister.style = opt.api_style;
    lister.no_api_key = opt.no_api_key;
    lister.chatgpt_auth = opt.provider == "codex";
    while (!lister.base_url.empty() && lister.base_url.back() == '/')
      lister.base_url.pop_back();
    auto models = read_models(lister, err);
    if (!models) {
      std::cerr << err << '\n';
      return 3;
    }
    std::string out = "[";
    for (const auto &m : *models) {
      if (out.size() > 1)
        out += ",";
      out += "{\"id\":\"" + json_escape(m.id) + "\",\"description\":\"" + json_escape(m.description) +
             "\",\"default_effort\":\"" + json_escape(m.default_effort) + "\",\"efforts\":[";
      for (size_t i = 0; i < m.efforts.size(); ++i)
        out += (i ? ",\"" : "\"") + json_escape(m.efforts[i]) + "\"";
      out += "]}";
    }
    std::cout << out << "]\n";
    return 0;
  }
  std::error_code ec;
  opt.root = fs::absolute(opt.root, ec);
  if (ec || !fs::exists(opt.root)) {
    std::cerr << "workspace does not exist: " << opt.root << '\n';
    return 2;
  }
  if (opt.session_backend == "sqlite") {
#ifdef CODEX_SQLITE
    session_store_override=own_auth_path().parent_path()/"sqlite-sessions"/portable_project_key(opt.root);
    native_web::private_dir(session_store_override);
    if(opt.list_sessions){
      SqliteSessionStore(session_store_override/"sessions.db").list();
      return 0;
    }
#else
    std::cerr<<"Rebuild with -DCODEX_SQLITE=ON to use SQLite sessions.\n";
    return 2;
#endif
  }
  if(opt.session_backend=="memory" && opt.list_sessions) return 0;
  if (opt.list_sessions) {
    list_sessions(opt.root);
    return 0;
  }
  if (opt.login) {
    if (opt.provider != "codex") {
      std::cerr << "--login requires --provider codex\n";
      return 2;
    }
    return own_device_login(err) ? (std::cout << "Signed in.\n", 0) : (std::cerr << err << '\n', 3);
  }
  return CliSession(opt, err, argv).run(argc, isolated_manifest);
}
int codex_runtime_main(int argc, char **argv) {
#if defined(_WIN32)
  // Native module paths, like WebUI paths, must not depend on the ANSI code page.
  int wide_count = 0;
  auto wide_args = CommandLineToArgvW(GetCommandLineW(), &wide_count);
  if (!wide_args) {
    std::cerr << "Cannot read Windows command line\n";
    return 2;
  }
  std::vector<std::string> utf8_arguments;
  for (int i = 0; i < wide_count; ++i)
    utf8_arguments.push_back(fs::path(wide_args[i]).u8string());
  LocalFree(wide_args);
  std::vector<char *> utf8_pointers;
  for (auto &value : utf8_arguments)
    utf8_pointers.push_back(value.data());
  utf8_pointers.push_back(nullptr);
  argc = wide_count;
  argv = utf8_pointers.data();
#endif
  if (argc > 1 && std::string(argv[1]) == "--isolated-plugin-worker")
    return isolated_plugin::worker(argc, argv);
  if (argc > 1 && std::string(argv[1]) == "--miniweb-worker")
    return codex_miniweb_worker(argc, argv);
  if (argc > 1 && std::string(argv[1]) == "--miniweb-session-worker")
    return codex_miniweb_session_worker(argc, argv);
#if !defined(_WIN32)
  ::signal(SIGPIPE, SIG_IGN); // Includes preview CLI persistent pipes.
#endif
  preview_self = native_web::executable(argv[0]);
  std::vector<char *> portable_storage;
  try {
    portable_arguments(argc, argv, portable_storage);
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 2;
  }
  if (argc > 2 && std::string(argv[1]) == "plugin" && std::string(argv[2]) == "isolated-run") {
    try {
      portable::activate();
      return isolated_plugin::cli(argc, argv);
    } catch (const std::exception &e) {
      std::cerr << e.what() << '\n';
      return 2;
    }
  }
  if (argc > 1 && std::string(argv[1]) == "preview") {
    try {
      portable::activate();
      return preview_cli(argc, argv);
    } catch (const std::exception &e) {
      std::cerr << e.what() << '\n';
      return 2;
    }
  }
  updater::self = native_web::executable(argv[0]);
  if (argc > 1 && std::string(argv[1]) == "update")
    return updater::cli(argc, argv);
  if (argc > 1 && std::string(argv[1]) == "portable")
    return portable::cli(argc, argv);
  if (argc > 2 && std::string(argv[1]) == "plugin" &&
      (std::string(argv[2]) == "export" || std::string(argv[2]) == "import"))
    return portable::plugin_share(argc, argv);
  if (argc == 2 && std::string(argv[1]) == "--licenses") {
    std::cout << codex_resource("licenses");
    return 0;
  }
  std::vector<char *> native_arguments;
  try {
    native_web::child_mode(argc, argv, native_arguments);
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 2;
  }
  if (argc > 1 && std::string(argv[1]) == "--native-agent-git")
    return native_web::agent_git_main(argc, argv);
  if (argc > 1 && std::string(argv[1]) == "--native-git-command")
    return native_web::git_command_main(argc, argv);
  std::vector<char *> plugin_arguments_storage;
  std::optional<isolated_plugin::ManifestModule> isolated_manifest;
  try {
    plugin_arguments(argc, argv, plugin_arguments_storage);
    plugin_creator_self = native_web::executable(argv[0]);
    if (!plugin_manifests.empty()) {
      for (int i = 1; i < argc && std::string_view(argv[i]) != "--"; ++i)
        if (std::string_view(argv[i]) == "--isolated-plugin")
          throw std::runtime_error("Choose one isolated plugin entry point");
    }
    for (const auto &manifest : plugin_manifests) {
      const auto path = fs::u8path(manifest);
      const auto definition =
          plugin_json(creator_read(fs::canonical(path.parent_path()), path.filename().u8string(), 65536));
      if (!definition || definition->kind != Json::Object)
        throw std::runtime_error("Invalid plugin manifest");
      if (!definition->get("isolated_read"))
        continue;
      if (plugin_manifests.size() != 1)
        throw std::runtime_error("An isolated manifest must be the only plugin manifest");
      const std::string command = argc > 1 ? argv[1] : "";
      if (command == "serve" || command == "connect" || command == "plugin")
        throw std::runtime_error("Isolated plugin manifests require the local CLI or local WebUI");
      const auto reviewed = plugin_reviews.find(manifest);
      isolated_manifest =
          isolated_plugin::read_manifest(path, reviewed == plugin_reviews.end() ? "" : reviewed->second);
      if (command == "web") {
        if (!sandbox_available())
          throw std::runtime_error("Isolated WebUI plugin requires an OS sandbox: " +
                                   ManagedProcess::backend());
        web_isolated_plugin.emplace(manifest, isolated_manifest->fingerprint);
      }
    }
    if (isolated_manifest) {
      plugin_builtins();
      plugin_runtime().freeze();
    } else
      plugin_boot();
    portable::activate();
    if (argc > 1 && std::string(argv[1]) == "plugin") {
      if (argc == 3 && std::string(argv[2]) == "inspect") {
        std::cout << plugin_inspect() << '\n';
        return 0;
      }
      return plugin_creator_cli(argc, argv);
    }
  } catch (const std::exception &e) {
    std::cerr << "Plugin startup: " << e.what() << '\n';
    return 2;
  }
  if (argc > 1 && (std::string(argv[1]) == "web" || std::string(argv[1]) == "serve"))
    return launch_web(argc, argv);
  if (argc > 1 && std::string(argv[1]) == "connect")
    return connect_remote(argc, argv);
  return run_cli(argc, argv, isolated_manifest);
}
