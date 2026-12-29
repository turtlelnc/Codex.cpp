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
void report(const std::string &id, const std::string &name, const std::string &status, const Metrics &m) {
  session.emit(EventKind::TaskState, json_dump(obj({{"id", str(id)},
                                                    {"parent", str(parent)},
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
  bool parallel = text(config, "schedule", "auto") != "serial" && jobs.size() > 1;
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
  auto invoke = [&](size_t i, bool worker) -> ToolResult {
    try {
      return run(agents.at(jobs[i].agent), jobs[i].task, policy, worker, metrics[i]);
    } catch (const std::exception &e) {
      return {2, e.what()};
    }
  };
  auto finish = [&](size_t i) {
    if (results[i].exit_code == 130)
      cancelled = true;
    report(ids[i], jobs[i].agent,
           results[i].exit_code == 130 ? "cancelled"
           : results[i].exit_code      ? "failed"
                                       : "completed",
           metrics[i]);
  };
  size_t i = 0;
  while (i < jobs.size() && !cancelled) {
    const size_t start = i;
    std::map<std::string, int> hosts;
    std::vector<std::future<ToolResult>> pending;
    while (parallel && i < jobs.size() && pending.size() < 4) {
      const auto &node = agents.at(jobs[i].agent);
      auto api = client(node);
      if (api.chatgpt_auth || specs(node, api.style == ApiStyle::ChatCompletions) != "[]" ||
          ++hosts[api.base_url] > 2)
        break;
      report(ids[i], jobs[i].agent, "running", metrics[i]);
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
      for (size_t j = 0; j < pending.size(); ++j) {
        while (pending[j].wait_for(std::chrono::milliseconds(100)) != std::future_status::ready) {
          if (tui && busy_input && busy_input("", 0))
            cancelled = true;
#if !defined(_WIN32)
          if (tui_interrupt_requested)
            cancelled = true;
#endif
        }
        results[start + j] = pending[j].get();
        finish(start + j);
      }
    }
  }
  while (i < jobs.size())
    finish(i++);
  return results;
}
