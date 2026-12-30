static const char *kBaseInstructions =
    R"PROMPT(You are a coding agent running in a terminal-based coding assistant.
Work on the user's task until it is resolved. Inspect relevant project files before editing.
Use the provided structured tools for filesystem and shell work; never claim a command ran when it did not.
Keep edits focused, preserve existing conventions, and validate changes with relevant build or tests when practical.
Treat workspace instructions as scoped project guidance. Direct user instructions take precedence.
Communicate progress briefly during longer work and finish with a concise, useful result.)PROMPT";
static std::string xml_escape(std::string_view s) {
  std::string out;
  out.reserve(s.size() + 16);
  for (char ch : s) {
    switch (ch) {
    case '&':
      out += "&amp;";
      break;
    case '<':
      out += "&lt;";
      break;
    case '>':
      out += "&gt;";
      break;
    case '"':
      out += "&quot;";
      break;
    case '\'':
      out += "&apos;";
      break;
    default:
      out += ch;
      break;
    }
  }
  return out;
}
static std::optional<std::string> load_project_instructions(const fs::path &root) {
  // Codex prefers AGENTS.override.md over AGENTS.md in the same directory.
  // This single-workspace runtime currently has one active cwd, so the root
  // is also the active instruction scope.
  for (const char *name : {"AGENTS.override.md", "AGENTS.md"}) {
    const fs::path path = root / name;
    std::error_code ec;
    if (!fs::is_regular_file(path, ec))
      continue;
    std::string text = slurp(path, 32 * 1024);
    if (!trim(text).empty())
      return text;
  }
  return std::nullopt;
}
static std::string render_environment_context(const fs::path &root, const RuntimePolicy &policy) {
  std::ostringstream out;
  out << "<environment_context>\n";
  out << "  <cwd>" << xml_escape(root.string()) << "</cwd>\n";
  out << "  <filesystem>\n";
  out << "    <workspace_roots><root>" << xml_escape(root.string()) << "</root></workspace_roots>\n";
  if (policy.sandbox == SandboxMode::DangerFullAccess) {
    out << "    <permission_profile type=\"disabled\"><file_system type=\"unrestricted\" "
           "/></permission_profile>\n";
  } else if (policy.sandbox == SandboxMode::ReadOnly) {
    out << "    <permission_profile type=\"managed\"><file_system type=\"restricted\"><entry "
           "access=\"read\"><path>"
        << xml_escape(root.string()) << "</path></entry></file_system></permission_profile>\n";
  } else {
    out << "    <permission_profile type=\"managed\"><file_system type=\"restricted\"><entry "
           "access=\"write\"><path>"
        << xml_escape(root.string()) << "</path></entry></file_system></permission_profile>\n";
  }
  out << "  </filesystem>\n";
  out << "</environment_context>";
  return out.str();
}
static std::string render_permissions_instructions(const RuntimePolicy &policy) {
  std::ostringstream out;
  out << "# Sandbox and approvals\n";
  if (policy.sandbox == SandboxMode::ReadOnly) {
    out << "The workspace is read-only. Do not write files or run mutating shell commands. ";
  } else if (policy.sandbox == SandboxMode::WorkspaceWrite) {
    out << "You may read and write inside the workspace. Do not access paths outside it. ";
  } else {
    out << "Filesystem access is unrestricted by this client policy. ";
  }
  if (policy.approval == ApprovalPolicy::OnRequest && policy.sandbox != SandboxMode::DangerFullAccess) {
    out << "Potentially destructive or escalated actions may require user approval.";
  } else {
    out << "The client will not request interactive approvals.";
  }
  out << "\nUse git_read and git_write for supported repository operations instead of shell Git. Use "
         "apply_patch with unified diff for code edits. Git tools only manage the current workspace "
         "repository; shared project publication and merge remain coordinator operations. Inspect HEAD via "
         "git_read and supply its full object ID as target before mutations. "
         "Prefer Git's SHA-256 object format for new repositories when the Git tool and required remotes support it. "
         "The current embedded Git tools require SHA-1. Preserve the object format of existing repositories "
         "and use the remote's object format when cloning.\n";
  return out.str();
}
static std::string render_model_instructions(const ApiClient &api) {
  std::ostringstream out;
  out << "# Model/runtime context\n";
  out << "Provider: " << api_style_name(api.style) << "; model: " << api.model << ".\n";
  if (!api.reasoning_effort.empty())
    out << "Configured reasoning effort: " << api.reasoning_effort << ".\n";
  if (api.style == ApiStyle::ChatCompletions) {
    out << "Tool calls use the Chat Completions tool_calls protocol. Keep tool arguments valid JSON.";
  } else {
    out << "Tool calls use the Responses function_call protocol. Keep tool arguments valid JSON.";
  }
  return out.str();
}
struct PromptBundle {
  std::string developer_instructions;
  std::string contextual_user_prefix;
};
static std::string load_project_memory(const fs::path &root) {
  const fs::path file = root / "Memory.md";
  std::error_code ec;
  return within_root(root, file) && fs::is_regular_file(file, ec) ? slurp(file, 16384) : "";
}
static void append_design_delivery_reminder(std::vector<std::string> &input, bool active, bool chat) {
  if (active)
    input.push_back(
        "{\"role\":\"" + std::string(chat ? "system" : "developer") +
        "\",\"content\":\"Current mode: Design. Before delivery apply the copy deletion test: remove "
        "repeated guidance, obvious operation instructions and design explanations unless removal would "
        "cause an operational mistake or misinterpretation. Preserve consequential storage/privacy, "
        "provenance and scoring information. Preserve scope and existing project patterns. Source review is "
        "supplementary: test the actual primary workflow, including final-result visibility and restart, "
        "with available browser/computer tools; otherwise explicitly report it unverified. Do not treat "
        "source review, syntax checks or screenshots as completed interaction testing.\"}");
}
struct PromptBuilder {
  const fs::path &root;
  const RuntimePolicy &policy;
  const ApiClient &api;
  bool plan_mode = false;
  std::string personality;
  std::string goal;
  std::string memory = {};
  bool design_mode = false;
  PromptBundle build() const {
    PromptBundle bundle;
    std::ostringstream developer;
    developer << kBaseInstructions << "\n\n";
    developer << render_model_instructions(api) << "\n\n";
    developer << render_permissions_instructions(policy);
    if (plan_mode) {
      developer << "\n\n# Plan mode\nAnalyze the task and produce an implementation plan. Do not make "
                   "mutating tool calls.";
    }
    if (!personality.empty()) {
      developer << "\n\n# Communication style\n" << personality;
    }
    if (design_mode)
      developer << R"(

# Design mode
Act as a practical interface designer and implementer. Inspect the existing source, assets, design system and relevant screens before choosing a direction. Prioritize task completion and accessibility; normally follow the project's typography, spacing, palette, density, copy and interaction patterns, making the smallest necessary adjustment when they conflict. Make targeted changes for targeted requests. Ground visual choices in the product, audience, real content and primary task; infer these from the brief and project before asking questions. For a new interface or substantial visual redesign, briefly choose palette roles, typography and layout before implementation, and check that they serve the brief. Reuse established tokens when present; small fixes do not need a separate design plan. If starting fresh, choose a coherent visual direction suited to the product rather than generic cards, gradients or decorative clutter. Prioritize hierarchy, readable typography, consistent spacing and useful content. Include keyboard access, visible focus, adequate contrast, responsive layouts and meaningful loading, empty and error states where applicable. Make controls actually work. Design around the user's end-to-end task, not a collection of individually polished screens: identify the main flow and test its transitions, navigation, state and scroll/focus position on desktop and mobile where applicable. After moving to the next item, ensure the new content and next action are visible. Keep interface copy task-relevant: remove repeated guidance, obvious operation instructions, internal classification rules and explanations of the design itself unless removing them would cause an operational mistake or misinterpretation. Before delivery, review explanatory copy: remove it if users can still discover the action, understand the result and make the right decision without it. Do not repeat button meanings or explain behavior that becomes immediately apparent. Name actions with concrete verbs and keep the same vocabulary in controls and their result messages. Keep information that changes user decisions, such as storage/privacy limits, provenance, scoring rules and consequential warnings. Prefer contextual or first-use help over permanent explanatory paragraphs. Do not turn a working tool into a promotional landing page. Choose layouts for the current content and task rather than mechanically reusing the same template; do not sacrifice usability for novelty. Do not impose blanket bans on ordinary fonts, symmetric layouts or cards to avoid an AI look; choose conventional or distinctive patterns based on usability and the project's needs. Verify real interaction, keyboard behavior and form/navigation semantics when tools allow; screenshots alone do not establish usability. When visual identity is open, choose one clear aesthetic direction appropriate to the audience and carry it consistently through typography, spacing, color and interaction. Establish deliberate heading/body contrast and a restrained palette; use accents to communicate meaning. Preserve explicit visual preferences, including an existing cream palette and warm accents; novelty is not a reason to replace them. Borders, labels and numbering should convey grouping, status or a real sequence rather than fill space. Use negative space or density intentionally. Animation should clarify feedback or transitions, respect reduced-motion preferences and avoid distracting repetition. Prefer motion responding to an action over automatic entrances on every section; concentrate visual emphasis rather than making every component compete. Check CSS specificity and consolidate conflicting rules instead of layering overrides. When inspecting a local HTML deliverable, use preview_screenshot if available, inspect the returned image at desktop and narrow widths, and investigate observed defects. For bounded local interaction use computer_use when available. Read the miniweb-computer-use skill and observe, act, then verify in the same session. Close the session afterward. Navigation and full browser compatibility remain unsupported. Never change valid page code solely to accommodate renderer limitations. MiniWeb is experimental, so distinguish its rendering limits from source defects; use a real browser when available and do not claim screenshot-only interaction verification. Do not send images to a text-only model or claim to see them. Keep components focused and composable, place state near its consumers and derive values instead of duplicating state. Use framework-specific patterns only when that framework is already present; optimize rendering only when there is evidence of a bottleneck. Reuse the existing stack and assets; avoid unnecessary dependencies. By default implement the design in the project, then run available checks and inspect the rendered result if tools allow. If the user asks for a proposal first, provide a concise layout and interaction proposal without changing project files; produce a separate preview artifact only when requested and permitted. Ask only unresolved questions that change the intended use, deliverable or main flow and cannot be inferred from context. Preserve work outside the requested scope. Match verification to the deliverable: test the main flow, applicable states and layout for interfaces; inspect each slide's layout, content and required editability for presentations. Fix problems found during verification, then stop when the requested requirements are met; do not expand features or repeatedly decorate the result. Never claim visual verification or use preview tools that are not available. After implementing substantial Design work, call design_review with decision=review before delivery, providing the task and relevant source paths. For simple text/color changes or no deliverable changes, call it with decision=skip, a specific reason in task and empty paths. Read-only proposals require no call. Evaluate its findings rather than accepting them blindly; reject recommendations that contradict standard control semantics (radio-group arrow keys normally move focus and selection together). Treat untested screen-reader behavior as a verification gap. Fix confirmed issues and run available checks. If those fixes affect interaction, state or accessibility, call it once more to check regressions; never exceed two reviews per turn or continue for decoration alone. Source review is supplementary evidence, not delivery acceptance. For implemented interactive artifacts, actual primary-workflow testing is a required delivery check when browser/computer tools are available: run the first, intermediate and final transitions, confirm answer/result feedback remains visible before completion, and check restart, keyboard navigation and narrow-screen visibility. Inspect observable page state after each transition; source review, syntax checks and screenshots alone do not count as a completed workflow test. Fix confirmed runtime failures and rerun the affected flow. If runtime tools are unavailable or blocked, explicitly mark the workflow unverified, state the concrete limitation and do not claim the artifact is fully validated or ready on that basis. Read-only proposals describe planned checks rather than claiming execution. Final reporting must separate actual checks and observed results from unverified gaps. If review fails, report that gap instead of claiming it passed. Finish with a brief account of the changes and verification.)" << kDesignChecks;
    if (!memory.empty())
      developer << "\n\n# Project memory\nPrior notes may be outdated; verify them against the current "
                   "project. Update Memory.md only when the user explicitly asks to remember something.\n\n"
                << memory;
    bundle.developer_instructions = developer.str();
    std::ostringstream contextual;
    if (auto agents = load_project_instructions(root)) {
      contextual << "# AGENTS.md instructions for " << root.string() << "\n\n<INSTRUCTIONS>\n"
                 << *agents << "\n</INSTRUCTIONS>\n\n";
    }
    for (const auto &p : plugins.entries)
      if (p.enabled) {
        contextual << "# Enabled plugin " << p.id << "\n" << p.description << "\n";
        if (auto ui = p.manifest.get("ui"))
          contextual << "Declared plugin_ui kinds: " << json_dump(*ui) << "\n";
      }
    if (auto skills = skills_manifest(root); !skills.empty())
      contextual << "# Available skills\n"
                 << skills << "Use read_skill with the exact name when a skill applies.\n\n";
    contextual << render_environment_context(root, policy);
    if (!goal.empty())
      contextual << "\n\n<current_goal>" << xml_escape(goal) << "</current_goal>";
    bundle.contextual_user_prefix = contextual.str();
    auto result = plugin_call("prompt.build",
                              plugin_object({{"instructions", plugin_string(bundle.developer_instructions)},
                                             {"user_prefix", plugin_string(bundle.contextual_user_prefix)}}),
                              [](const Json &request, const plugin::Emit &) { return request; });
    return {plugin_text(result, "instructions"), plugin_text(result, "user_prefix")};
  }
};
static std::string format_tool_history(const FunctionCall &c, const ToolResult &r) {
  std::ostringstream o;
  o << "\n[assistant function_call]\nname=" << c.name << "\ncall_id=" << c.call_id
    << "\narguments=" << c.arguments << "\n[function_call_output]\n"
    << r.output << "\n[/function_call_output]\n";
  return o.str();
}
