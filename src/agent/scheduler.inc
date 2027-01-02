// Included in Workflow. Only leaf network requests cross threads. The caller
// owns approvals, plugins with mutable state, journaling and presentation.
// No UI, plugin preparation or workspace operations on provider threads.
struct HostQueue {
  std::mutex mutex;
  std::deque<std::packaged_task<void()>> calls;
  std::atomic<bool> stopped{false};
  void dispatch(std::function<void()> fn) {
    std::packaged_task<void()> task(std::move(fn));
    auto result = task.get_future();
    {
      std::lock_guard<std::mutex> guard(mutex);
      if (stopped)
        throw std::runtime_error("Scheduler closed");
      calls.push_back(std::move(task));
    }
    result.get();
  }
  void drain() {
    std::deque<std::packaged_task<void()>> ready;
    {
      std::lock_guard<std::mutex> guard(mutex);
      ready.swap(calls);
    }
    for (auto &f : ready)
      f();
  }
  void close() {
    std::lock_guard<std::mutex> guard(mutex);
    stopped = true;
    calls.clear(); // release any futures waiting for a host that is unwinding
  }
};
bool concurrent_leaf(const J &node) const {
  auto tools = parse_json(specs(node, false));
  if (!tools)
    return false;
  for (const auto &tool : tools->items) {
    const auto name = text(tool, "name");
    if (name != "read_file" && name != "list_dir")
      return false;
    auto actual = router.find(name);
    if (!actual || actual->is_shell() || actual->mutates())
      return false;
  }
  return true;
}
struct Assignment {
  std::string agent, task;
};
struct StepPolicy {
  size_t answer_limit;
  std::function<void(int, size_t)> checkpoint_budget;
};
struct Metrics {
  size_t input = 0, output = 0;
  int requests = 0;
};
std::mutex budget_lock;
size_t input_left = 1000000;
std::atomic<bool> cancelled{false};
std::string parent;
bool reserve(Metrics &m, size_t input, const StepPolicy *flow) {
  std::lock_guard<std::mutex> lock(budget_lock);
  if (cancelled || remaining <= 0 || input > input_left)
    return false;
  // A stopped child may never get to save the result. Persist the reservation
  // before sending, and leave the in-memory counters alone if it fails.
  if (flow && flow->checkpoint_budget)
    flow->checkpoint_budget(remaining - 1, input_left - input);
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
                                 const RuntimePolicy &policy, const StepPolicy *flow = nullptr) {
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
  std::vector<ToolResult> results(jobs.size(), ToolResult{130, "Cancelled before starting"});
  std::vector<Metrics> metrics(jobs.size());
  std::vector<std::string> ids;
  for (const auto &j : jobs) {
    ids.push_back(random_id("task"));
    report(ids.back(), j.agent, "queued", Metrics{});
  }
  const auto control_path = control ? own_auth_path().parent_path() / ("task-" + channel + ".json")
                                    : fs::path{};
  auto controls = [&](size_t i) {
    return field(read_json(control_path), ids[i]);
  };
  HostQueue host;
  auto invoke = [&](size_t i, bool worker) -> ToolResult {
    try {
      bool retried = false;
      for (;;) {
        auto retry_requested = [&](const J &state) {
          return flag(state, "retry") && !retried;
        };
        auto interrupted = [&](const J &state) {
          return text(state, "action") == "cancel" || retry_requested(state);
        };
        auto poll = [&]() {
          if (host.stopped || (worker && control && interrupted(controls(i))))
            throw std::runtime_error("Task interrupted");
        };
        ToolResult result;
        try {
          result = run(agents.at(jobs[i].agent), jobs[i].task, policy, worker ? &host : nullptr,
                       metrics[i], poll, flow);
        } catch (const std::exception &) {
          if (!worker || !control || !interrupted(controls(i)))
            throw;
          result = {125, "Interrupted by user"};
        }
        if (cancelled)
          return {130, "Interrupted"};
        if (!worker || !control)
          return result;
        auto state = controls(i);
        while (text(state, "action") == "pause" && !retry_requested(state) &&
               !cancelled && !host.stopped) {
          std::this_thread::sleep_for(std::chrono::milliseconds(100));
          state = controls(i);
        }
        if (cancelled)
          return {130, "Interrupted"};
        if (host.stopped)
          return {2, "Scheduler closed"};
        if (text(state, "action") == "cancel")
          return {125, "Cancelled by user"};
        if (!retry_requested(state))
          return result;
        retried = true;
      }
    } catch (const std::exception &e) {
      if (cancelled)
        return {130, "Interrupted"};
      return {2, e.what()};
    }
  };
  auto finish = [&](size_t i) {
    // Ordinary batches return partial reports. A workflow step needs all
    // results, so release paused peers and stop dispatching the next batch.
    if (results[i].exit_code == 130 || (flow && results[i].exit_code == 125))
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
    // Allocation must precede launch because a temporary async future can join
    // a worker waiting for this host to drain the queue.
    pending.reserve(width);
    struct StopOnFailure {
      HostQueue &host;
      int depth = std::uncaught_exceptions();
      ~StopOnFailure() {
        if (std::uncaught_exceptions() > depth)
          host.close();
      }
    } guard{host};
    while (parallel && i < jobs.size() && pending.size() < width) {
      const auto &node = agents.at(jobs[i].agent);
      std::optional<ApiClient> api;
      try {
        api = client(node);
      } catch (const std::runtime_error &) {
        // Let invoke report the failed assignment alongside its siblings.
        break;
      }
      if (api->chatgpt_auth || !concurrent_leaf(node) || ++hosts[api->base_url] > 2)
        break;
      try {
        pending.emplace_back(std::async(std::launch::async, invoke, i, true));
      } catch (const std::system_error &) {
        // If a worker cannot be started, drain this batch or run serially.
        break;
      }
      report(ids[i], jobs[i].agent, "running", {}, control, jobs[i].task);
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
        host.drain();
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
