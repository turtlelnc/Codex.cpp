#pragma once
#include "src/core/json.hpp"
#include <functional>
#include <utility>

struct FunctionCall {
  std::string name, call_id, arguments;
};
struct ApiResponse {
  std::string raw, id;
  std::optional<std::string> text;
  std::vector<FunctionCall> calls;
};
std::optional<ApiResponse> parse_api_response(const std::string &raw, bool chat, std::string &err);
std::optional<ApiResponse> parse_codex_stream(const std::string &raw, std::string &err);
// Incremental SSE decoder; TCP chunks need not coincide with UTF-8 or event boundaries.
struct ChatStreamDecoder {
  ApiResponse result;
  std::map<int, FunctionCall> calls;
  std::string line, data, error;
  bool finished = false, done = false;
  std::function<void(const std::string &)> on_delta, on_reasoning;
  std::function<void(const std::string &, const std::string &, const std::string &)> on_activity;
  bool acknowledged = false;
  void event();
  void feed(const char *bytes, size_t size);
  std::optional<ApiResponse> finish(std::string &err);
};
// Progress metadata is separate from final, validated tool calls. No partial
// arguments are executed, journaled as calls, or offered for approval here.
struct ResponsesStreamProgress {
  std::map<std::string, std::pair<std::string, std::string>> tools;
  std::function<void(const std::string &)> on_delta, on_reasoning;
  std::function<void(const std::string &, const std::string &, const std::string &)> on_activity;
  void event(const Json &event);
};
