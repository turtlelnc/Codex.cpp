// The callback must never outlive the frontend or a failed tool invocation.
class BusyInputScope {
  std::optional<FrontendBridge> &front;
  decltype(busy_input) previous;

public:
  BusyInputScope(std::optional<FrontendBridge> &frontend, std::optional<TuiRenderer> &tui)
      : front(frontend), previous(std::move(busy_input)) {
    if (front && front->active) {
      front->busy = true;
      front->cancel = false;
      busy_input = [this](const char *, size_t) {
        front->pump();
        return front->cancel;
      };
    } else if (tui) {
      busy_input = [&tui](const char *keys, size_t count) { return tui->receive_busy_input(keys, count); };
    } else
      busy_input = {};
  }
  BusyInputScope(const BusyInputScope &) = delete;
  BusyInputScope &operator=(const BusyInputScope &) = delete;
  ~BusyInputScope() {
    busy_input = std::move(previous);
    if (front)
      front->busy = false;
  }
};
