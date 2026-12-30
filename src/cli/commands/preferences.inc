CliSession::Action CliSession::preferences_command(const std::string &token, const std::string &args) {
  if (token == "/permissions") {
    std::string mode = args;
    if (mode.empty() && tui) {
      int c = tui->choose("Choose permissions", {"read-only", "workspace-write", "danger-full-access"},
                          opt.policy.sandbox == SandboxMode::ReadOnly         ? 0
                          : opt.policy.sandbox == SandboxMode::WorkspaceWrite ? 1
                                                                              : 2);
      if (c < 0)
        return Action::Handled;
      mode = std::vector<std::string>{"read-only", "workspace-write",
                                      "danger-full-access"}[static_cast<size_t>(c)];
    }
    if (mode.empty()) {
      say("Usage: /permissions read-only|workspace-write|danger-full-access");
      return Action::Handled;
    }
    if (mode == "read-only") {
      opt.policy.sandbox = SandboxMode::ReadOnly;
      opt.policy.approval = ApprovalPolicy::OnRequest;
    } else if (mode == "workspace-write") {
      opt.policy.sandbox = SandboxMode::WorkspaceWrite;
      opt.policy.approval = ApprovalPolicy::OnRequest;
    } else if (mode == "danger-full-access") {
      opt.policy.sandbox = SandboxMode::DangerFullAccess;
      opt.policy.approval = ApprovalPolicy::Never;
    } else {
      say("Unknown permission profile: " + mode, true);
      return Action::Handled;
    }
    if (tui)
      tui->set_sandbox(sandbox_name(opt.policy.sandbox));
    say("Permissions set to " + mode);
    return Action::Handled;
  }
  if (token == "/personality") {
    std::string value = args;
    if (value.empty() && tui) {
      int c = tui->choose("Choose communication style", {"concise", "balanced", "detailed"}, 1);
      if (c < 0)
        return Action::Handled;
      value = std::vector<std::string>{"concise", "balanced", "detailed"}[static_cast<size_t>(c)];
    }
    if (value.empty()) {
      say("Usage: /personality concise|balanced|detailed");
      return Action::Handled;
    }
    conversation.personality = value;
    say("Personality set to " + conversation.personality);
    return Action::Handled;
  }
  if (token == "/design") {
    if (args.empty() || args == "on" || args == "off") {
      conversation.design_mode = args != "off";
      if (tui)
        tui->set_design(conversation.design_mode);
      say(conversation.design_mode
              ? "Design mode enabled. Describe the interface, or use /design plan TASK for a "
                "read-only proposal."
              : "Design mode disabled.");
      return Action::Handled;
    }
    const bool prior = conversation.design_mode;
    conversation.design_mode = true;
    if (tui)
      tui->set_design(true);
    const bool proposal = args == "plan" || args.rfind("plan ", 0) == 0;
    const std::string task = proposal ? trim(args.substr(4)) : args;
    if (task.empty())
      say("Usage: /design plan TASK");
    else
      (void)run_turn(proposal ? "Propose a design first without modifying files: " + task : task, proposal);
    conversation.design_mode = prior;
    if (tui)
      tui->set_design(prior);
    return Action::Handled;
  }
  if (token == "/plan") {
    if (args == "on")
      conversation.plan_mode = true;
    else if (args == "off")
      conversation.plan_mode = false;
    else
      conversation.plan_mode = !conversation.plan_mode;
    say(std::string("Plan mode ") + (conversation.plan_mode ? "enabled" : "disabled"));
    return Action::Handled;
  }
  if (token == "/goal") {
    if (args.empty())
      say(conversation.goal.empty() ? "No goal set." : "Current goal: " + conversation.goal);
    else if (args == "clear") {
      conversation.goal.clear();
      say("Goal cleared.");
    } else {
      conversation.goal = args;
      say("Goal set: " + conversation.goal);
    }
    return Action::Handled;
  }
  return Action::Unhandled;
}
