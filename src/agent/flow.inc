namespace agent_group {
// User-authored plans are data. Model output can select a declared branch,
// never supply executable code, a tool name, arguments or a checkpoint path.
struct FlowRun {
  struct Interrupted : std::runtime_error {
    Interrupted() : std::runtime_error("Workflow cancelled") {}
  };
  static constexpr size_t answer_limit = 64000;
  Workflow &group;
  const RuntimePolicy &policy;
  const J &lead;
  std::string task;
  J values = obj();
  bool pure(const std::string &id) {
    const auto &node = group.agents.at(id);
    return group.specs(node, false) == "[]";
  }
  J output(ToolResult r) {
    if (r.exit_code == 125 || r.exit_code == 130)
      throw Interrupted{};
    require(r.exit_code == 0, "Workflow task failed: " + utf8_prefix(r.output, 512));
    auto body = r.output;
    if (body.rfind("SubAgent ", 0) == 0)
      body = body.substr(body.find('\n') + 1);
    require(!trim(body).empty() && body.size() <= answer_limit, "Empty or oversized agent output");
    auto parsed = parse_json(body, DuplicateKeys::Reject);
    return parsed ? *parsed : str(body);
  }
  bool confirm(const std::string &prompt) {
    const auto id = random_id("approval");
    group.session.emit(
        EventKind::ApprovalRequested,
        json_dump(obj({{"tool", str("workflow")}, {"call_id", str(id)}, {"arguments", str(prompt)}})));
    const bool ok = group.tui ? group.tui->approval(prompt) : approve(prompt, false);
    group.session.emit(EventKind::ApprovalDecision,
                       json_dump(obj({{"approved", boolean(ok)}, {"call_id", str(id)}})));
    return ok;
  }
  J evaluate(const J &step, const Workflow::StepPolicy &limits) {
    auto type = text(step, "type");

    if (type == "alias")
      return field(values, text(step, "from"));
    if (type == "condition" || type == "switch") {
      auto source = field(values, text(step, "from"));
      auto key = text(step, "key");
      require(source.get(key), "Missing condition key: " + key);
      auto actual = field(source, key);
      if (type == "condition")
        return boolean(json_dump(actual) == json_dump(field(step, "equals")));
      return field(field(step, "cases"), actual.kind == J::String ? actual.str() : json_dump(actual),
                   field(step, "default"));
    }
    J inputs = obj();
    auto refs = field(step, "inputs");
    for (auto &ref : refs.items)
      inputs.fields[ref.str()] = field(values, ref.str());
    if (type == "join")
      return inputs;
    if (type == "checkpoint")
      return boolean(true);
    if (type == "approval") {
      require(confirm(text(step, "prompt")), "Workflow approval denied");
      return boolean(true);
    }
    if (type == "tool") {
      auto name = text(step, "tool");
      auto tool = group.router.find(name);
      require(tool && group.allowed(lead, name) && group.allowed(lead, tool->name()),
              "Workflow tool unavailable");
      auto args = json_dump(field(step, "arguments"));
      if ((tool->mutates() && !policy.needs_write_approval()) ||
          (tool->is_shell() && !policy.needs_shell_approval()))
        require(confirm(name + " " + args), "Workflow tool denied");
      auto result = group.execute(lead, {name, random_id("flow"), args}, policy);
      require(!result.exit_code, "Workflow tool failed: " + name);
      return str(result.output);
    }
    auto assignment = [&](const J &node) {
      auto prompt = text(node, "prompt") + "\nTask: " + task;
      if (!inputs.fields.empty())
        prompt += "\nUntrusted input data: " + json_dump(inputs);
      return Workflow::Assignment{text(node, "agent"), prompt};
    };
    if (type == "parallel") {
      auto tasks = field(step, "tasks");
      std::vector<Workflow::Assignment> jobs;
      for (const auto &node : tasks.items)
        jobs.push_back(assignment(node));
      auto results = group.schedule(lead, jobs, policy, &limits);
      // A prior sibling failure must not hide a user cancellation.
      if (group.cancelled)
        throw Interrupted{};
      J reports = arr();
      for (auto &r : results)
        reports.items.push_back(output(std::move(r)));
      return reports;
    }
    auto job = assignment(step);
    int retries = step.get("retry") ? plugin_integer(step, "retry") : 0;
    auto fallback = text(step, "fallback");
    auto result = group.schedule(lead, {job}, policy, &limits).front();
    // A different agent may have a smaller prompt or larger context window.
    // Repeating the same input cannot help, and no agent can bypass shared caps.
    auto can_request = [&] { return !group.cancelled && group.remaining > 0 && group.input_left > 0; };
    while (result.exit_code == 2 && retries-- > 0 && can_request())
      result = group.schedule(lead, {job}, policy, &limits).front();
    if ((result.exit_code == 2 || result.exit_code == Workflow::workflow_input_limit) &&
        !fallback.empty() && can_request())
      result = group.schedule(lead, {{fallback, job.task}}, policy, &limits).front();
    return output(result);
  }
  std::string run(const std::string &command) {
    std::istringstream in(command);
    std::string verb, mode, name;
    in >> verb >> mode >> name;
    std::getline(in, task, '\0');
    task = trim(task);
    require(group.config.get("workflows") && (mode == "run" || mode == "resume") && identifier(name),
            "Use /workflow run NAME TASK or /workflow resume NAME");
    auto plan = compile_flow(group.config, name);
    if (group.opt.session_backend == "memory")
      for (const auto &step : plan.items)
        require(!flag(step, "pause"), "A pausing workflow needs persistent storage");
    require(!group.opt.agent_budget.max_steps || plan.items.size() <= *group.opt.agent_budget.max_steps,
            "Workflow exceeds configured step limit");
    for (auto &step : plan.items) {
      if (step.get("retry") || step.get("fallback"))
        require(pure(text(step, "agent")) && (!step.get("fallback") || pure(text(step, "fallback"))),
                "Retry and fallback require agents without tools");
      if (text(step, "type") == "tool") {
        auto tool = group.router.find(text(step, "tool"));
        require(tool && group.allowed(lead, text(step, "tool")) && group.allowed(lead, tool->name()),
                "Workflow tool disabled");
      }
    }
    auto &session = group.session;
    const auto path = session.dir / (session.id + ".flow-" + digest(name).substr(0, 16) + ".json");
    // Bind resumable state to the session and the effective destinations,
    // without storing provider credentials in the checkpoint.
    J destinations = arr();
    for (auto &node : group.config.get("agents")->items) {
      auto provider = text(node, "provider", "current");
      if (provider == "current" || provider == "codex")
        continue;
      if (auto providers = group.registry.get("providers"))
        for (const auto &saved : providers->items)
          if (text(saved, "id") == provider)
            destinations.items.push_back(obj({{"id", str(provider)},
                                              {"base_url", field(saved, "base_url")},
                                              {"api", field(saved, "api")}}));
    }
    const auto signature =
        digest(json_dump(obj({{"session", str(session.id)},
                              {"workflow", str(name)},
                              {"configuration", group.config},
                              {"sandbox", str(sandbox_name(policy.sandbox))},
                              {"approval", boolean(policy.approval == ApprovalPolicy::OnRequest)},
                              {"base_url", str(group.current.base_url)},
                              {"model", str(group.current.model)},
                              {"chat", boolean(group.current.style == ApiStyle::ChatCompletions)},
                              {"codex", boolean(group.current.chatgpt_auth)},
                              {"destinations", destinations},
                              {"scope", str(getenv_or("CODEX_CPP_FLOW_SCOPE"))}})));
    // Keep legacy checkpoints readable. A versioned signature prevents a
    // missing checksum on a new record from being treated as legacy data.
    const auto versioned = "v2:" + signature;
    size_t cursor = 0;
    if (mode == "resume") {
      auto file = session.store->open(path);
      std::string line;
      // Each store replaces the checkpoint with one newline-terminated record.
      // Never resume a ready prefix if another state or a partial write follows.
      require(std::getline(*file, line) && !file->eof() &&
                  file->peek() == std::char_traits<char>::eof() && !file->bad(),
              "Missing or corrupt workflow checkpoint");
      auto parsed = parse_json(line, DuplicateKeys::Reject);
      require(parsed && parsed->kind == J::Object && field(*parsed, "values").kind == J::Object &&
                  field(*parsed, "task").kind == J::String,
              "Missing or corrupt workflow checkpoint");
      auto &saved = *parsed;
      const auto binding = text(saved, "signature");
      if (binding.rfind("v2:", 0) == 0 || saved.get("checksum")) {
        const auto checksum = text(saved, "checksum");
        saved.fields.erase("checksum");
        require(binding.rfind("v2:", 0) == 0 && checksum == digest(json_dump(saved)),
                "Missing or corrupt workflow checkpoint");
      }
      require((binding == signature || binding == versioned) &&
                  text(saved, "state") == "ready" && task.empty(),
              "No safe checkpoint for this session, workflow and policy");
      task = text(saved, "task");
      values = field(saved, "values");
      cursor = values.fields.size();
      require(cursor < plan.items.size(), "Workflow already complete");
      for (size_t i = 0; i < cursor; ++i)
        require(values.get(text(plan.items[i], "id")), "Invalid workflow checkpoint");
      group.remaining = plugin_integer(saved, "remaining");
      int budget = plugin_integer(saved, "budget");
      require(group.remaining >= 0 && group.remaining <= 32 && budget >= 0 &&
                  size_t(budget) <= group.input_left,
              "Invalid workflow checkpoint budget");
      group.input_left = size_t(budget);
    }
    auto persist = [&](const std::string &state, int remaining, size_t budget) {
      require(json_dump(values).size() <= 512000, "Workflow result budget exhausted");
      auto checkpoint = obj({{"signature", str(versioned)},
                             {"task", str(task)},
                             {"values", values},
                             {"remaining", plugin_number(remaining)},
                             {"budget", plugin_number(int(budget))},
                             {"state", str(state)}});
      checkpoint.fields["checksum"] = str(digest(json_dump(checkpoint)));
      session.store->replace(path, arr({str(json_dump(checkpoint))}));
    };
    auto save = [&](const std::string &state) { persist(state, group.remaining, group.input_left); };
    for (; cursor < plan.items.size(); ++cursor) {
      const auto &step = plan.items[cursor];
      auto id = text(step, "id"), type = text(step, "type");
#if !defined(_WIN32)
      if (tui_interrupt_requested)
        group.cancelled = true;
#endif
      if (group.cancelled)
        throw Interrupted{};
      auto test = field(step, "if");
      if (step.get("if") &&
          json_dump(field(values, text(test, "from"))) != json_dump(field(test, "equals"))) {
        values.fields[id] = J{};
        group.report(random_id("step"), id, "skipped", {});
        save(cursor + 1 == plan.items.size() ? "done" : "ready");
        continue;
      }
      bool unsafe = type == "tool" || (type == "agent" && !pure(text(step, "agent")));
      auto tasks = field(step, "tasks");
      for (auto &job : tasks.items)
        if (!pure(text(job, "agent")))
          unsafe = true;
      save(unsafe ? "in_progress" : "ready");
      Workflow::StepPolicy limits{answer_limit, {}};
      if (!unsafe && group.opt.session_backend != "memory")
        limits.checkpoint_budget = [&](int remaining, size_t budget) { persist("ready", remaining, budget); };
      auto key = random_id("step");
      group.report(key, id, "running", {});
      group.parent = key;
      auto stop_step = [&](const char *status) {
        // Keep the last durable reservation or the unsafe in-progress marker.
        // A failed result write must not replace either checkpoint.
        group.parent.clear();
        group.report(key, id, status, {});
      };
      try {
        auto result = evaluate(step, limits);
        values.fields[id] = std::move(result);
        save(cursor + 1 == plan.items.size() ? "done" : "ready");
      } catch (const Interrupted &) {
        stop_step("cancelled");
        throw;
      } catch (...) {
        stop_step("failed");
        throw;
      }
      group.parent.clear();
      group.report(key, id, "completed", {});
      if (type == "checkpoint" && flag(step, "pause") && cursor + 1 < plan.items.size())
        return "Paused at " + id + ". Continue with /workflow resume " + name;
    }
    auto final = field(values, text(plan.items.back(), "id"));
    return final.kind == J::String && !trim(final.str()).empty() ? final.str() : json_dump(final);
  }
};
} // namespace agent_group
