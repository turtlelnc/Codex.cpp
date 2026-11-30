"""Local protocol fixture. Credentials are disposable and intentionally public."""

import argparse
import json
import socket
import ssl
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

FEATURES = ["scope-auth.v1", "snapshot.full.v1", "approval.bound.v1",
            "request-id.v1", "team.write.v1", "stop.job.v1", "login.job.v1", "plugin.selection.v1",
            "suggestions.v1", "settings.reasoning.v1", "settings.steps.v1"]
JOBS = {}
ACTIVE = {}
LOGINS = {}
PREFERENCES = {}
SESSIONS = {"alpha": "a", "beta": "b"}
LOCK = threading.Lock()


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def answer(self, body, status=200, cookie=None):
        payload = json.dumps(body).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(payload)))
        if cookie:
            self.send_header("Set-Cookie", cookie)
        self.end_headers()
        try:
            self.wfile.write(payload)
        except (BrokenPipeError, ConnectionResetError):
            pass

    def error(self, message, status=400):
        self.answer({"error": message}, status)

    def signed_in(self):
        return self.headers.get("Cookie") == "codex_session_fixture=test-session"

    def do_GET(self):
        if self.path == "/api/protocol":
            self.answer({"application": "codex-cpp", "mode": "server",
                         "protocols": [self.server.protocol], "capabilities": FEATURES})
        elif self.path == "/api/me" and self.signed_in():
            self.answer({"mode": "server", "username": "fixture", "csrf": "fixture-csrf"})
        else:
            self.error("Login required", 401)

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers.get("Content-Length", "0"))))
        if self.path == "/api/login":
            print("login attempted", flush=True)
            if body != {"username": "fixture", "password": "fixture-token"}:
                self.error("Invalid login")
            else:
                self.answer({"ok": True}, cookie="codex_session_fixture=test-session; HttpOnly; Path=/")
            return
        if not self.signed_in():
            self.error("Login required", 401)
            return
        if self.headers.get("X-CSRF-Token") != "fixture-csrf":
            self.error("CSRF token required")
            return
        if self.path == "/api/logout":
            self.answer({"ok": True})
            return
        if self.headers.get("X-Codex-Protocol") != "1":
            self.error("Protocol changed", 426)
            return
        op, project = body["op"], body.get("project")
        if op == "projects":
            self.answer({"result": {"projects": ["alpha", "beta"]}})
            return
        if project not in SESSIONS or body.get("scope") != "shared":
            self.error("Invalid scope")
            return
        if op == "snapshot" and project == "alpha":
            time.sleep(0.22)
        with LOCK:
            result = self.rpc(op, project, body)
        if result is not None:
            self.answer({"result": result})

    def rpc(self, op, project, body):
        if op in ("preferences", "preferences_save"):
            preferences = PREFERENCES.setdefault(project, {
                "side_chat": True, "auto_suggestions": False, "carry_reasoning": False, "max_steps": ""
            })
            if op == "preferences_save":
                preferences.update({key: body[key] for key in preferences if key in body})
            return dict(preferences)
        current = ACTIVE.get(project)
        login = next((row for row in LOGINS.values()
                      if row["project"] == project and row["status"] == "running"), None)
        if op == "login":
            request = body["request_id"]
            row = LOGINS.setdefault(request, {
                "id": "login-" + request, "rid": request, "project": project,
                "actor": "fixture", "op": "login", "scope": "shared", "status": "running"
            })
            return {"job": row["id"], "status": row["status"]}
        if op == "stop" and login and body.get("expected_job") == login["id"]:
            login["status"] = "cancelled"
            return {"stopped": True}
        if op == "providers":
            return {"active": "codex", "providers": [{"id": "codex", "name": "Codex", "models": []}]}
        if op == "files":
            return {"files": ["README.md", "src/main.cpp"]}
        if op == "diff":
            return {"diff": "", "untracked": [], "truncated": False}
        if op == "plugin_catalog":
            return {"plugins": [{"id": "fixture-notes", "description": "Fixture plugin"}]}
        session = SESSIONS[project]
        if op == "session":
            if current and current["status"] == "running":
                self.error("Wait for task completion")
                return
            SESSIONS[project] = body["session_id"]
            return {"selected": True}
        if op == "snapshot":
            pending = ({"call_id": "approve-" + current["id"], "tool": "write_file",
                        "arguments": {"path": "note.txt", "content": "fixture"}}
                       if current and current["status"] == "running" else None)
            rows = [{"row_key": "history", "k": "assistant", "text": "History " + (session or "new")}]
            for job in JOBS.values():
                if job["project"] == project and job["session"] == session and job["status"] != "running":
                    rows.append({"row_key": job["id"], "k": "assistant", "text": job["result"]["error"] or "Finished"})
            return {"session_id": session, "busy": pending is not None or login is not None, "pending": pending,
                    "active_login_job": login["id"] if login else None,
                    "events": [{"type": "login.notice", "payload": {
                        "text": "Open https://auth.openai.com/codex/device and enter: FIXT-1234"
                    }}] if login else [],
                    "timeline": rows, "active_job": current["id"] if pending else None,
                    "sessions": [{"id": "a", "title": "Session A"}, {"id": "b", "title": "Session B"}]}
        if op == "project_status":
            return {"owner": "fixture", "jobs": [row for row in [*JOBS.values(), *LOGINS.values()]
                                                   if row["project"] == project]}
        if op == "send":
            request = body["request_id"]
            if request in JOBS:
                prior = JOBS[request]
                if prior["packet"] != body:
                    self.error("request_id already used for a different task")
                    return
                return {"job": prior["id"], "status": prior["status"], "duplicate": True}
            if "requested_plugin" in body and body["requested_plugin"] != "fixture-notes":
                self.error("Requested plugin is unavailable: " + body["requested_plugin"])
                return
            if body["expected_session"] != (session or ""):
                self.error("Session changed")
                return
            job = {"id": "job-" + str(len(JOBS) + 1), "packet": body, "rid": request, "project": project,
                   "session": session, "actor": "fixture", "op": "send", "scope": "shared", "status": "running"}
            if "requested_plugin" in body:
                job["requested_plugin"] = body["requested_plugin"]
            JOBS[request] = ACTIVE[project] = job
            print("accepted", project, job["id"], flush=True)
            if body["text"] == "drop-response":
                self.close_connection = True
                self.connection.shutdown(socket.SHUT_RDWR)
                return
            return {"job": job["id"], "status": job["status"]}
        if not current or current["status"] != "running" or body["expected_session"] != (session or ""):
            self.error("Task or approval is stale")
            return
        if op == "approve" and body.get("approval") == "approve-" + current["id"]:
            current["status"] = "completed"
            current["result"] = {"error": "" if body["allow"] else "Denied"}
            return {"recorded": True}
        if op == "stop" and body.get("expected_job") == current["id"]:
            current["status"] = "cancelled"
            current["result"] = {"error": "Stopped"}
            return {"stopped": True}
        self.error("Task or approval is stale")


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("--port", type=int, default=18761)
    parser.add_argument("--protocol", type=int, default=1)
    parser.add_argument("--cert")
    parser.add_argument("--key")
    options = parser.parse_args()
    with ThreadingHTTPServer(("127.0.0.1", options.port), Handler) as server:
        server.protocol = options.protocol
        if options.cert:
            tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            tls.load_cert_chain(options.cert, options.key)
            server.socket = tls.wrap_socket(server.socket, server_side=True)
        print("ready", flush=True)
        server.serve_forever()
