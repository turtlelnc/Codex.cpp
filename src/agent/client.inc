// Only fixed categories from structured provider errors are exposed. Never echo
// arbitrary response bodies/messages, which can include credentials or prompts.
static std::string model_failure_hint(const std::string &body) {
  auto parsed = parse_json(body);
  if (!parsed)
    return {};
  auto error = parsed->get("error");
  if (!error || error->kind != Json::Object)
    return {};
  auto field = [&](const char *key) {
    auto value = error->get(key);
    auto text = value ? value->str() : "";
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
  };
  const auto code = field("code"), message = field("message");
  if (message.find("reasoning_content") != std::string::npos && message.find("missing") != std::string::npos)
    return ": provider reports missing reasoning_content in conversation history";
  if (code == "context_length_exceeded" || (message.find("maximum context") != std::string::npos))
    return ": provider reports context length exceeded";
  if (code == "invalid_api_key")
    return ": provider reports invalid API credentials";
  if (code == "insufficient_quota" || code == "credit_balance_exhausted")
    return ": provider reports insufficient quota";
  if (message.find("tool_call_id") != std::string::npos &&
      (message.find("missing") != std::string::npos || message.find("not found") != std::string::npos))
    return ": provider reports mismatched tool call/result history";
  return {};
}
struct ApiClient {
  size_t context_window = 32768, output_reserve = 4096;
  std::string api_key;
  std::string base_url = "https://api.openai.com";
  std::string model = "gpt-5.6-sol";
  std::string reasoning_effort;
  ApiStyle style = ApiStyle::Responses;
  bool no_api_key = false;
  bool chatgpt_auth = false;
  bool wait_quota = false;
  std::function<void(const std::string &)> on_activity;
  mutable std::string last_activity;
  mutable std::chrono::steady_clock::time_point last_heartbeat;
  void activity(const std::string &phase, const std::string &name = "", const std::string &id = "",
                const std::string &reason = "") const {
    if (!on_activity)
      return;
    const auto safe_name = name.size() <= 256 ? name : std::string{},
               safe_id = id.size() <= 256 ? id : std::string{};
    if (phase == "heartbeat") {
      const auto now = std::chrono::steady_clock::now();
      if (now - last_heartbeat < std::chrono::seconds(1))
        return;
      last_heartbeat = now;
    } else {
      const auto key = phase + "\n" + safe_name + "\n" + safe_id + "\n" + reason;
      if (key == last_activity)
        return;
      last_activity = key;
    }
    on_activity(json_dump(plugin_object({{"phase", plugin_string(phase)},
                                         {"name", plugin_string(safe_name)},
                                         {"call_id", plugin_string(safe_id)},
                                         {"reason", plugin_string(reason)}})));
  }
  // Bound model requests by the same 30-minute task limit as the WebUI. Silence
  // alone is not a connection failure: providers need not stream hidden reasoning.
  // Other host HTTP calls keep their existing shorter timeouts.
  std::string endpoint(const std::string &path) const {
    if (base_url.size() >= 3 && base_url.compare(base_url.size()-3,3,"/v1")==0 &&
        path.rfind("/v1/",0)==0)
      return base_url + path.substr(3);
    return base_url + path;
  }

  WebReply model_http(const std::string &url, const std::string &body,
                      const std::vector<std::string> &headers,
                      const std::function<void(const char *, size_t)> &consume = {},
                      const std::function<void()> &tick = {}, bool watch = false,
                      const std::function<void()> &reset = {}) const {
    activity("waiting");
    WebReply reply;
    for (int attempt = 0; attempt < 3; ++attempt) {
      if (reset)
        reset();
      reply = native_http(url, body, headers, false, consume, tick, watch, true, 1800);
      bool retry = reply.status == 429 || reply.status == 502 || reply.status == 503 || reply.status == 504 ||
                   (reply.status == 0 && reply.error.rfind("curl failed:", 0) == 0);
      if (reply.status == 429)
        if (auto parsed = parse_json(reply.body))
          if (auto error = parsed->get("error")) {
            const auto code = at(error, "code") ? at(error, "code")->str() : "",
                       type = at(error, "type") ? at(error, "type")->str() : "";
            if (type == "insufficient_quota" || code == "insufficient_quota" ||
                code == "credit_balance_exhausted" || code == "organization_spend_limit_exceeded" ||
                code == "project_spend_limit_exceeded")
              retry = false;
          }
      // Never replay after any SSE data frame, including a partial tool call.
      if (!retry || attempt == 2 || reply.body.find("data:") != std::string::npos)
        return reply;
      long delay = (attempt + 1) * 2;
      auto header = reply.headers.find("retry-after");
      if (header != reply.headers.end()) {
        if (!header->second.empty() && header->second.find_first_not_of("0123456789") == std::string::npos) {
          try {
            delay = std::stol(header->second);
          } catch (...) {
            return reply;
          }
        } else {
          auto time = curl_getdate(header->second.c_str(), nullptr);
          if (time >= 0)
            delay = std::max(0L, static_cast<long>(time - epoch_now()));
        }
      }
      if (delay > 300)
        return reply; // Do not retry earlier than a long server delay.
      activity("retrying", "", "",
               reply.status == 503   ? "overloaded"
               : reply.status == 429 ? "rate_limited"
                                     : "network");
      for (long n = 0; n < delay * 10; ++n) {
#if !defined(_WIN32)
        if (tui_interrupt_requested) {
          reply.error = "Interrupted by Ctrl+C";
          return reply;
        }
#endif
        if (tick)
          tick();
        if (watch && busy_input && busy_input("", 0)) {
          reply.error = "Interrupted by Esc";
          return reply;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      }
    }
    return reply;
  }
  std::optional<std::string>
  post_codex(const std::string &body, std::string &err,
             const std::function<void(const std::string &)> &on_delta = {},
             const std::function<void()> &on_tick = {}, bool watch_escape = false,
             const std::function<void(const std::string &)> &on_reasoning = {}) const {
    auto a = load_auth();
    if (!a) {
      err = "Not signed in. Run --provider codex --login.";
      return {};
    }
    if (a->expires <= epoch_now() + 90 && !refresh_auth(*a, err))
      return {};
    auto request = [&]() {
      std::vector<std::string> headers = {"Authorization: Bearer " + a->access, "Accept: text/event-stream",
                                          "Content-Type: application/json"};
      if (!a->account.empty())
        headers.push_back("ChatGPT-Account-ID: " + a->account);
      std::string line;
      ResponsesStreamProgress progress;
      progress.on_delta = on_delta;
      progress.on_reasoning = on_reasoning;
      progress.on_activity = [&](const std::string &phase, const std::string &name, const std::string &id) {
        activity(phase, name, id);
      };
      auto consume = [&](const char *data, size_t size) {
        for (size_t i = 0; i < size; ++i) {
          line += data[i];
          if (line.size() > 1'000'000)
            throw std::runtime_error("Codex stream line exceeded 1 MB");
          if (data[i] == '\n') {
            if (line.rfind("data: ", 0) == 0) {
              if (auto event = parse_json(line.substr(6)))
                progress.event(*event);
            } else if (line.rfind(":", 0) == 0)
              activity("heartbeat");
            line.clear();
          }
        }
      };
      return native_http("https://chatgpt.com/backend-api/codex/responses", body, headers, false, consume,
                         on_tick, watch_escape, true, 1800);
    };
    activity("waiting");
    auto r = request();
    for (int retry = 0; retry < 2 && r.body.find("data:") == std::string::npos &&
                        (r.status == 429 || r.status == 502 || r.status == 503 || r.status == 504 ||
                         (r.status == 0 && r.error.rfind("curl failed:", 0) == 0));
         ++retry) {
      activity("retrying", "", "",
               r.status == 503   ? "overloaded"
               : r.status == 429 ? "rate_limited"
                                 : "network");
      std::cerr << "[retry] HTTP " << r.status << "; retrying in " << (retry + 1) * 2 << " seconds\n";
      for (int tick = 0; tick < (retry + 1) * 20; ++tick) {
#if !defined(_WIN32)
        if (tui_interrupt_requested) {
          err = "Interrupted by Ctrl+C";
          return {};
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (on_tick)
          on_tick();
      }
      r = request();
    }
    for (;;) {
      if (!wait_quota || r.status != 429 || r.body.find("data:") != std::string::npos)
        break;
      auto q = read_codex_quota(err);
      if (!q || q->reset <= epoch_now())
        break;
      activity("quota");
      auto deadline = q->reset + 2;
      auto next_check = epoch_now() + 30;
      std::cerr << "[quota] waiting until " << deadline << " (Unix seconds); Ctrl+C stops waiting\n";
      while (epoch_now() < deadline) {
#if !defined(_WIN32)
        if (tui_interrupt_requested) {
          err = "Interrupted while waiting for quota";
          return {};
        }
#endif
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (on_tick)
          on_tick();
        if (epoch_now() >= next_check) {
          std::string query_err;
          auto live = read_codex_quota(query_err);
          next_check = epoch_now() + 30;
          if (live && live->available) {
            std::cerr << "[quota] quota restored; continuing\n";
            break;
          }
          if (live && live->reset > epoch_now())
            deadline = live->reset + 2;
        }
      }
      a = load_auth();
      if (!a) {
        err = "Not signed in while waiting for quota";
        return {};
      }
      if (a->expires <= epoch_now() + 90 && !refresh_auth(*a, err))
        return {};
      r = request();
    }
    if (r.error == "Interrupted by Esc") {
      err = r.error;
      return {};
    }
    if (r.status == 401 && refresh_auth(*a, err)) {
      activity("retrying");
      r = request();
    }
    if (!r.error.empty() || r.status != 200) {
      err = "Codex backend request failed (HTTP " + std::to_string(r.status) + "): " + r.error;
      // Avoid placing backend error bodies in logs: they may contain tokens.
      return {};
    }
    return r.body;
  }
  std::optional<ApiResponse> parse_codex_stream(const std::string &raw, std::string &err) const {
    std::map<std::string, Json> done;
    std::string id;
    bool completed = false;
    std::istringstream lines(raw);
    std::string line;
    while (std::getline(lines, line)) {
      if (line.rfind("data: ", 0) != 0)
        continue;
      auto evt = parse_json(line.substr(6));
      if (!evt)
        continue;
      auto type = evt->get("type");
      if (!type)
        continue;
      if (type->str() == "response.output_item.done") {
        auto item = evt->get("item");
        if (!item)
          continue;
        auto idx = evt->get("output_index");
        auto key = idx ? idx->value : std::to_string(done.size());
        done[key] = *item;
      } else if (type->str() == "response.completed") {
        completed = true;
        if (auto resp = evt->get("response")) {
          if (auto x = resp->get("id"))
            id = x->str();
          if (auto out = resp->get("output"); out && out->kind == Json::Array)
            for (size_t i = 0; i < out->items.size(); ++i)
              done[std::to_string(i)] = out->items[i];
        }
      } else if (type->str() == "response.failed") {
        err = "Codex backend reported a failed response";
        return {};
      }
    }
    if (!completed) {
      err = "Codex stream ended before response.completed";
      return {};
    }
    std::string aggregate = "{\"id\":\"" + json_escape(id) + "\",\"output\":[";
    bool first = true;
    for (const auto &[_, item] : done) {
      if (!first)
        aggregate += ',';
      first = false;
      aggregate += json_dump(item);
    }
    aggregate += "]}";
    return parse_api_response(aggregate, false, err);
  }
  std::optional<std::string> post(const std::string &path, const std::string &body, std::string &err,
                                  const std::function<void()> &tick = {}, bool watch = false) const {
    if (chatgpt_auth) {
      err = "internal routing error: ChatGPT login request reached API Key transport";
      return std::nullopt;
    }
    std::vector<std::string> headers = {"Content-Type: application/json"};
    if (!no_api_key) {
      if (api_key.empty()) {
        err = "API key is not set";
        return {};
      }
      headers.push_back("Authorization: Bearer " + api_key);
    }
    bool body_started = false;
    auto reply = model_http(
        endpoint(path), body, headers,
        [&](const char *bytes, size_t size) {
          if (!body_started) {
            for (size_t i = 0; i < size; ++i)
              if (!std::isspace(static_cast<unsigned char>(bytes[i]))) {
                body_started = true;
                break;
              }
            if (!body_started)
              activity("heartbeat");
          }
        },
        tick, watch || bool(busy_input), [&]() { body_started = false; });
    if (!reply.error.empty() || reply.status < 200 || reply.status >= 300) {
      err = reply.error.empty() ? "HTTP request failed (HTTP " + std::to_string(reply.status) + ")" +
                                      model_failure_hint(reply.body)
                                : reply.error;
      return {};
    }
    return reply.body;
  }
  std::optional<ApiResponse> builtin_call_text_only(const std::string &instructions, const std::string &text,
                                                    std::string &err) const {
    std::string body;
    std::string path;
    if (style == ApiStyle::Responses) {
      body = "{\"model\":\"" + json_escape(model) + "\",\"instructions\":\"" + json_escape(instructions) +
             "\",\"input\":\"" + json_escape(text) + "\"";
      if (!reasoning_effort.empty())
        body += ",\"reasoning\":{\"effort\":\"" + json_escape(reasoning_effort) + "\"}";
      body += "}";
      path = "/v1/responses";
    } else {
      body = "{\"model\":\"" + json_escape(model) + "\",\"messages\":[{\"role\":\"system\",\"content\":\"" +
             json_escape(instructions) + "\"},{\"role\":\"user\",\"content\":\"" + json_escape(text) +
             "\"}],\"stream\":false}";
      path = "/chat/completions";
    }
    if (chatgpt_auth) {
      body = "{\"model\":\"" + json_escape(model) + "\",\"instructions\":\"" + json_escape(instructions) +
             "\",\"input\":[{\"role\":\"user\",\"content\":\"" + json_escape(text) +
             "\"}],\"stream\":true,\"store\":false}";
      auto stream = post_codex(body, err);
      return stream ? parse_codex_stream(*stream, err) : std::nullopt;
    }
    auto raw = post(path, body, err);
    if (!raw)
      return std::nullopt;
    auto a = parse_api_response(*raw, style == ApiStyle::ChatCompletions, err);
    if (!a || !a->text) {
      if (err.empty())
        err = "Text-only response missing text";
      return std::nullopt;
    }
    return a;
  }
  std::optional<ApiResponse>
  builtin_call_responses(const std::string &instructions, const std::string &input_json,
                         const std::string &tools_json, std::string &err,
                         const std::optional<std::string> &previous_response_id = std::nullopt,
                         const std::function<void(const std::string &)> &on_delta = {},
                         const std::function<void()> &on_tick = {}, bool watch_escape = false,
                         const std::function<void(const std::string &)> &on_reasoning = {}) const {
    std::string body = "{\"model\":\"" + json_escape(model) + "\",\"instructions\":\"" +
                       json_escape(instructions) + "\",\"input\":" + input_json;
    if(tools_json != "[]" || chatgpt_auth)
      body += ",\"tools\":" + tools_json + ",\"tool_choice\":\"auto\",\"parallel_tool_calls\":false";
    if (!reasoning_effort.empty())
      body += ",\"reasoning\":{\"effort\":\"" + json_escape(reasoning_effort) + "\"}";
    if (chatgpt_auth)
      body += ",\"stream\":true,\"store\":false";
    else if (previous_response_id && !previous_response_id->empty())
      body += ",\"previous_response_id\":\"" + json_escape(*previous_response_id) + "\"";
    body += "}";
    if (chatgpt_auth) {
      auto stream = post_codex(body, err, on_delta, on_tick, watch_escape, on_reasoning);
      return stream ? parse_codex_stream(*stream, err) : std::nullopt;
    }
    auto raw = post("/v1/responses", body, err, on_tick, watch_escape);
    if (!raw)
      return std::nullopt;
    return parse_api_response(*raw, false, err);
  }
  std::optional<ApiResponse>
  builtin_call_chat(const std::string &messages_json, const std::string &tools_json, std::string &err,
                    const std::function<void(const std::string &)> &on_delta = {},
                    const std::function<void()> &on_tick = {}, bool watch_escape = false,
                    const std::function<void(const std::string &)> &on_reasoning = {}) const {
    if (chatgpt_auth) {
      err = "ChatGPT login requires the Responses backend";
      return {};
    }
    if (!no_api_key && api_key.empty()) {
      err = "API key is not set";
      return {};
    }
    std::string body = "{\"model\":\"" + json_escape(model) + "\",\"messages\":" + messages_json;
    if (tools_json != "[]")
      body += ",\"tools\":" + tools_json + ",\"tool_choice\":\"auto\"";
    body += ",\"stream\":true}";
    std::vector<std::string> headers = {"Content-Type: application/json", "Accept: text/event-stream"};
    if (!no_api_key)
      headers.push_back("Authorization: Bearer " + api_key);
    ChatStreamDecoder decoder;
    auto reset = [&]() {
      decoder = ChatStreamDecoder{};
      decoder.on_delta = [&](const std::string &text) {
        activity("text");
        if (on_delta)
          on_delta(text);
      };
      decoder.on_reasoning = [&](const std::string &text) {
        if (!text.empty())
          activity("reasoning");
        if (on_reasoning)
          on_reasoning(text);
      };
      decoder.on_activity = [&](const std::string &phase, const std::string &name, const std::string &id) {
        activity(phase, name, id);
      };
    };
    auto reply = model_http(
        base_url + "/chat/completions", body, headers,
        [&](const char *data, size_t size) { decoder.feed(data, size); }, on_tick, watch_escape, reset);
    if (!reply.error.empty() || reply.status < 200 || reply.status >= 300) {
      err = reply.error.empty() ? "HTTP request failed (HTTP " + std::to_string(reply.status) + ")" +
                                      model_failure_hint(reply.body)
                                : reply.error;
      return {};
    }
    // Some compatible servers ignore stream=true and return a complete JSON response.
    if (auto doc = parse_json(reply.body)) {
      if (on_reasoning) {
        auto choices = doc->get("choices");
        if (choices && !choices->items.empty())
          if (auto reasoning = at(choices->items[0].get("message"), "reasoning_content");
              reasoning && reasoning->kind == Json::String)
            on_reasoning(reasoning->value);
      }
      auto response = parse_api_response(reply.body, true, err);
      if (response && response->text && on_delta)
        on_delta(*response->text);
      return response;
    }
    return decoder.finish(err);
  }
  Json plugin_config() const {
    return plugin_object({{"base_url", plugin_string(base_url)},
                          {"model", plugin_string(model)},
                          {"context_window", plugin_string(std::to_string(context_window))},
                          {"output_reserve", plugin_string(std::to_string(output_reserve))},
                          {"reasoning_effort", plugin_string(reasoning_effort)},
                          {"chatgpt_auth", plugin_bool(chatgpt_auth)},
                          {"no_api_key", plugin_bool(no_api_key)}});
  }
  ApiClient plugin_client(const Json &request) const {
    auto config = request.get("config");
    if (!config)
      throw std::runtime_error("Plugin model config missing");
    ApiClient client = *this;
    client.base_url = plugin_text(*config, "base_url");
    client.model = plugin_text(*config, "model");
    client.reasoning_effort = plugin_text(*config, "reasoning_effort");
    client.chatgpt_auth = plugin_flag(*config, "chatgpt_auth");
    client.no_api_key = plugin_flag(*config, "no_api_key");
    return client;
  }
  std::optional<ApiResponse>
  plugin_request(Json request, std::string &err,
                 const std::function<void(const std::string &)> &on_delta = {},
                 const std::function<void()> &tick = {}, bool watch = false,
                 const std::function<void(const std::string &)> &on_reasoning = {}) const {
    last_activity.clear();
    activity("waiting");
    request.fields["config"] = plugin_config();
    TerminalInputScope plugin_input(watch);
    try {
      auto output = plugin_call(
          "model.request", request,
          [&](const Json &input, const plugin::Emit &emit) {
            auto client = plugin_client(input);
            client.last_activity.clear();
            client.on_activity = [emit](const std::string &payload) {
              if (emit)
                emit("activity", payload);
            };
            auto kind = plugin_text(input, "kind");
            std::string why;
            std::optional<ApiResponse> response;
            auto text = [&](const std::string &delta) {
              if (emit)
                emit("text", delta);
            };
            auto reasoning = [&](const std::string &delta) {
              if (emit)
                emit("reasoning", delta);
            };
            if (kind == "chat")
              response = client.builtin_call_chat(plugin_text(input, "messages"), plugin_text(input, "tools"),
                                                  why, text, tick, watch, reasoning);
            else if (kind == "responses") {
              std::optional<std::string> previous;
              if (auto value = input.get("previous_response_id"); value && value->kind == Json::String)
                previous = value->str();
              response = client.builtin_call_responses(
                  plugin_text(input, "instructions"), plugin_text(input, "input"),
                  plugin_text(input, "tools"), why, previous, text, tick, watch, reasoning);
            } else if (kind == "text")
              response = client.builtin_call_text_only(plugin_text(input, "instructions"),
                                                       plugin_text(input, "text"), why);
            else
              throw std::runtime_error("Unknown Plugin model request kind");
            if (!response)
              throw std::runtime_error(why.empty() ? "Model request failed" : why);
            Json calls;
            calls.kind = Json::Array;
            for (const auto &c : response->calls)
              calls.items.push_back(plugin_object({{"name", plugin_string(c.name)},
                                                   {"call_id", plugin_string(c.call_id)},
                                                   {"arguments", plugin_string(c.arguments)}}));
            return plugin_object({{"id", plugin_string(response->id)},
                                  {"text", response->text ? plugin_string(*response->text) : Json{}},
                                  {"calls", calls}});
          },
          [&](const std::string &kind, const std::string &delta) {
            if (kind == "activity" && on_activity) {
              auto parsed = parse_json(delta);
              if (parsed && parsed->kind == Json::Object) {
                const auto phase = at(&*parsed, "phase") ? at(&*parsed, "phase")->str() : "";
                if (std::set<std::string>{"waiting", "reasoning", "tool", "text", "retrying", "heartbeat",
                                          "quota"}
                        .count(phase))
                  on_activity(json_dump(plugin_object(
                      {{"phase", plugin_string(phase)},
                       {"name",
                        plugin_string(at(&*parsed, "name") && at(&*parsed, "name")->str().size() <= 256
                                          ? at(&*parsed, "name")->str()
                                          : "")},
                       {"call_id",
                        plugin_string(at(&*parsed, "call_id") && at(&*parsed, "call_id")->str().size() <= 256
                                          ? at(&*parsed, "call_id")->str()
                                          : "")},
                       {"reason",
                        plugin_string(at(&*parsed, "reason") && at(&*parsed, "reason")->str().size() <= 64
                                          ? at(&*parsed, "reason")->str()
                                          : "")}})));
              }
            } else if (kind == "text" && on_delta)
              on_delta(delta);
            else if (kind == "reasoning" && on_reasoning)
              on_reasoning(delta);
            else if (kind == "tick") {
              if (tick)
                tick();
              if (watch && busy_input && busy_input("", 0))
                throw std::runtime_error("Interrupted by Esc");
#if !defined(_WIN32)
              if (tui_interrupt_requested)
                throw std::runtime_error("Interrupted by Esc");
#endif
            }
          });
      ApiResponse response;
      response.id = plugin_text(output, "id");
      if (auto text = output.get("text"); text && text->kind == Json::String)
        response.text = text->str();
      auto calls = output.get("calls");
      if (!calls || calls->kind != Json::Array)
        throw std::runtime_error("Plugin model calls must be an array");
      for (const auto &c : calls->items) {
        auto args = plugin_text(c, "arguments");
        auto json = parse_json(args);
        if (!json || json->kind != Json::Object)
          throw std::runtime_error("Invalid Plugin tool arguments");
        response.calls.push_back({plugin_text(c, "name"), plugin_text(c, "call_id"), args});
      }
      if (!response.text && response.calls.empty())
        throw std::runtime_error("Plugin model returned no text or tools");
      return response;
    } catch (const std::exception &e) {
      err = e.what();
      return {};
    }
  }
  std::optional<ApiResponse> call_text_only(const std::string &instructions, const std::string &text,
                                            std::string &err) const {
    return plugin_request(plugin_object({{"kind", plugin_string("text")},
                                         {"instructions", plugin_string(instructions)},
                                         {"text", plugin_string(text)}}),
                          err);
  }
  std::optional<ApiResponse> call_chat(const std::string &messages, const std::string &tools,
                                       std::string &err,
                                       const std::function<void(const std::string &)> &delta = {},
                                       const std::function<void()> &tick = {}, bool watch = false,
                                       const std::function<void(const std::string &)> &reasoning = {}) const {
    return plugin_request(plugin_object({{"kind", plugin_string("chat")},
                                         {"messages", plugin_string(messages)},
                                         {"tools", plugin_string(tools)}}),
                          err, delta, tick, watch, reasoning);
  }
  std::optional<ApiResponse>
  call_responses(const std::string &instructions, const std::string &input, const std::string &tools,
                 std::string &err, const std::optional<std::string> &previous = {},
                 const std::function<void(const std::string &)> &delta = {},
                 const std::function<void()> &tick = {}, bool watch = false,
                 const std::function<void(const std::string &)> &reasoning = {}) const {
    return plugin_request(
        plugin_object({{"kind", plugin_string("responses")},
                       {"instructions", plugin_string(instructions)},
                       {"input", plugin_string(input)},
                       {"tools", plugin_string(tools)},
                       {"previous_response_id", previous ? plugin_string(*previous) : Json{}}}),
        err, delta, tick, watch, reasoning);
  }
};
