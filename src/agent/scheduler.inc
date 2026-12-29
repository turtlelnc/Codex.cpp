// Included in Workflow. Only leaf network requests cross threads. The caller
// owns approvals, plugins with mutable state, journaling and presentation.
struct Assignment {
  std::string agent, task;
};
struct Metrics {
  size_t input = 0, output = 0;
  int requests = 0;
};
std::mutex budget_lock;
size_t input_left = 1000000;
std::atomic<bool> cancelled{false};
std::string parent;
bool reserve(Metrics &m, size_t input) {
  std::lock_guard<std::mutex> lock(budget_lock);
  if (cancelled || remaining <= 0 || input > input_left)
    return false;
  --remaining;
  input_left -= input;
  m.input += input;
  ++m.requests;
  return true;
}
void report(const std::string &id, const std::string &name, const std::string &status, const Metrics &m,
            bool controllable = false, const std::string &preview = "") {
  session.emit(EventKind::TaskState, json_dump(obj({{"id", str(id)},
                                                    {"parent", str(parent)},
                                                    {"controllable", boolean(controllable)},
                                                    {"preview", str(utf8_prefix(preview, 2048))},
                                                    {"agent", str(name)},
                                                    {"status", str(status)},
                                                    {"requests", plugin_number(m.requests)},
                                                    {"input_tokens", plugin_number(int(m.input))},
                                                    {"output_tokens", plugin_number(int(m.output))}})));
  if (tui)
    tui->render("Agent " + name + " " + status);
}
bool direct(const J &lead, const std::string &id) const {
  auto children = lead.get("children");
  return children && std::any_of(children->items.begin(), children->items.end(),
                                 [&](const J &child) { return child.str() == id; });
}
std::vector<ToolResult> schedule(const J &lead, const std::vector<Assignment> &jobs,
                                 const RuntimePolicy &policy) {
  require(!jobs.empty() && jobs.size() <= 16, "Expected 1-16 assignments");
  for (const auto &job : jobs)
    require(direct(lead, job.agent) && !trim(job.task).empty() && job.task.size() <= 32000,
            "Invalid delegated task or agent is not a direct child");
  auto channel = getenv_or("CODEX_CPP_TASK_CHANNEL");
  bool control = identifier(channel);
  auto mode = text(config, "schedule", "auto");
  bool parallel = control || (mode != "serial" && jobs.size() > 1);
  const size_t width = mode == "serial" ? 1 : mode == "parallel" ? 4 : 2;
  for (auto &s : plugin_runtime().inspect())
    if (s.name == "model.request" && s.layers.size() > 1)
      parallel = false;
  std::vector<ToolResult> results(jobs.size(), ToolResult{130, "Cancelled"});
  std::vector<Metrics> metrics(jobs.size());
  std::vector<std::string> ids;
  for (const auto &j : jobs) {
    ids.push_back(random_id("task"));
    report(ids.back(), j.agent, "queued", Metrics{});
  }
  auto action = [&](size_t i) {
    if (!control)
      return std::string{};
    auto path = own_auth_path().parent_path() / ("task-" + channel + ".json");
    return text(read_json(path), ids[i]);
  };
  auto invoke = [&](size_t i, bool worker) -> ToolResult {
    try {
      auto poll = [&]() {
        if (worker && control) {
          const auto command = action(i);
          if (command == "cancel" || command == "retry")
            throw std::runtime_error("Task interrupted");
        }
      };
      auto r = run(agents.at(jobs[i].agent), jobs[i].task, policy, worker, metrics[i], poll);
      // A pause holds delivery, without blocking the provider socket.
      if (worker && control) {
        auto command = action(i);
        while (command == "pause" && !cancelled) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
          command = action(i);
        }
        if (command == "cancel")
          return {125, "Cancelled by user"};
        if (command == "retry" && !cancelled)
          return run(agents.at(jobs[i].agent), jobs[i].task, policy, true, metrics[i], [&]() {
            if (action(i) == "cancel")
              throw std::runtime_error("Cancelled");
          });
      }
      return r;
    } catch (const std::exception &e) {
      return {2, e.what()};
    }
  };
  auto finish = [&](size_t i) {
    if (results[i].exit_code == 130)
      cancelled = true;
    report(ids[i], jobs[i].agent,
           (results[i].exit_code == 130 || results[i].exit_code == 125) ? "cancelled"
           : results[i].exit_code                                       ? "failed"
                                                                        : "completed",
           metrics[i], false, results[i].output);
  };
  size_t i = 0;
  while (i < jobs.size() && !cancelled) {
    const size_t start = i;
    std::map<std::string, int> hosts;
    std::vector<std::future<ToolResult>> pending;
    while (parallel && i < jobs.size() && pending.size() < width) {
      const auto &node = agents.at(jobs[i].agent);
      auto api = client(node);
      if (api.chatgpt_auth || specs(node, api.style == ApiStyle::ChatCompletions) != "[]" ||
          ++hosts[api.base_url] > 2)
        break;
      report(ids[i], jobs[i].agent, "running", metrics[i], control, jobs[i].task);
      pending.emplace_back(std::async(std::launch::async, invoke, i, true));
      ++i;
    }
    if (pending.empty()) {
      report(ids[i], jobs[i].agent, "running", metrics[i]);
      auto old = parent;
      parent = ids[i];
      results[i] = invoke(i, false);
      parent = old;
      finish(i++);
    } else {
      for (size_t waiting = pending.size(); waiting;) {
        for (size_t j = 0; j < pending.size(); ++j) {
          if (!pending[j].valid() ||
              pending[j].wait_for(std::chrono::milliseconds(0)) != std::future_status::ready)
            continue;
          results[start + j] = pending[j].get();
          finish(start + j);
          --waiting;
        }
        if (!waiting)
          break;
        if (tui && busy_input && busy_input("", 0))
          cancelled = true;
#if !defined(_WIN32)
        if (tui_interrupt_requested)
          cancelled = true;
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
      }
    }
  }
  while (i < jobs.size())
    finish(i++);
  return results;
}
