#include "src/agent/protocol.hpp"
#include "src/core/files.hpp"
#include "src/core/json.hpp"
#include "src/core/text.hpp"
#include <iostream>

int main() {
  int failures = 0;
  auto check = [&](bool ok, const char *name) {
    if (!ok) {
      std::cerr << "FAIL " << name << '\n';
      ++failures;
    }
  };
  const std::string duplicate = R"({"outer":{"key":"first","key":"last"}})";
  auto parsed = parse_json(duplicate);
  const auto *outer = parsed ? parsed->get("outer") : nullptr;
  check(outer && json_string_field(json_dump(*outer), "key") == "last",
        "provider JSON keeps the last duplicate");
  check(!parse_json(duplicate, DuplicateKeys::Reject), "plugin JSON rejects nested duplicates");
  check(!parse_json(R"({"key":1} trailing)"), "reject trailing input");
  check(!parse_json(std::string(65, '[') + "0" + std::string(65, ']')), "bound recursion");
  const std::string raw = "text\n\t\"\\\x01";
  auto roundtrip = parse_json("\"" + json_escape(raw) + "\"");
  check(roundtrip && roundtrip->str() == raw, "escaped text round trip");
  check(base64_encode("ab") == "YWI=" && base64_encode("abc") == "YWJj", "base64 padding");
  check(safe_terminal_text("a\033b\xE2\x80\xAE!") == "ab!", "terminal controls");
  check(command_arguments("/goal  two words  ") == "two words", "command arguments");
  auto root = std::filesystem::current_path();
  check(within_root(root, root / "file") && !within_root(root, root.parent_path() / "sibling"),
        "workspace path components");
  std::string error;
  auto response = parse_api_response(
      R"({"output":[{"content":[{"type":"output_text","text":"a"},{"type":"output_text","text":"b"}]}]})",
      false, error);
  check(response && response->text == "ab", "collect Responses text fragments");
  ChatStreamDecoder stream;
  std::string seen;
  stream.on_delta = [&](const std::string &part) { seen += part; };
  const std::string events =
      "data: " R"({"choices":[{"delta":{"content":"你"}}]})" "\r\n\r\n"
      "data: " R"({"choices":[{"delta":{"content":"好"},"finish_reason":"stop"}]})" "\n\n";
  for (char byte : events)
    stream.feed(&byte, 1);
  check(!stream.finish(error), "reject an incomplete stream");
  const std::string done = "data: [DONE]\n\n";
  stream.feed(done.data(), done.size());
  auto message = stream.finish(error);
  check(message && message->text == "你好" && seen == "你好", "decode UTF-8 across byte boundaries");
  const std::string codex_events =
      "data: " R"({"type":"response.output_item.done","output_index":10,)"
      R"("item":{"content":[{"type":"output_text","text":"second"}]}})" "\n\n"
      "data: " R"({"type":"response.output_item.done","output_index":2,)"
      R"("item":{"content":[{"type":"output_text","text":"first"}]}})" "\n\n"
      "data: " R"({"type":"response.completed","response":{"id":"response_1"}})" "\n\n";
  auto codex_response = parse_codex_stream(codex_events, error);
  check(codex_response && codex_response->id == "response_1" && codex_response->text == "firstsecond",
        "assemble Responses stream by numeric output index");
  const std::string compact_sse =
      "data:" R"({"type":"response.completed","response":{"output":[)"
      R"({"content":[{"type":"output_text","text":"hello"}]}]}})" "\n\n";
  auto compact_response = parse_codex_stream(compact_sse, error);
  check(compact_response && compact_response->text == "hello", "decode SSE data without optional space");
  ChatStreamDecoder malformed_index;
  const std::string malformed_tool_events =
      "data: " R"({"choices":[{"delta":{"tool_calls":[{"index":1e0,"id":"call_1",)"
      R"("function":{"name":"test","arguments":"{}"}}]},"finish_reason":"tool_calls"}]})" "\n\n"
      "data: [DONE]\n\n";
  malformed_index.feed(malformed_tool_events.data(), malformed_tool_events.size());
  check(!malformed_index.finish(error) && error == "Invalid streamed tool index",
        "reject a streamed Chat tool index that is not an integer token");
  return failures ? 1 : 0;
}
