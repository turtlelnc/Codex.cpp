// A resumed or compacted journal may begin in the middle of a tool exchange.
// Only repair the outgoing copy. Preserve the original IDs in logs and on disk.
static std::vector<std::string> paired_items(const Session &session) {
  std::vector<std::string> result;
  std::map<std::string, std::string> pending;
  std::set<std::string> seen;
  auto close_batch = [&]() {
    for (const auto &entry : pending)
      result.push_back(json_dump(
          plugin_object({{"type", plugin_string("function_call_output")},
                         {"call_id", plugin_string(entry.second)},
                         {"output", plugin_string("No recorded result; verify before retrying.")}})));
    pending.clear();
  };
  bool returning = false;
  for (const auto &raw : session.items) {
    auto item = parse_json(raw);
    if (!item)
      continue;
    auto type = item->get("type") ? item->get("type")->str() : std::string{};
    if (type == "function_call_output") {
      auto found = pending.find(item->get("call_id") ? item->get("call_id")->str() : std::string{});
      if (found == pending.end())
        continue;
      returning = true;
      item->fields["call_id"] = plugin_string(found->second);
      pending.erase(found);
      result.push_back(json_dump(*item));
      continue;
    }
    if (type != "function_call" || returning)
      close_batch();
    returning = false;
    if (type != "function_call") {
      result.push_back(raw);
      continue;
    }
    auto id = item->get("call_id") ? item->get("call_id")->str() : std::string{};
    if (id.empty() || pending.count(id))
      continue;
    auto wire = id;
    size_t suffix = 0;
    while (!seen.insert(wire).second)
      wire = "call_" + std::to_string(result.size()) + "_" + std::to_string(++suffix);
    pending.emplace(id, wire);
    item->fields["call_id"] = plugin_string(wire);
    result.push_back(json_dump(*item));
  }
  close_batch();
  return result;
}

static std::string model_input_item(const std::string &raw) {
  auto j = parse_json(raw);
  if (j && json_string_field(raw, "type") == std::optional<std::string>("codex_tool_image")) {
    j->fields.erase("type");
    j->fields.erase("call_id");
    j->fields["role"] = Json{Json::String, "user"};
    return json_dump(*j);
  }
  return raw;
}
static std::vector<std::string> responses_history(const Session &session) {
  auto input = paired_items(session);
  for (auto &item : input)
    item = model_input_item(item);
  input.erase(std::remove_if(input.begin(), input.end(),
                             [](const std::string &item) {
                               return json_string_field(item, "type") ==
                                      std::optional<std::string>("codex_reasoning");
                             }),
              input.end());
  return input;
}
static bool abandoned_reasoning(const Json &item) {
  const auto type = item.get("type"), replay = item.get("replay");
  return type && type->str() == "codex_reasoning" && replay && replay->kind == Json::Other &&
         replay->value == "false";
}
static std::vector<std::string> chat_history(const Session &session, const std::string &instructions,
                                             bool carry_reasoning = false) {
  const auto items = paired_items(session);
  std::vector<std::string> messages = {"{\"role\":\"system\",\"content\":\"" + json_escape(instructions) +
                                       "\"}"};
  std::vector<std::string> calls;
  std::string pending_reasoning, pending_content = "null";
  bool pending_reasoning_present = false;
  const bool uses_reasoning_extension = std::any_of(items.begin(), items.end(), [](const std::string &raw) {
    auto item = parse_json(raw);
    const auto type = item ? item->get("type") : nullptr;
    const auto format = item ? item->get("format") : nullptr;
    return type && type->str() == "codex_reasoning" && (!format || format->str() != "responses") &&
           !abandoned_reasoning(*item);
  });
  auto flush_calls = [&]() {
    if (!calls.empty()) {
      messages.push_back("{\"role\":\"assistant\",\"content\":" + pending_content +
                         ",\"tool_calls\":" + join_json_array(calls) +
                         ((pending_reasoning_present || (carry_reasoning && uses_reasoning_extension))
                              ? ",\"reasoning_content\":\"" + json_escape(pending_reasoning) + "\""
                              : "") +
                         "}");
      calls.clear();
      pending_reasoning.clear();
      pending_reasoning_present = false;
      pending_content = "null";
    }
  };
  for (size_t item_index = 0; item_index < items.size(); ++item_index) {
    const auto item = model_input_item(items[item_index]);
    auto j = parse_json(item);
    if (!j || abandoned_reasoning(*j))
      continue;
    const auto type = at(&*j, "type"), role = at(&*j, "role");
    if (type && type->str() == "codex_reasoning") {
      pending_reasoning_present =
          json_string_field(item, "format") != std::optional<std::string>("responses");
      pending_reasoning = pending_reasoning_present ? json_string_field(item, "text").value_or("") : "";
    } else if (type && type->str() == "function_call") {
      const auto name = at(&*j, "name"), id = at(&*j, "call_id"), args = at(&*j, "arguments");
      if (name && id && args)
        calls.push_back("{\"id\":\"" + json_escape(id->str()) +
                        "\",\"type\":\"function\",\"function\":{\"name\":\"" + json_escape(name->str()) +
                        "\",\"arguments\":\"" + json_escape(args->str()) + "\"}}");
    } else if (type && type->str() == "function_call_output") {
      flush_calls();
      const auto id = at(&*j, "call_id"), out = at(&*j, "output");
      if (id && out)
        messages.push_back("{\"role\":\"tool\",\"tool_call_id\":\"" + json_escape(id->str()) +
                           "\",\"content\":\"" + json_escape(out->str()) + "\"}");
    } else if (role && (role->str() == "user" || role->str() == "assistant")) {
      flush_calls();
      if (role->str() == "user") {
        pending_reasoning.clear();
        pending_reasoning_present = false;
        pending_content = "null";
      }
      auto content = j->get("content");
      if (role->str() == "user" && content && content->kind == Json::Array) {
        std::vector<std::string> parts;
        for (const auto &part : content->items) {
          const auto type = part.get("type"), value = part.get("text"), url = part.get("image_url");
          if (type && type->str() == "input_text" && value)
            parts.push_back("{\"type\":\"text\",\"text\":\"" + json_escape(value->str()) + "\"}");
          else if (type && type->str() == "input_image" && url)
            parts.push_back("{\"type\":\"image_url\",\"image_url\":{\"url\":\"" + json_escape(url->str()) +
                            "\"}}");
        }
        messages.push_back("{\"role\":\"user\",\"content\":" + join_json_array(parts) + "}");
      } else {
        const bool tool_preamble =
            role->str() == "assistant" && item_index + 1 < items.size() &&
            json_string_field(items[item_index + 1], "type") == std::optional<std::string>("function_call");
        if (tool_preamble) {
          pending_content = content ? json_dump(*content) : "null";
        } else if (role->str() == "assistant" && carry_reasoning &&
                   (pending_reasoning_present || uses_reasoning_extension)) {
          j->fields["reasoning_content"] = Json{Json::String, pending_reasoning};
          messages.push_back(json_dump(*j));
        } else
          messages.push_back(item);
        if (!tool_preamble) {
          pending_reasoning.clear();
          pending_reasoning_present = false;
          pending_content = "null";
        }
      }
    }
  }
  flush_calls();
  return messages;
}
static bool compact_session(Session &session, const ApiClient &api, std::string &err,
                            size_t history_budget = 0) {
  if (session.items.empty())
    return true;
  const ContextBudget budget{api.context_window, api.output_reserve};
  if (!history_budget)
    history_budget = budget.input();
  const std::string marker = "[prior conversation summary]\n";
  std::string summary;
  size_t previous = std::string::npos, latest = std::string::npos;
  std::vector<size_t> retained_indices;
  for (size_t i = 0; i < session.items.size(); ++i)
    if (auto item = parse_json(session.items[i])) {
      const bool user = json_string_field(session.items[i], "role") == std::optional<std::string>("user");
      const bool observation =
          json_string_field(session.items[i], "type") == std::optional<std::string>("codex_tool_image");
      auto content = item->get("content");
      if (user) {
        if (i == 0 && content && content->kind == Json::String && content->str().rfind(marker, 0) == 0) {
          summary = content->str().substr(marker.size());
          previous = i;
        } else
          latest = i;
      }
      if ((user || observation) && content && content->kind == Json::Array &&
          std::any_of(content->items.begin(), content->items.end(), [](const Json &part) {
            auto type = part.get("type");
            return type && type->str() == "input_image";
          })) {
        retained_indices.push_back(i);
        if (retained_indices.size() > 2)
          retained_indices.erase(retained_indices.begin());
      }
    }
  if (latest != std::string::npos &&
      std::find(retained_indices.begin(), retained_indices.end(), latest) == retained_indices.end())
    retained_indices.push_back(latest);
  std::sort(retained_indices.begin(), retained_indices.end());
  size_t retained = 0;
  for (const auto index : retained_indices)
    retained += estimate_tokens(session.items[index]);
  if (retained + 512 >= history_budget) {
    err = "Current user input does not fit the configured model context budget; shorten it or configure the "
          "actual model window. Input remains saved.";
    return false;
  }
  const auto summary_limit = std::min<size_t>(2048, (history_budget - retained - 256) / 4);
  if (summary_limit < 128) {
    err = "Not enough context budget for a continuation summary";
    return false;
  }
  const size_t summary_max = std::min(history_budget - retained - 256, budget.input() / 2);
  ApiClient summarizer = api;
  summarizer.output_reserve = summary_limit;
  const std::string instructions =
      "Summarize ordered coding-session fragments for continuation. Incorporate the prior summary, preserve "
      "constraints, exact decisions, changed files, tool results, tests and unresolved work. The latest user "
      "message is retained separately. Be concise; do not invent results.";
  std::string chunk;
  bool changed = false;
  auto flush = [&]() {
    if (chunk.empty())
      return true;
    auto response = summarizer.call_text_only(
        instructions, "Previous summary:\n" + summary + "\n\nNew events:\n" + chunk, err);
    if (!response || !response->text || trim(*response->text).empty()) {
      if (err.empty())
        err = "Context compaction failed; original context retained";
      return false;
    }
    auto next = trim(*response->text);
    if (estimate_tokens(next) > summary_max) {
      err = "Compaction summary exceeded its budget; original context retained";
      return false;
    }
    summary = std::move(next);
    chunk.clear();
    changed = true;
    return true;
  };
  for (size_t index = 0; index < session.items.size(); ++index) {
    if (index == previous ||
        std::find(retained_indices.begin(), retained_indices.end(), index) != retained_indices.end())
      continue;
    std::string event = session.items[index];
    if (auto item = parse_json(event)) {
      if (abandoned_reasoning(*item))
        continue;
      if (auto content = item->get("content"); content && content->kind == Json::Array) {
        for (auto &part : item->fields["content"].items)
          if (json_string_field(json_dump(part), "type") == std::optional<std::string>("input_image"))
            part.fields["image_url"] = plugin_string("[earlier image omitted from text summary]");
        event = json_dump(*item);
      }
    }
    size_t offset = 0;
    while (offset < event.size()) {
      const size_t overhead = estimate_tokens(instructions) + estimate_tokens(summary) + 256;
      if (overhead + 256 >= budget.input()) {
        err = "Prior summary leaves no room for compaction input; original context retained";
        return false;
      }
      const size_t allowance = budget.input() - overhead;
      const auto room = allowance > estimate_tokens(chunk) ? allowance - estimate_tokens(chunk) : 0;
      if (room < 64) {
        if (!flush())
          return false;
        continue;
      }
      size_t low = 0, high = std::min(event.size() - offset, room * 3);
      while (low < high) {
        auto mid = low + (high - low + 1) / 2;
        if (estimate_tokens(event.substr(offset, mid)) <= room)
          low = mid;
        else
          high = mid - 1;
      }
      while (low && (offset + low < event.size()) &&
             (static_cast<unsigned char>(event[offset + low]) & 0xc0) == 0x80)
        --low;
      if (!low) {
        err = "Cannot fit a compaction fragment in the configured model context";
        return false;
      }
      chunk.append(event, offset, low);
      offset += low;
      if (offset < event.size() && !flush())
        return false;
    }
    chunk += '\n';
  }
  if (!flush())
    return false;
  if (!changed)
    return true;
  std::vector<std::string> replacement = {"{\"role\":\"user\",\"content\":\"" +
                                          json_escape(marker + summary) + "\"}"};
  for (const auto index : retained_indices)
    replacement.push_back(session.items[index]);
  size_t tokens = 0;
  for (const auto &item : replacement)
    tokens += estimate_tokens(item);
  if (tokens > history_budget) {
    err = "Compacted context still exceeds model budget; original context retained";
    return false;
  }
  if (!session.checkpoint_items(replacement)) {
    err = "Could not save compacted session" +
          (session.storage_error.empty() ? std::string{} : ": " + session.storage_error);
    return false;
  }
  session.append_transcript("\n[context compacted]\n" + summary + "\n");
  return true;
}
