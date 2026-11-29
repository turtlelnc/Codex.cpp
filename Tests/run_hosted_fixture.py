"""Start real Codex.cpp with a deterministic model and an isolated state directory."""

import argparse
import json
import os
import re
import signal
import subprocess
import threading
import time
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path


class Model(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def respond(self, data):
        content = json.dumps(data).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(content)))
        self.end_headers()
        self.wfile.write(content)

    def do_GET(self):
        self.respond({"data": [{"id": "fixture"}]})

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers["Content-Length"])))
        items = body["input"]
        user_index = max(i for i, item in enumerate(items) if item.get("role") == "user")
        prompt = json.dumps(items[user_index].get("content", ""))
        label = ("deny" if "DENY" in prompt else "stop" if "STOP" in prompt else "note")
        finished = any(item.get("type") == "function_call_output" for item in items[user_index + 1:])
        if finished:
            output = [{"type": "message", "role": "assistant",
                       "content": [{"type": "output_text", "text": "DONE " + label}]}]
        else:
            output = [{"type": "function_call", "call_id": "fixture-write-" + label,
                       "name": "write_file", "arguments": json.dumps({
                           "path": label + ".txt", "content": "Codex iOS integration fixture\n"})}]
        self.respond({"id": "fixture", "output": output})


def run(binary, state, listen, port, origin):
    with ThreadingHTTPServer(("127.0.0.1", 0), Model) as model:
        threading.Thread(target=model.serve_forever, daemon=True).start()
        home = state / "home"
        root = state / "state"
        os.umask(0o077)
        state.mkdir(parents=True, exist_ok=False)
        credentials = str(state / "connection.json")
        env = {**os.environ, "CODEX_CPP_HOME": str(home),
               "NO_PROXY": "127.0.0.1,localhost," + listen,
               "no_proxy": "127.0.0.1,localhost," + listen}

        prefix = [binary, "serve", "--state-dir", str(root)]
        provision = subprocess.check_output(prefix + ["--add-user", "ios-fixture"], text=True, env=env)
        token = re.search(r"Login token \(save privately\): (\w+)", provision)[1]
        args = prefix + ["--host", listen, "--port", str(port), "--origin", origin]
        print("Starting " + " ".join(args), flush=True)
        with (state / "server.log").open("w") as log, subprocess.Popen(
                args, env=env, stdout=log, stderr=log) as server:
            opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
            headers = {"Origin": origin, "Content-Type": "application/json", "X-Codex-Protocol": "1"}

            def request(route, body=None):
                payload = json.dumps(body).encode() if body is not None else None
                req = urllib.request.Request(origin + "/api/" + route, payload, headers)
                with opener.open(req, timeout=4) as response:
                    return json.load(response), response.headers

            try:
                for _ in range(80):
                    if server.poll() is not None:
                        raise RuntimeError("Codex.cpp exited before becoming ready")
                    try:
                        request("protocol")
                        break
                    except OSError:
                        time.sleep(0.1)
                else:
                    raise RuntimeError("Codex.cpp did not listen")
                _, reply = request("login", {"username": "ios-fixture", "password": token})
                headers["Cookie"] = reply["Set-Cookie"].split(";", 1)[0]
                me, _ = request("me")
                headers["X-CSRF-Token"] = me["csrf"]

                def rpc(project, op, **payload):
                    response, _ = request("rpc", {"project": project, "scope": "shared",
                                                  "op": op, **payload})
                    return response["result"]

                for project in ("swift-e2e", "sim-ui", "ipad-demo"):
                    rpc(project, "create", name=project)
                    provider = rpc(project, "provider_save", name="Local model fixture",
                                   base_url="http://127.0.0.1:" + str(model.server_port),
                                   api="responses", models=["fixture"], key="fixture-only")
                    rpc(project, "provider_use", id=provider["id"])
                request("logout", {})
                Path(credentials).write_text(json.dumps({
                    "address": origin, "username": "ios-fixture", "token": token
                }))
                print("Ready. Disposable login details: " + credentials, flush=True)
                server.wait()
            finally:
                if server.poll() is None:
                    server.terminate()
                    try:
                        server.wait(timeout=8)
                    except subprocess.TimeoutExpired:
                        server.kill()


def shutdown(_signum, _frame):
    raise SystemExit(0)


if __name__ == "__main__":
    signal.signal(signal.SIGTERM, shutdown)
    parser = argparse.ArgumentParser()
    parser.add_argument("binary")
    parser.add_argument("directory", type=Path)
    parser.add_argument("--listen", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=18762)
    options = parser.parse_args()
    run(str(Path(options.binary).resolve()), options.directory, options.listen, options.port,
        f"http://{options.listen}:{options.port}")
