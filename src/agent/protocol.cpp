#include "protocol.hpp"
#include <charconv>
#include <sstream>
#include <stdexcept>

// Preserve an explicit empty text delta and append subsequent chunks in place.
static void append_text(std::optional<std::string> &text, const std::string &delta) {
  if (!text)
    text.emplace();
  text->append(delta);
}

std::optional<ApiResponse> parse_api_response(const std::string &raw, bool chat, std::string &err) {
  auto doc = parse_json(raw);
  if (!doc || doc->kind != Json::Object) {
    err = "Invalid JSON API response";
    return {};
  }
  if (auto e = doc->get("error")) {
    auto message = at(e, "message");
    err = "API error: " + (message ? message->str() : "unknown");
    return {};
  }
  ApiResponse out;
  out.raw = raw;
  if (auto id = doc->get("id"))
    out.id = id->str();
  auto parse_call = [&](const Json &node, bool nested) {
    const Json *fn = nested ? node.get("function") : &node;
    if (!fn)
      return;
    auto n = fn->get("name"), a = fn->get("arguments"), id = node.get(nested ? "id" : "call_id");
    if (n && a && id && n->kind == Json::String && a->kind == Json::String && id->kind == Json::String)
      out.calls.push_back({n->value, id->value, a->value});
  };
  if (chat) {
    auto choices = doc->get("choices");
    if (choices && choices->kind == Json::Array && !choices->items.empty()) {
      auto message = choices->items.front().get("message");
      if (auto c = at(message, "content"); c && c->kind == Json::String)
        out.text = c->value;
      auto calls = at(message, "tool_calls");
      if (calls && calls->kind == Json::Array)
        for (const auto &call : calls->items)
          parse_call(call, true);
    }
  } else {
    auto output = doc->get("output");
    if (output && output->kind == Json::Array)
      for (const auto &item : output->items) {
        if (auto type = item.get("type"); type && type->str() == "function_call")
          parse_call(item, false);
        if (auto content = item.get("content"); content && content->kind == Json::Array)
          for (const auto &part : content->items)
            if (auto type = part.get("type"); type && type->str() == "output_text")
              if (auto t = part.get("text"); t && t->kind == Json::String)
                append_text(out.text, t->value);
      }
  }
  if (!out.text && out.calls.empty()) {
    err = "API response contained neither text nor tool calls: " + raw.substr(0, 1000);
    return {};
  }
  return out;
}

static bool parse_stream_index(const Json &value, size_t &index) {
  if (value.kind != Json::Other)
    return false;
  const char *end = value.value.data() + value.value.size();
  const auto parsed = std::from_chars(value.value.data(), end, index);
  return parsed.ec == std::errc{} && parsed.ptr == end;
}

std::optional<ApiResponse> parse_codex_stream(const std::string &raw, std::string &err) {
  std::map<size_t, Json> done;
  std::string id;
  bool completed = false;
  std::istringstream lines(raw);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.rfind("data:", 0) != 0)
      continue;
    auto evt = parse_json(line.substr(5));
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
      size_t index = done.size();
      if (idx && !parse_stream_index(*idx, index))
        continue;
      done[index] = *item;
    } else if (type->str() == "response.completed") {
      completed = true;
      if (auto resp = evt->get("response")) {
        if (auto x = resp->get("id"))
          id = x->str();
        if (auto out = resp->get("output"); out && out->kind == Json::Array)
          for (size_t i = 0; i < out->items.size(); ++i)
            done[i] = out->items[i];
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

void ChatStreamDecoder::event() {
  if (data.empty())
    return;
  auto payload = std::move(data);
  data.clear();
  if (payload == "[DONE]") {
    done = true;
    return;
  }
  auto doc = parse_json(payload);
  if (!doc) {
    error = "Invalid Chat Completions stream event";
    return;
  }
  if (doc->get("error")) {
    error = "Chat Completions stream reported an API error";
    return;
  }
  if (auto id = doc->get("id"))
    result.id = id->str();
  auto choices = doc->get("choices");
  if (!choices || choices->kind != Json::Array)
    return;
  if (!acknowledged) {
    acknowledged = true;
    if (on_activity)
      on_activity("waiting", "", "");
  }
  for (const auto &choice : choices->items) {
    auto index = choice.get("index");
    if (index && index->value != "0")
      continue;
    auto delta = choice.get("delta");
    if (auto reasoning = at(delta, "reasoning_content");
        reasoning && reasoning->kind == Json::String && on_reasoning)
      on_reasoning(reasoning->value);
    if (auto content = at(delta, "content"); content && content->kind == Json::String) {
      append_text(result.text, content->value);
      if (on_delta && !content->value.empty())
        on_delta(content->value);
    }
    if (auto tools = at(delta, "tool_calls"); tools && tools->kind == Json::Array)
      for (const auto &tool : tools->items) {
        auto idx = tool.get("index");
        if (!idx || idx->kind != Json::Other) {
          error = "Missing streamed tool index";
          continue;
        }
        size_t n;
        if (!parse_stream_index(*idx, n) || n > 1024) {
          error = "Invalid streamed tool index";
          continue;
        }
        auto &call = calls[n];
        if (auto id = tool.get("id"))
          call.call_id += id->str();
        auto fn = tool.get("function");
        if (auto name = at(fn, "name"))
          call.name += name->str();
        if (auto args = at(fn, "arguments"))
          call.arguments += args->str();
        if (on_activity)
          on_activity("tool", call.name, call.call_id);
      }
    if (auto reason = choice.get("finish_reason"); reason && reason->kind == Json::String) {
      if (reason->str() == "stop" || reason->str() == "tool_calls")
        finished = true;
      else
        error = "Chat Completions stopped: " + reason->str();
    }
  }
}

void ChatStreamDecoder::feed(const char *bytes, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (bytes[i] != '\n') {
      line += bytes[i];
      if (line.size() > 1'000'000)
        throw std::runtime_error("Chat stream line exceeded 1 MB");
      continue;
    }
    if (!line.empty() && line.back() == '\r')
      line.pop_back();
    if (line.empty())
      event();
    else if (line.rfind("data:", 0) == 0) {
      auto part = line.substr(5);
      if (!part.empty() && part[0] == ' ')
        part.erase(0, 1);
      if (!data.empty())
        data += '\n';
      data += part;
    } else if (line.rfind(":", 0) == 0 && on_activity)
      on_activity("heartbeat", "", "");
    line.clear();
  }
}

std::optional<ApiResponse> ChatStreamDecoder::finish(std::string &err) {
  if (!error.empty()) {
    err = error;
    return {};
  }
  if (!done || !finished) {
    err = "Chat Completions stream ended before completion";
    return {};
  }
  for (const auto &entry : calls) {
    const auto &call = entry.second;
    if (call.name.empty() || call.call_id.empty() || !parse_json(call.arguments)) {
      err = "Incomplete streamed tool call";
      return {};
    }
    result.calls.push_back(call);
  }
  if (!result.text && result.calls.empty()) {
    err = "Chat Completions stream contained neither text nor tool calls";
    return {};
  }
  return result;
}

void ResponsesStreamProgress::event(const Json &event) {
  auto value = event.get("type");
  if (!value)
    return;
  const auto type = value->str();
  auto signal = [&](const std::string &phase, const std::string &name = "", const std::string &id = "") {
    if (on_activity)
      on_activity(phase, name, id);
  };
  if (type == "response.created" || type == "response.in_progress")
    signal("waiting");
  if (type == "response.output_item.added")
    if (auto item = event.get("item")) {
      if (at(item, "type") && at(item, "type")->str() == "reasoning")
        signal("reasoning");
      if (at(item, "type") && at(item, "type")->str() == "function_call") {
        const auto id = at(item, "id") ? at(item, "id")->str() : "";
        auto tool = std::make_pair(at(item, "name") ? at(item, "name")->str() : "",
                                   at(item, "call_id") ? at(item, "call_id")->str() : id);
        tools[id] = tool;
        signal("tool", tool.first, tool.second);
      }
    }
  if (type == "response.function_call_arguments.delta") {
    const auto id = event.get("item_id") ? event.get("item_id")->str() : "";
    auto found = tools.find(id);
    if (found == tools.end())
      signal("tool", "", id);
    else
      signal("tool", found->second.first, found->second.second);
  }
  if (type == "response.output_text.delta")
    if (auto delta = event.get("delta"); delta && !delta->str().empty()) {
      signal("text");
      if (on_delta)
        on_delta(delta->str());
    }
  if (type == "response.reasoning_summary_part.added")
    signal("reasoning");
  if (type == "response.reasoning_summary_text.delta" || type == "response.reasoning_text.delta")
    if (auto delta = event.get("delta"); delta && !delta->str().empty()) {
      signal("reasoning");
      if (on_reasoning)
        on_reasoning(delta->str());
    }
}
