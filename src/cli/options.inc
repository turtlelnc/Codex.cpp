// ---------- CLI ----------
static std::optional<uint64_t> parse_agent_step_limit(const std::string &value) {
  if (value == "unlimited")
    return std::nullopt;
  if (!value.empty() && value.size() <= 3 && value.find_first_not_of("0123456789") == std::string::npos) {
    const int limit = std::stoi(value);
    if (limit >= 1 && limit <= 512)
      return static_cast<uint64_t>(limit);
  }
  throw std::runtime_error("--max-steps must be an integer from 1 to 512 or unlimited");
}

struct Options {
  fs::path root = fs::current_path();
  fs::path mcp_config, session_store, isolated_plugin_library;
  RuntimePolicy policy;
  bool json = false;
  bool web_plugin_approval = false;
  bool list_sessions = false;
  std::string session_backend="jsonl";
  bool interactive = false;
  UiMode ui_mode = UiMode::Auto;
  std::string frontend;
  bool unsafe_execution = false;
  bool no_api_key = false, no_tools = false, design = false;
  std::optional<uint64_t> max_steps = 64;
  ApiStyle api_style = ApiStyle::Responses;
  std::string provider = "codex";
  std::string base_url;
  std::string model;
  std::string reasoning_effort;
  std::optional<bool> carry_reasoning;
  size_t context_window = 32768, output_reserve = 0;
  std::string api_key_env;
  bool login = false, continue_turn = false, wait_quota = false, quota = false, list_models = false;
  std::optional<std::string> resume;
  std::vector<std::string> prompt;
  std::vector<fs::path> images;
};
static void print_help() {
  std::cout << R"HELP(codex-cpp - C++ Codex-style coding agent

Usage:
  codex-cpp [--portable-dir DIR] [--portable-project ID] [options] [prompt...]
  codex-cpp -i [options]
  codex-cpp web [--root DIR] [--port PORT] [provider options]
  codex-cpp preview shot FILE [-o PNG] [--width N] [--height N] [--click X,Y]
  codex-cpp serve --state-dir DIR [--host IP] [--port PORT] [--origin URL]
  codex-cpp connect USER@HOST [--project NAME] [--port PORT] [--check | --login]

Portable data (prefix options must precede other options):
  --portable-dir DIR             keep personal state and project sessions in DIR
  --portable-project ID          stable project identity across device paths
  portable status|export|import  inspect or transfer portable state
  update check|download|stage|status|install|rollback  verified, opt-in updates

Plugin modules (before the command/options):
  --team-adapter /absolute/catalog.json  enable a declarative team protocol adapter
  --plugin /absolute/plugin.json  load a manifest (isolated_read for the isolated CLI pilot)
  --plugin-reviewed /absolute/plugin.json SHA256  require the reviewed package fingerprint
  plugin inspect                  show active service owners and replacement layers
  plugin scaffold PATH ID [native|web]  create a plugin starter in the current workspace
  plugin check|build|test PATH     review, sandbox-build or isolate-probe a plugin

Provider/API options:
  --provider codex|openai|deepseek|custom
                                default: codex; use openai explicitly for API Key billing
  --login                       sign in to ChatGPT with device authorization
  --device-auth                 alias for --login
  --api responses|chat          protocol backend
  --base-url URL                provider root URL
  --model MODEL                 model name
  --carry-reasoning auto|always  include available Chat reasoning in historical replies
  --reasoning EFFORT            low|medium|high|xhigh (Responses API)
  --api-key-env NAME            read key from this environment variable
  --no-api-key                  for trusted local endpoints such as LM Studio

UI:
  -i, --interactive             interactive mode
  --ui auto|tui|plain           auto uses TUI when VT/TTY is available, else plain
  --frontend ID                independent enabled plugin UI (protocol 1)
  --unsafe-execution           explicitly disable child isolation for this run

Agent options:
  --root DIR                    workspace (default: current directory)
  --session-backend NAME        jsonl (default), memory or optional sqlite for one-shot tasks
  --session-dir DIR             host-selected separate session journal directory
  --resume SESSION_ID           resume a saved structured session
  --continue                    continue its unfinished turn (requires --resume)
  --wait-quota                  wait for confirmed Codex quota reset
  --quota                       show current Codex quota
  --list-sessions               print known local session IDs
  --list-models                 print the provider's model list as JSON
  --json                        echo rollout events as JSONL
  --auto                        never request approval
  --approval on-request|never
  --sandbox read-only|workspace-write|danger-full-access
  --read-only                   alias for --sandbox read-only
  --danger-full-access          alias; also implies --approval never
  --context-window N            model context tokens (default 32768; environment CODEX_CPP_CONTEXT_WINDOW)
  --output-reserve N            reserved output tokens (default min(4096, window/8))
  --design                      enable Design instructions and review
  --no-tools                    discussion-only mode; reject tool calls
  --max-steps N|unlimited       per-turn agent step limit (default: 64)
  --isolated-plugin ABSOLUTE_LIBRARY  enable the isolated read-only plugin tool
  --mcp-config PATH             trusted MCP stdio server configuration JSON
  --image PATH                  attach an image to the next prompt (repeatable)
  -h, --help

Provider presets:
  codex     built-in ChatGPT login and Codex Responses backend
  openai    responses, https://api.openai.com, OPENAI_API_KEY
  deepseek  chat,      https://api.deepseek.com, DEEPSEEK_API_KEY (default model: deepseek-flash)
  custom    values supplied by --api/--base-url/--model/--api-key-env

Interactive commands:
  /help  /status  /sessions  /clear(new)  /memory  /continue  /quit

Security note:
  Restricted shell commands require macOS sandbox-exec or a working Linux bwrap.
  If the OS sandbox is unavailable, shell is denied unless danger-full-access
  was explicitly selected. Network access from restricted shell is blocked.
  ChatGPT subscriptions use --provider codex and this program's own login.
  MCP servers execute with your user permissions when you configure them.
  Default MCP config: ~/.codex-cpp/mcp.json (if present).
  Example: {"mcpServers":{"demo":{"command":"python3","args":["/absolute/server.py"]}}}
)HELP";
}
static std::optional<Options> parse_options(int argc, char **argv, std::string &err) {
  Options o;
  bool explicit_window = false, explicit_reserve = false;
  for (int i = 1; i < argc; ++i) {
    std::string a = argv[i];
    if (a == "--") {
      for (++i; i < argc; ++i)
        o.prompt.emplace_back(argv[i]);
      break;
    }
    if (a == "-h" || a == "--help") {
      print_help();
      std::exit(0);
    }
    if (a == "--root" && i + 1 < argc) {
      o.root = argv[++i];
      continue;
    }
    if (a == "--frontend" && i + 1 < argc) {
      o.frontend = argv[++i];
      o.interactive = true;
      continue;
    }
    if (a == "--unsafe-execution") {
      o.unsafe_execution = true;
      continue;
    }
    if (a == "--session-backend" && i+1<argc) {
      o.session_backend=argv[++i];
      if(o.session_backend!="jsonl"&&o.session_backend!="memory"&&o.session_backend!="sqlite"){
        err="Unknown session backend";
        return {};
      }
      continue;
    }
    if (a == "--session-dir" && i + 1 < argc) {
      o.session_store = fs::absolute(fs::u8path(argv[++i]));
      continue;
    }
    if (a == "--isolated-plugin") {
      if (i + 1 == argc) {
        err = "Missing isolated plugin library";
        return std::nullopt;
      }
      o.isolated_plugin_library = fs::u8path(argv[++i]);
      continue;
    }
    if (a == "--mcp-config" && i + 1 < argc) {
      o.mcp_config = argv[++i];
      continue;
    }
    if (a == "--image" && i + 1 < argc) {
      o.images.emplace_back(argv[++i]);
      continue;
    }
    if (a == "--resume") {
      if (i + 1 >= argc || std::string(argv[i + 1]).rfind("-", 0) == 0) {
        err = "--resume requires a session ID; use --list-sessions or interactive /resume";
        return {};
      }
      o.resume = argv[++i];
      continue;
    }
    if (a == "--list-models") {
      o.list_models = true;
      continue;
    }
    if (a == "--list-sessions") {
      o.list_sessions = true;
      continue;
    }
    if (a == "--design") {
      o.design = true;
      continue;
    }
    if (a == "--web-plugin-approval") {
      o.web_plugin_approval = true;
      continue;
    }
    if (a == "--no-tools") {
      o.no_tools = true;
      continue;
    }
    if (a == "--json") {
      o.json = true;
      continue;
    }
    if (a == "--wait-quota") {
      o.wait_quota = true;
      continue;
    }
    if (a == "--quota") {
      o.quota = true;
      continue;
    }
    if (a == "--continue") {
      o.continue_turn = true;
      continue;
    }
    if (a == "-i" || a == "--interactive") {
      o.interactive = true;
      continue;
    }
    if (a == "--ui" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "auto")
        o.ui_mode = UiMode::Auto;
      else if (v == "tui")
        o.ui_mode = UiMode::Tui;
      else if (v == "plain")
        o.ui_mode = UiMode::Plain;
      else {
        err = "invalid --ui: " + v;
        return std::nullopt;
      }
      continue;
    }
    if (a == "--no-api-key") {
      o.no_api_key = true;
      continue;
    }
    if (a == "--login" || a == "--device-auth") {
      o.login = true;
      continue;
    }
    if (a == "--provider" && i + 1 < argc) {
      o.provider = argv[++i];
      continue;
    }
    if (a == "--api" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "responses")
        o.api_style = ApiStyle::Responses;
      else if (v == "chat")
        o.api_style = ApiStyle::ChatCompletions;
      else {
        err = "invalid --api: " + v;
        return std::nullopt;
      }
      continue;
    }
    if (a == "--base-url" && i + 1 < argc) {
      o.base_url = argv[++i];
      continue;
    }
    if (a == "--model" && i + 1 < argc) {
      o.model = argv[++i];
      continue;
    }
    if (a == "--reasoning" && i + 1 < argc) {
      o.reasoning_effort = argv[++i];
      continue;
    }
    if (a == "--api-key-env" && i + 1 < argc) {
      o.api_key_env = argv[++i];
      continue;
    }
    if (a == "--auto") {
      o.policy.approval = ApprovalPolicy::Never;
      continue;
    }
    if (a == "--read-only") {
      o.policy.sandbox = SandboxMode::ReadOnly;
      continue;
    }
    if (a == "--danger-full-access") {
      o.policy.sandbox = SandboxMode::DangerFullAccess;
      o.policy.approval = ApprovalPolicy::Never;
      continue;
    }
    if (a == "--approval" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "on-request")
        o.policy.approval = ApprovalPolicy::OnRequest;
      else if (v == "never")
        o.policy.approval = ApprovalPolicy::Never;
      else {
        err = "invalid --approval: " + v;
        return std::nullopt;
      }
      continue;
    }
    if (a == "--sandbox" && i + 1 < argc) {
      std::string v = argv[++i];
      if (v == "read-only")
        o.policy.sandbox = SandboxMode::ReadOnly;
      else if (v == "workspace-write")
        o.policy.sandbox = SandboxMode::WorkspaceWrite;
      else if (v == "danger-full-access")
        o.policy.sandbox = SandboxMode::DangerFullAccess;
      else {
        err = "invalid --sandbox: " + v;
        return std::nullopt;
      }
      continue;
    }
    if (a == "--carry-reasoning") {
      if (i + 1 >= argc) {
        err = "--carry-reasoning requires auto|always";
        return {};
      }
      std::string value = argv[++i];
      if (value != "auto" && value != "always") {
        err = "--carry-reasoning requires auto|always";
        return {};
      }
      o.carry_reasoning = value == "always";
      continue;
    }
    if (a == "--context-window" || a == "--output-reserve") {
      try {
        if (i + 1 >= argc)
          throw std::runtime_error("Missing context budget value");
        const auto n = ContextBudget::number(argv[++i]);
        if (a == "--context-window") {
          o.context_window = n;
          explicit_window = true;
        } else {
          o.output_reserve = n;
          explicit_reserve = true;
        }
      } catch (const std::exception &e) {
        err = e.what();
        return {};
      }
      continue;
    }
    if (a == "--max-steps") {
      if (i + 1 >= argc) {
        err = "--max-steps requires an integer from 1 to 512 or unlimited";
        return std::nullopt;
      }
      try {
        o.max_steps = parse_agent_step_limit(argv[++i]);
      } catch (const std::exception &error) {
        err = error.what();
        return std::nullopt;
      }
      continue;
    }
    o.prompt.push_back(a);
  }
  try {
    if (!explicit_window) {
      auto value = getenv_or("CODEX_CPP_CONTEXT_WINDOW");
      if (!value.empty())
        o.context_window = ContextBudget::number(value);
    }
    if (!explicit_reserve) {
      auto value = getenv_or("CODEX_CPP_OUTPUT_RESERVE");
      if (!value.empty())
        o.output_reserve = ContextBudget::number(value);
    }
    ContextBudget{o.context_window,
                  o.output_reserve ? o.output_reserve : std::min<size_t>(4096, o.context_window / 8)}
        .validate();
  } catch (const std::exception &e) {
    err = e.what();
    return {};
  }
  return o;
}
static std::string join_json_array(const std::vector<std::string> &xs) {
  std::ostringstream o;
  o << '[';
  for (size_t i = 0; i < xs.size(); ++i) {
    if (i)
      o << ',';
    o << xs[i];
  }
  o << ']';
  return o.str();
}
