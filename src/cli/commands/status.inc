CliSession::Action CliSession::status_command(const std::string &token, const std::string &args) {
  if (token == "/status" && args == "pin") {
    if (!tui) {
      say("/status pin needs the TUI.", true);
      return Action::Handled;
    }
    if (tui->pinned_status()) {
      tui->set_pinned_status("");
      say("Status panel unpinned.");
      return Action::Handled;
    }
    quota_tried = false;
    refresh_bar(true);
    tui->set_pinned_status(pin_text());
    say("Status panel pinned. Run /status pin again to unpin.");
    return Action::Handled;
  }
  if (token == "/status") {
    std::ostringstream st;
    st << "session: " << session.id << "\n"
       << "workspace: " << opt.root.string() << "\n"
       << "provider: " << opt.provider << " (" << api_style_name(api.style) << ")\n"
       << "model: " << api.model;
    if (!api.reasoning_effort.empty())
      st << " " << api.reasoning_effort;
    st << "\nsandbox: " << sandbox_name(opt.policy.sandbox)
       << "\napproval: " << (opt.policy.approval == ApprovalPolicy::Never ? "never" : "on-request")
       << "\nplan mode: " << (conversation.plan_mode ? "on" : "off")
       << "\ndesign mode: " << (conversation.design_mode ? "on" : "off")
       << "\ntranscript: " << session.transcript.size() << " bytes"
       << "\nestimated history tokens: " << session.estimated_tokens << " / model window "
       << api.context_window << " / output reserve " << api.output_reserve << " / " << session.items.size()
       << " items"
       << "\nshell sandbox: "
       << (opt.policy.sandbox == SandboxMode::DangerFullAccess ? "disabled by danger-full-access"
           : restricted_shell_command(opt.root, "true", opt.policy.sandbox)
               ? "available"
               : "unavailable (restricted shell denied)");
    if (!conversation.goal.empty())
      st << "\ngoal: " << conversation.goal;
    if (!conversation.personality.empty())
      st << "\npersonality: " << conversation.personality;
    std::string quota_text;
    if (api.chatgpt_auth) {
      if (tui)
        tui->render("querying quota...");
      std::string quota_err;
      auto quota = read_codex_quota(quota_err);
      quota_text = quota ? quota->report : quota_err;
      st << "\n" << quota_text;
      quota_job = {};
      accept_quota({std::move(quota), std::move(quota_err)});
      quota_tried = true;
      quota_at = std::chrono::steady_clock::now();
    }
    if (tui) {
      quota_status_visible = true;
      tui->set_status_details(pin_text());
      tui->render();
    } else
      say(st.str());
    return Action::Handled;
  }
  return Action::Unhandled;
}
