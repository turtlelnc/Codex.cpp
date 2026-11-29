"""Deterministic Chat Completions provider for the on-device Agent UI smoke test."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import time


class Model(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path not in ("/models", "/v1/models"):
            self.send_error(404)
            return
        data = json.dumps({"data": [{"id": "fixture-chat"}, {"id": "fixture-reasoner"}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def do_POST(self):
        request = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        if self.path == "/v1/messages":
            return self.anthropic(request)
        self.streaming = request.get("stream") is True
        messages = request["messages"]
        last_user = max(i for i, entry in enumerate(messages) if entry["role"] == "user")
        steps = [entry for entry in messages[last_user + 1:] if entry["role"] == "tool"]
        prompt = messages[last_user]["content"]
        if prompt == "Interrupted formula check.":
            return self.reply({"content": "Formula checkpoint $E=mc^2$."}, delayed_tail=" Uninterrupted tail.",
                              delay=45)
        if prompt.endswith("Continue the interrupted task from where you left off."):
            if "Formula checkpoint $E=mc^2$." in prompt:
                return self.reply({"content": "Partial output restored and continued."})
            return self.reply({"content": "Fixture failure: partial output missing."})
        if prompt == "Early tool check.":
            if steps:
                return self.reply({"content": "Early tool verified."})
            return self.reply({"tool_calls": [{"id": "early-tool", "type": "function",
                "function": {"name": "list_dir", "arguments": '{"path":"."}'}}]}, delay=6)
        if messages[last_user]["content"] == "Restore context check.":
            previous = messages[:last_user]
            if any(entry.get("role") == "assistant" and entry.get("content") == "Full Access verified."
                   for entry in previous):
                return self.reply({"content": "Saved context verified."})
            return self.reply({"content": "Fixture failure: saved context missing."})
        if messages[last_user]["content"] == "Streaming check.":
            return self.reply({"content": "First delta"}, delayed_tail=" and final delta.")
        if messages[last_user]["content"] == "Full Access check.":
            if not steps:
                return self.reply({"tool_calls": [{"id": "full-write", "type": "function",
                    "function": {"name": "write_file", "arguments": json.dumps({
                        "path": "full-access.txt", "content": "saved by the fixture"
                    })}}]})
            if steps[0]["content"] == "Saved full-access.txt.":
                return self.reply({"content": "Full Access verified."})
            return self.reply({"content": "Fixture failure: Full Access write failed."})
        if messages[last_user]["content"] == "Read-only check.":
            if not steps:
                if any(tool["function"]["name"] == "write_file" for tool in request["tools"]):
                    return self.reply({"content": "Fixture failure: write capability was advertised."})
                return self.reply({"tool_calls": [{"id": "readonly-write", "type": "function",
                    "function": {"name": "write_file", "arguments": json.dumps({
                        "path": "forbidden.txt", "content": "must not be written"
                    })}}]})
            if "Denied:" not in steps[0]["content"]:
                return self.reply({"content": "Fixture failure: write was not blocked."})
            return self.reply({"content": "# Read-only verified\n\nThe agent rejected the write request and kept the workspace unchanged. This longer paragraph can use the conversation width before it wraps.\n\n- **Write blocked**\n\n```cpp\nint sample = 42;\n```"})
        operations = [
            ("write_file", {"path": "hello.cpp", "content": '#include <iostream>\nint main() { std::cout << "Local WASI says hi"; }\n'}),
            ("read_file", {"path": "hello.cpp"}),
            ("build_cpp", {"sources": ["hello.cpp"], "headers": []}),
            ("run_program", {}),
        ]
        if steps:
            expected = ["Saved hello.cpp.", "include <iostream>", "Built a WASI program", "Exit 0\nLocal WASI says hi"]
            actual = steps[-1]["content"]
            if expected[len(steps) - 1] not in actual:
                return self.reply({"content": "Fixture failure: " + actual})
        if len(steps) == len(operations):
            return self.reply({"content": "Verified: local C++ build and execution."})
        name, arguments = operations[len(steps)]
        self.reply({"tool_calls": [{"id": f"tool-{len(steps)}", "type": "function",
                                     "function": {"name": name, "arguments": json.dumps(arguments)}}]})

    def anthropic(self, request):
        checks = {
            "version": self.headers.get("anthropic-version") == "2023-06-01",
            "key": self.headers.get("x-api-key") == "anthropic-fixture-key",
            "auth header": not self.headers.get("Authorization"),
            "stream": request.get("stream") is True,
            "model": request.get("model") == "disposable-model",
            "system prompt": bool(request.get("system")),
            "tool definitions": any(t.get("name") == "list_dir" and "input_schema" in t
                                    for t in request.get("tools", [])),
        }
        invalid = [label for label, valid in checks.items() if not valid]
        if invalid:
            return self.send_error(400, "Invalid " + ", ".join(invalid))
        last = request["messages"][-1]
        blocks = last["content"]
        has_result = any(b.get("type") == "tool_result" and b.get("tool_use_id") == "fixture-list" for b in blocks)
        if last["role"] != "user" or (has_result and
                not any(b.get("id") == "fixture-list" and b.get("input") == {"path": "."}
                        for b in request["messages"][-2]["content"])):
            return self.send_error(400)
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def emit(kind, **data):
            event = {"type": kind, **data}
            self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode())
            self.wfile.flush()

        emit("message_start", message={"id": "anthropic-fixture"})
        if has_result:
            emit("content_block_start", index=0, content_block={"type": "text", "text": ""})
            emit("content_block_delta", index=0, delta={"type": "text_delta", "text": "Anthropic tool round trip verified."})
        else:
            emit("content_block_start", index=0, content_block={"type": "tool_use", "id": "fixture-list",
                                                               "name": "list_dir", "input": {}})
            emit("content_block_delta", index=0, delta={"type": "input_json_delta", "partial_json": '{"path":'})
            emit("content_block_delta", index=0, delta={"type": "input_json_delta", "partial_json": '"."}'})
        emit("content_block_stop", index=0)
        emit("message_delta", delta={"stop_reason": "end_turn" if has_result else "tool_use"})
        emit("message_stop")

    def reply(self, message, delayed_tail=None, delay=5):
        if self.streaming:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()

            def emit(delta, finish=None):
                event = {"choices": [{"delta": delta, "finish_reason": finish}]}
                self.wfile.write(("data: " + json.dumps(event) + "\n\n").encode())
                self.wfile.flush()

            if "tool_calls" in message:
                for index, call in enumerate(message["tool_calls"]):
                    name = call["function"]["name"]
                    arguments = call["function"]["arguments"]
                    middle = len(arguments) // 2
                    emit({"tool_calls": [{"index": index, "id": call["id"],
                        "function": {"name": name, "arguments": arguments[:middle]}}]})
                    if call["id"] == "early-tool":
                        time.sleep(delay)
                    emit({"tool_calls": [{"index": index, "function": {"arguments": arguments[middle:]}}]})
                emit({}, "tool_calls")
            else:
                emit({"content": message["content"]})
                if delayed_tail is not None:
                    time.sleep(delay)
                    emit({"content": delayed_tail})
                emit({}, "stop")
            self.wfile.write(b"data: [DONE]\n\n")
            return

        data = json.dumps({"choices": [{"message": message}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=18881)
    ThreadingHTTPServer(("127.0.0.1", parser.parse_args().port), Model).serve_forever()
