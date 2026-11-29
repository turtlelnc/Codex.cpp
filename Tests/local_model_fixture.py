"""Deterministic Chat Completions provider for the on-device Agent UI smoke test."""

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json


class Model(BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != "/models":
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
        messages = request["messages"]
        steps = [entry for entry in messages if entry["role"] == "tool"]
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

    def reply(self, message):
        data = json.dumps({"choices": [{"message": message}]}).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)


if __name__ == "__main__":
    ThreadingHTTPServer(("127.0.0.1", 18879), Model).serve_forever()
