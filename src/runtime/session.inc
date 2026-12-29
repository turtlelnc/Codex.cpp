// Keep only a bounded display tail in memory; it must never replace the disk log.
static constexpr size_t transcript_tail_limit = 2'000'000;
static std::string transcript_tail(const fs::path &path) {
  std::ifstream file(path, std::ios::binary);
  if (!file)
    return {};
  file.seekg(0, std::ios::end);
  auto length = file.tellg();
  if (length < 0)
    return {};
  const auto count = std::min<uint64_t>(static_cast<uint64_t>(length), transcript_tail_limit);
  file.seekg(length - static_cast<std::streamoff>(count));
  std::string tail(static_cast<size_t>(count), '\0');
  file.read(tail.data(), static_cast<std::streamsize>(count));
  tail.resize(static_cast<size_t>(file.gcount()));
  size_t first = 0;
  while (first < tail.size() && (static_cast<unsigned char>(tail[first]) & 0xc0) == 0x80)
    ++first;
  tail.erase(0, first);
  return tail;
}
// ---------- rollout/session ----------
namespace portable {
struct Lease;
} // namespace portable
static std::function<void(const std::string &)> session_observer;
enum class EventKind {
  SessionStarted,
  SessionResumed,
  TurnStarted,
  ModelDelta,
  ModelReasoningDelta,
  ModelActivity,
  ModelOutput,
  ToolRequested,
  ApprovalRequested,
  ApprovalDecision,
  ToolStarted,
  ToolCompleted,
  TurnCompleted,
  Error
};
static const char *event_name(EventKind k) {
  switch (k) {
  case EventKind::SessionStarted:
    return "session.started";
  case EventKind::SessionResumed:
    return "session.resumed";
  case EventKind::TurnStarted:
    return "turn.started";
  case EventKind::ModelActivity:
    return "model.activity";
  case EventKind::ModelReasoningDelta:
    return "model.reasoning.delta";
  case EventKind::ModelDelta:
    return "model.delta";
  case EventKind::ModelOutput:
    return "model.output";
  case EventKind::ToolRequested:
    return "tool.requested";
  case EventKind::ApprovalRequested:
    return "approval.requested";
  case EventKind::ApprovalDecision:
    return "approval.decision";
  case EventKind::ToolStarted:
    return "tool.started";
  case EventKind::ToolCompleted:
    return "tool.completed";
  case EventKind::TurnCompleted:
    return "turn.completed";
  case EventKind::Error:
    return "error";
  }
  return "unknown";
}
// Context checkpoints live in the append-only journal but are never API input
// items or user messages. The original conversation and tool logs stay intact.
static std::optional<std::vector<std::string>> checkpoint_context(const Json &record) {
  auto type = record.get("type");
  if (!type || type->str() != "codex_context_checkpoint")
    return {};
  auto version = record.get("version"), list = record.get("items");
  if (!version || version->kind != Json::Other || version->value != "1" || !list || list->kind != Json::Array)
    throw std::runtime_error("Invalid context checkpoint");
  std::vector<std::string> context;
  for (const auto &item : list->items) {
    if (item.kind != Json::Object ||
        (item.get("type") && item.get("type")->str() == "codex_context_checkpoint"))
      throw std::runtime_error("Invalid context checkpoint item");
    context.push_back(json_dump(item));
  }
  return context;
}
struct SessionEvents {
  using Listener = std::function<void(const std::string &)>;
  std::vector<Listener> listeners;
  void publish(const std::string &line) const {
    if (session_observer) session_observer(line);
    for (const auto &notify : listeners) notify(line);
  }
};
struct Session {
  SessionEvents events;
  fs::path root;
  fs::path dir;
  fs::path events_path;
  fs::path transcript_path;
  fs::path items_path;
  fs::path meta_path;
  std::string id;
  bool echo_json = false;
  std::string transcript, storage_error;
  std::unique_ptr<portable::Lease> lease;
  void release_lock();
  size_t estimated_tokens = 0;
  std::vector<std::string> items; // Current model context; restored by replaying journal checkpoints
  size_t context_bytes() const {
    size_t n = 0;
    for (const auto &item : items) {
      n += item.size();
      size_t pos = 0;
      while ((pos = item.find("data:image/", pos)) != std::string::npos) {
        const size_t end = item.find('"', pos);
        if (end == std::string::npos)
          break;
        if (end - pos > 1000)
          n -= end - pos - 1000; // image bytes are not text tokens
        pos = end;
      }
    }
    return n;
  }
  bool record_item(const std::string &item) {
    try {
      auto value = parse_json(item);
      if (!value || value->kind != Json::Object)
        return false;
      auto result = plugin_call(
          "journal.append",
          plugin_object({{"path", plugin_string(items_path.u8string())}, {"item", plugin_string(item)}}),
          [&](const Json &request, const plugin::Emit &) {
            if (plugin_text(request, "path") != items_path.u8string())
              throw std::runtime_error("Journal path changed");
            auto stored = request.get("item");
            auto parsed =
                stored && stored->kind == Json::String ? parse_json(stored->str()) : std::optional<Json>{};
            if (!parsed || parsed->kind != Json::Object)
              throw std::runtime_error("Invalid journal item");
            (void)checkpoint_context(*parsed);
            std::ofstream file(items_path, std::ios::app | std::ios::binary);
            file << stored->str() << '\n';
            file.flush();
            return plugin_object({{"ok", plugin_bool(bool(file))}, {"item", *stored}});
          });
      if (!plugin_flag(result, "ok"))
        return false;
      auto stored = result.get("item");
      auto parsed =
          stored && stored->kind == Json::String ? parse_json(stored->str()) : std::optional<Json>{};
      if (!parsed || parsed->kind != Json::Object)
        return false;
      apply_journal_item(stored->str(), *parsed);
      return true;
    } catch (const std::exception &e) {
      storage_error = e.what();
      return false;
    } catch (...) {
      return false;
    }
  }
  void apply_journal_item(const std::string &raw, const Json &parsed) {
    auto checkpoint = checkpoint_context(parsed);
    if (checkpoint) {
      items = std::move(*checkpoint);
      estimated_tokens = 0;
      for (const auto &item : items)
        estimated_tokens += estimate_tokens(item);
    } else {
      items.push_back(raw);
      estimated_tokens += estimate_tokens(raw);
    }
  }
  bool checkpoint_items(const std::vector<std::string> &compacted) {
    Json list;
    list.kind = Json::Array;
    for (const auto &raw : compacted) {
      auto item = parse_json(raw);
      if (!item || item->kind != Json::Object)
        return false;
      list.items.push_back(*item);
    }
    const auto record = json_dump(plugin_object({{"type", plugin_string("codex_context_checkpoint")},
                                                 {"version", Json{Json::Other, "1"}},
                                                 {"items", list}}));
    if (record.size() > 12'000'000) {
      storage_error = "Context checkpoint exceeds the journal record limit; original context retained";
      return false;
    }
    return record_item(record);
  }
  bool replace_items(const std::vector<std::string> &compacted) {
    storage_error.clear();
    try {
      Json list;
      list.kind = Json::Array;
      for (const auto &raw : compacted) {
        auto item = parse_json(raw);
        if (!item || item->kind != Json::Object)
          return false;
        list.items.push_back(plugin_string(raw));
      }
      auto result = plugin_call(
          "journal.replace", plugin_object({{"path", plugin_string(items_path.u8string())}, {"items", list}}),
          [&](const Json &request, const plugin::Emit &) {
            if (plugin_text(request, "path") != items_path.u8string())
              throw std::runtime_error("Journal path changed");
            auto values = request.get("items");
            if (!values || values->kind != Json::Array)
              throw std::runtime_error("Invalid journal items");
            // Unique staging name so concurrent writers never share a temporary file.
            fs::path staged = items_path;
            staged += "." + random_id("journal-new");
            {
              std::ofstream file(staged, std::ios::binary | std::ios::trunc);
              if (!file)
                throw std::runtime_error("Cannot stage journal");
              for (const auto &item : values->items) {
                auto parsed = item.kind == Json::String ? parse_json(item.str()) : std::optional<Json>{};
                if (!parsed || parsed->kind != Json::Object)
                  throw std::runtime_error("Invalid journal item");
                file << item.str() << '\n';
              }
              file.flush();
              if (!file)
                throw std::runtime_error("Cannot save journal");
            }
            std::error_code ec;
#if defined(_WIN32)
            // Readers and antivirus scanners can briefly hold a file without delete
            // sharing. Retry only transient lock/access failures, keeping the original
            // intact. Never truncate/unlink the destination to make replacement work.
            DWORD code = ERROR_SUCCESS;
            bool replaced = false;
            for (int attempt = 0; attempt < 40; ++attempt) {
              if (MoveFileExW(staged.c_str(), items_path.c_str(),
                              MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
                replaced = true;
                break;
              }
              code = GetLastError();
              if (code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION &&
                  code != ERROR_ACCESS_DENIED)
                break;
              if (attempt < 39)
                std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            if (!replaced) {
              fs::remove(staged, ec);
              throw std::runtime_error("Cannot replace journal (Windows error " + std::to_string(code) + ")");
            }
#else
            fs::rename(staged, items_path, ec);
            if (ec) {
              fs::remove(staged, ec);
              throw std::runtime_error("Cannot replace journal");
            }
#endif
            return plugin_object({{"ok", plugin_bool(true)}, {"items", *values}});
          });
      if (!plugin_flag(result, "ok"))
        return false;
      auto stored = result.get("items");
      if (!stored || stored->kind != Json::Array)
        return false;
      std::vector<std::string> replacement;
      for (const auto &value : stored->items) {
        auto parsed = value.kind == Json::String ? parse_json(value.str()) : std::optional<Json>{};
        if (!parsed || parsed->kind != Json::Object)
          return false;
        replacement.push_back(value.str());
      }
      items = std::move(replacement);
      estimated_tokens = 0;
      for (const auto &item : items)
        estimated_tokens += estimate_tokens(item);
      return true;
    } catch (const std::exception &e) {
      storage_error = e.what();
      return false;
    } catch (...) {
      storage_error = "Unknown journal replacement error";
      return false;
    }
  }

  void emit(EventKind kind, const std::string &payload = "{}") const {
    std::ostringstream line;
    line << "{\"timestamp\":\"" << json_escape(now_iso8601()) << "\",\"session_id\":\"" << json_escape(id)
         << "\",\"type\":\"" << event_name(kind) << "\",\"payload\":" << payload << "}";
    std::ofstream f(events_path, std::ios::app | std::ios::binary);
    if (f)
      f << line.str() << '\n';
    if (echo_json)
      std::cout << line.str() << '\n' << std::flush;
    events.publish(line.str());
  }
  bool append_transcript(const std::string &text) {
    std::ofstream file(transcript_path, std::ios::binary | std::ios::app);
    if (!file)
      return false;
    file.write(text.data(), static_cast<std::streamsize>(text.size()));
    file.flush();
    if (!file)
      return false;
    transcript += text;
    if (transcript.size() > transcript_tail_limit) {
      size_t first = transcript.size() - transcript_tail_limit;
      while (first < transcript.size() && (static_cast<unsigned char>(transcript[first]) & 0xc0) == 0x80)
        ++first;
      transcript.erase(0, first);
    }
    return true;
  }
  std::pair<std::string, std::string> pending_turn() const {
    std::pair<std::string, std::string> pending;
    std::ifstream f(events_path);
    std::string line;
    while (std::getline(f, line)) {
      auto e = parse_json(line);
      if (!e)
        continue;
      auto type = e->get("type"), payload = e->get("payload");
      if (type && type->str() == "turn.started" && payload) {
        auto task = payload->get("task"), sandbox = payload->get("sandbox");
        pending = {task ? task->str() : "", sandbox ? sandbox->str() : ""};
      } else if (type && type->str() == "turn.completed" && payload) {
        auto status = payload->get("status");
        if (status && status->str() == "completed")
          pending = {};
      }
    }
    return pending;
  }
  bool close_unconfirmed_calls() {
    std::set<std::string> pending;
    for (const auto &raw : items) {
      auto item = parse_json(raw);
      if (!item)
        continue;
      auto type = item->get("type"), id = item->get("call_id");
      if (!type || !id)
        continue;
      if (type->str() == "function_call")
        pending.insert(id->str());
      else if (type->str() == "function_call_output")
        pending.erase(id->str());
    }
    for (const auto &id : pending)
      if (!record_item("{\"type\":\"function_call_output\",\"call_id\":\"" + json_escape(id) +
                       "\",\"output\":\"Interrupted before the result was saved. Execution and side effects "
                       "are UNKNOWN. Inspect workspace state before deciding whether any operation should be "
                       "repeated; do not blindly replay it.\"}"))
        return false;
    return true;
  }
};
static bool lock_session(Session &s, Session *previous, std::string &err);
static void unlock_session(Session &s, Session *previous); // defined after the portable lease is included
static bool init_session(Session &s, const fs::path &root, bool echo_json,
                         const std::optional<std::string> &resume, std::string &err,
                         Session *previous = nullptr) {
  s.items.clear();
  s.estimated_tokens = 0;
  s.transcript.clear();
  s.root = root;
  s.dir = project_session_root(root);
  std::error_code ec;
  fs::create_directories(s.dir, ec);
  if (ec) {
    err = "cannot create session dir: " + ec.message();
    return false;
  }
  s.echo_json = echo_json;
  s.id = resume ? *resume : random_id("session");
  s.events_path = s.dir / (s.id + ".jsonl");
  s.transcript_path = s.dir / (s.id + ".transcript");
  s.items_path = s.dir / (s.id + ".items.jsonl");
  s.meta_path = s.dir / (s.id + ".meta.json");
  if (resume && (s.id.empty() || s.id == "." || s.id == ".." ||
                 s.id.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") !=
                     std::string::npos)) {
    err = "invalid session ID";
    return false;
  }
  // One process owns an open session: concurrent resumes must not interleave
  // transcript rewrites or journal compaction.
  if (!lock_session(s, previous, err))
    return false;
  if (resume) {
    if (!fs::exists(s.transcript_path) && !fs::exists(s.events_path) && !fs::exists(s.items_path)) {
      err = "session not found: " + s.id;
      unlock_session(s, previous);
      return false;
    }
    if (fs::exists(s.transcript_path))
      s.transcript = transcript_tail(s.transcript_path);
    if (fs::exists(s.items_path)) {
      std::ifstream f(s.items_path, std::ios::binary);
      std::string line;
      while (std::getline(f, line)) {
        auto parsed = line.size() <= 12'000'000 ? parse_json(line) : std::optional<Json>{};
        if (!parsed || parsed->kind != Json::Object) {
          err = "invalid session item journal";
          unlock_session(s, previous);
          return false;
        }
        try {
          s.apply_journal_item(line, *parsed);
        } catch (const std::exception &e) {
          err = e.what();
          unlock_session(s, previous);
          return false;
        }
      }
      if (!f.eof()) {
        err = "could not read session item journal";
        unlock_session(s, previous);
        return false;
      }
    } else if (!s.transcript.empty()) {
      // Upgrade old flat transcripts once; subsequent turns use typed items.
      std::ifstream legacy(s.transcript_path, std::ios::binary);
      std::vector<std::string> migrated;
      std::string carry;
      std::vector<char> buffer(1024 * 1024);
      if (!legacy) {
        err = "could not read legacy transcript";
        unlock_session(s, previous);
        return false;
      }
      while (legacy) {
        legacy.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::string part = carry + std::string(buffer.data(), static_cast<size_t>(legacy.gcount()));
        carry.clear();
        if (part.empty())
          break;
        size_t last = part.size() - 1;
        while (last && (static_cast<unsigned char>(part[last]) & 0xc0) == 0x80)
          --last;
        const auto lead = static_cast<unsigned char>(part[last]);
        const size_t need = lead < 128 ? 1 : lead < 224 ? 2 : lead < 240 ? 3 : 4;
        if (!legacy.eof() && part.size() - last < need) {
          carry = part.substr(last);
          part.resize(last);
        }
        if (!part.empty())
          migrated.push_back("{\"role\":\"user\",\"content\":\"" + json_escape(part) + "\"}");
      }
      if (!carry.empty())
        migrated.push_back("{\"role\":\"user\",\"content\":\"" + json_escape(carry) + "\"}");
      if (legacy.bad() || !s.replace_items(migrated)) {
        err = "could not migrate session transcript";
        unlock_session(s, previous);
        return false;
      }
    }
    s.emit(EventKind::SessionResumed, "{\"cwd\":\"" + json_escape(root.string()) + "\"}");
  } else {
    std::ofstream meta(s.meta_path, std::ios::binary | std::ios::trunc);
    if (meta)
      meta << "{\"id\":\"" << json_escape(s.id) << "\",\"created_at\":\"" << json_escape(now_iso8601())
           << "\",\"cwd\":\"" << json_escape(root.string()) << "\"}\n";
    s.emit(EventKind::SessionStarted, "{\"cwd\":\"" + json_escape(root.string()) + "\"}");
  }
  return true;
}
static std::vector<std::string> session_ids(const fs::path &root) {
  const fs::path dir = project_session_root(root);
  std::error_code ec;
  std::vector<fs::path> files;
  if (!fs::exists(dir, ec))
    return {};
  for (const auto &e : fs::directory_iterator(dir, ec))
    if (e.is_regular_file(ec) && e.path().extension() == ".jsonl" &&
        e.path().filename().string().find(".items.jsonl") == std::string::npos)
      files.push_back(e.path());
  std::sort(files.begin(), files.end(), [](const fs::path &a, const fs::path &b) {
    std::error_code ea, eb;
    return fs::last_write_time(a, ea) > fs::last_write_time(b, eb);
  });
  std::vector<std::string> out;
  for (const auto &f : files)
    out.push_back(f.stem().string());
  return out;
}
static void list_sessions(const fs::path &root) {
  for (const auto &id : session_ids(root))
    std::cout << id << '\n';
}
