static std::optional<std::string>
register_tools(ToolRouter &router, const Options &opt, std::vector<std::shared_ptr<McpServer>> &mcp_servers,
               std::optional<isolated_plugin::ManifestModule> &isolated_manifest,
               isolated_plugin::ReadTool *&isolated_tool) {
  if (std::any_of(plugins.entries.begin(), plugins.entries.end(),
                  [](const Plugin &p) { return p.enabled && p.manifest.get("ui"); }))
    router.add<PluginUiTool>();
  router.add<ReadFileTool>();
  router.add<ListDirTool>();
  router.add<ReadSkillTool>();
  router.add<WriteFileTool>();
  router.add<ShellTool>();
  router.add<ApplyPatchTool>();
  router.add<GitReadTool>();
  router.add<GitWriteTool>();
  router.add<PluginScaffoldTool>();
  router.add<PluginCheckTool>();
  router.add<PluginBuildTool>();
  router.add<PluginTestTool>();
  router.add<PreviewSessionTool>();
  router.add_alias("preview_session", "computer_use");
  if (isolated_manifest || !opt.isolated_plugin_library.empty()) {
    try {
      if (isolated_manifest && !opt.isolated_plugin_library.empty())
        throw std::runtime_error("Choose one isolated plugin entry point");
      auto tool = isolated_manifest
                      ? std::make_unique<isolated_plugin::ReadTool>(std::move(*isolated_manifest), opt.root)
                      : std::make_unique<isolated_plugin::ReadTool>(opt.isolated_plugin_library, opt.root);
      if (router.find(tool->name()) || tool->name() == "preview_screenshot" ||
          tool->name() == "design_review" || tool->name() == "plugin_ui")
        throw std::runtime_error("Isolated plugin name conflicts with a built-in tool");
      isolated_tool = tool.get();
      router.add_dynamic(std::move(tool));
    } catch (const std::exception &e) {
      std::cerr << "Isolated plugin: " << e.what() << '\n';
      return {};
    }
  }
  for (const auto &tool : plugin_tools)
    router.add_dynamic(std::make_unique<PluginTool>(tool));
  fs::path mcp_config =
      opt.mcp_config.empty()
          ? fs::path(getenv_or("CODEX_CPP_HOME", getenv_or("HOME") + "/.codex-cpp")) / "mcp.json"
          : opt.mcp_config;
  std::string mcp_report = load_mcp_tools(mcp_config, opt.root, router, mcp_servers);
  if (!mcp_report.empty() && mcp_servers.empty() && fs::exists(mcp_config))
    std::cerr << "[mcp] " << mcp_report;
  for (const auto &p : plugins.entries)
    if (p.enabled)
      if (auto m = p.manifest.get("mcp")) {
        const auto config = p.dir / m->str();
        std::error_code ec;
        if (!within_root(p.dir, config) || !fs::is_regular_file(config, ec))
          std::cerr << "[plugin " << p.id << "] invalid MCP config\n";
        else {
          auto report = load_mcp_tools(config, opt.root, router, mcp_servers, "p_" + p.id + "_", p.dir);
          if (!report.empty()) {
            mcp_report += "[plugin " + p.id + "] " + report;
            std::cerr << "[plugin " << p.id << "] " << report;
          }
        }
      }
  for (const auto &error : plugins.errors)
    std::cerr << "[plugin] " << error << '\n';
  return mcp_report;
}
static void configure_api(ApiClient &api, const Options &opt) {
  api.context_window = opt.context_window;
  api.output_reserve =
      opt.output_reserve ? opt.output_reserve : std::min<size_t>(4096, opt.context_window / 8);
  api.api_key = opt.no_api_key ? "" : getenv_or(opt.api_key_env.c_str());
  api.base_url = opt.base_url;
  api.model = opt.model;
  api.reasoning_effort = opt.reasoning_effort;
  api.style = opt.api_style;
  api.no_api_key = opt.no_api_key;
  api.chatgpt_auth = opt.provider == "codex";
  api.wait_quota = opt.wait_quota;
}
