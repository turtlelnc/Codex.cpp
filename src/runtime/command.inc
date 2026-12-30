struct CommandResult {
  int exit_code = -1;
  std::string output;
};

static bool contains_plain_escape(const char *keys, size_t count) {
  for (size_t i = 0; i < count; ++i) {
    // CSI and SS3 sequences (e.g. arrow keys) also start with Esc.
    if (keys[i] == 27 && (i + 1 == count || (keys[i + 1] != '[' && keys[i + 1] != 'O')))
      return true;
  }
  return false;
}

class ProcessInterruptMonitor {
  const bool watch;
  TerminalInputScope terminal;

public:
  explicit ProcessInterruptMonitor(bool enabled) : watch(enabled), terminal(enabled) {}
  bool requested() const {
    if (watch && busy_input && busy_input("", 0))
      return true;
#if !defined(_WIN32)
    if (tui_interrupt_requested)
      return true;
    if (terminal.active() && !busy_input) {
      pollfd input{STDIN_FILENO, POLLIN, 0};
      if (::poll(&input, 1, 0) > 0) {
        char keys[64];
        auto n = ::read(STDIN_FILENO, keys, sizeof keys);
        return n > 0 && contains_plain_escape(keys, static_cast<size_t>(n));
      }
    }
#endif
    return false;
  }
};

static CommandResult run_capture_interruptible(const std::string &command, size_t limit,
                                               const std::function<void()> &on_tick, bool watch_escape,
                                               ProcessPolicy policy = {}) {
  using Clock = std::chrono::steady_clock;
  CommandResult result;
  ManagedProcess process;
  std::string error;
  if (!process.start(shell_argv(command), policy, error, true))
    return {126, error};
  process.close_input();

  {
    ProcessInterruptMonitor interrupts(watch_escape);
    auto last_tick = Clock::now();
    const auto deadline = last_tick + std::chrono::minutes(5);
    char bytes[4096];
    for (;;) {
      if (interrupts.requested())
        return {130, "Interrupted by Esc"};

      const int n = process.receive(bytes, sizeof bytes, 100);
      if (n < 0)
        break;
      // Keep draining the pipe even after reaching the capture limit.
      if (n > 0 && result.output.size() < limit)
        result.output.append(bytes, std::min<size_t>(n, limit - result.output.size()));

      const auto now = Clock::now();
      if (now >= deadline)
        return {124, "Process exceeded 5 minute deadline"};
      if (on_tick && now - last_tick >= std::chrono::seconds(1)) {
        on_tick();
        last_tick = now;
      }
    }
  }

  result.exit_code = process.wait(1000);
  if (result.exit_code < 0) {
    process.stop();
    result.exit_code = 124;
  }
  if (result.output.size() >= limit)
    result.output += "\n[truncated]";
  return result;
}
static CommandResult run_capture(const std::string &command, size_t limit = 200000,
                                 ProcessPolicy policy = {}) {
  return run_capture_interruptible(command, limit, {}, false, std::move(policy));
}
