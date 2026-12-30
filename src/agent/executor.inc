// A replacement may return {"answer":"..."} and emit text without owning
// the journal, frontend, or lifecycle protocol. Legacy exit_code stays opaque.
class ManagedTurn {
  Session &session;
  std::string prompt, sandbox;
  bool continuing;
  bool started = false, finished = false;

  void begin() {
    if (started)
      return;
    if (!session.close_unconfirmed_calls() ||
        (!continuing && !session.record_item(json_dump(plugin_object(
                            {{"role", plugin_string("user")}, {"content", plugin_string(prompt)}})))))
      throw std::runtime_error("Cannot record managed turn");
    if (!continuing && !session.append_transcript("\n[user]\n" + prompt + "\n"))
      throw std::runtime_error("Cannot save managed transcript");
    started = true;
    session.emit(EventKind::TurnStarted, json_dump(plugin_object({{"task", plugin_string(prompt)},
                                                                  {"sandbox", plugin_string(sandbox)}})));
  }

public:
  ManagedTurn(Session &s, std::string task, std::string mode, bool resume)
      : session(s), prompt(std::move(task)), sandbox(std::move(mode)), continuing(resume) {}
  bool active() const { return started; }
  void delta(const std::string &kind, const std::string &value) {
    if (kind != "model.delta" && kind != "model.reasoning.delta")
      throw std::runtime_error("Unsupported managed turn event");
    begin();
    session.emit(kind == "model.delta" ? EventKind::ModelDelta : EventKind::ModelReasoningDelta,
                 json_dump(plugin_object({{"text", plugin_string(value)}})));
  }
  void complete(const std::string &answer) {
    if (trim(answer).empty())
      throw std::runtime_error("Missing managed turn answer");
    begin();
    if (!session.record_item(json_dump(
            plugin_object({{"role", plugin_string("assistant")}, {"content", plugin_string(answer)}}))) ||
        !session.append_transcript("\n[assistant final]\n" + answer + "\n"))
      throw std::runtime_error("Cannot save managed answer");
    session.emit(EventKind::TurnCompleted, R"({"status":"completed","steps":1})");
    finished = true;
  }
  ~ManagedTurn() {
    if (started && !finished) {
      try {
        session.emit(EventKind::TurnCompleted, R"({"status":"error"})");
      } catch (...) {
      }
    }
  }
};
