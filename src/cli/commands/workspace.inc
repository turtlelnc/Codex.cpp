CliSession::Action CliSession::workspace_command(const std::string &token, const std::string &args) {
  if (token == "/init") {
    const fs::path agents = opt.root / "AGENTS.md";
    std::error_code ec;
    if (fs::exists(agents, ec)) {
      say("AGENTS.md already exists.");
      return Action::Handled;
    }
    std::ofstream f(agents);
    if (!f) {
      say("Cannot create AGENTS.md", true);
      return Action::Handled;
    }
    f << "# AGENTS.md\n\n## Project instructions\n\n- Inspect existing code before editing.\n- Keep "
         "changes focused on the requested task.\n- Run relevant build/tests after edits.\n- Preserve "
         "existing project conventions.\n";
    say("Created " + agents.string());
    return Action::Handled;
  }
  if (token == "/mention") {
    if (args.empty()) {
      say("Usage: /mention PATH");
      return Action::Handled;
    }
    fs::path target = fs::path(args);
    if (target.is_relative())
      target = opt.root / target;
    if (!within_root(opt.root, target)) {
      say("Mention path escapes workspace.", true);
      return Action::Handled;
    }
    std::error_code ec;
    if (!fs::is_regular_file(target, ec)) {
      say("Not a regular file: " + target.string(), true);
      return Action::Handled;
    }
    std::string content = slurp(target, 120000);
    conversation.pending_mentions.emplace_back(fs::relative(target, opt.root, ec).string(), content);
    say("Attached " + conversation.pending_mentions.back().first + " to the next turn.");
    return Action::Handled;
  }
  if (token == "/image") {
    if (args.empty()) {
      say("Usage: /image PATH", true);
      return Action::Handled;
    }
    if (conversation.pending_images.size() >= 4) {
      say("Maximum four images per turn.", true);
      return Action::Handled;
    }
    fs::path target = args;
    if (target.is_relative())
      target = opt.root / target;
    std::string image_error;
    auto url = image_data_url(target, image_error);
    if (!url) {
      say("Cannot attach image: " + image_error, true);
      return Action::Handled;
    }
    conversation.pending_images.emplace_back(target.string(), std::move(*url));
    say("Attached image to the next turn: " + target.string());
    return Action::Handled;
  }
  if (token == "/diff") {
    auto r = run_libgit_tool("git_read", R"({"operation":"diff","reference":"","limit":20})", opt.root, false,
                             opt.policy.sandbox);
    if (r.exit_code) {
      say(r.output, true);
      return Action::Handled;
    }
    auto data = parse_json(r.output.substr(r.output.find('\n') + 1));
    std::string output = data && data->get("diff") ? data->get("diff")->str() : r.output;
    if (data && data->get("truncated") && data->get("truncated")->value == "true")
      output += "\n[truncated]\n";
    auto status = run_libgit_tool("git_read", R"({"operation":"status","reference":"","limit":20})", opt.root,
                                  false, opt.policy.sandbox);
    auto rows = status.exit_code ? std::optional<Json>{}
                                 : parse_json(status.output.substr(status.output.find('\n') + 1));
    if (rows && rows->get("entries") && !rows->get("entries")->items.empty()) {
      output += "\n-- status --\n";
      for (const auto &row : rows->get("entries")->items)
        if (row.get("path"))
          output += row.get("path")->str() + "\n";
    }
    if (rows && rows->get("truncated") && rows->get("truncated")->value == "true")
      output += "\n[status truncated]\n";
    if (status.exit_code)
      output += "\n-- status error --\n" + status.output;
    say(output.empty() ? "No git diff." : output, status.exit_code != 0);
    return Action::Handled;
  }
  return Action::Unhandled;
}
