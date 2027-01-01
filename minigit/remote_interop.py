"""Smart HTTP round trips against the real Git CGI, with no Git on the client PATH."""
import http.server
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import urllib.parse

binary = Path(sys.argv[1]).resolve()
os.environ.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                  GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="a@example.invalid",
                  GIT_COMMITTER_NAME="Fixture", GIT_COMMITTER_EMAIL="a@example.invalid")


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args]).strip()


def mini(*args, fails=False):
    result = subprocess.run([binary, *args], capture_output=True, timeout=30,
                            env=dict(os.environ, PATH="", NO_PROXY="*"))
    assert result.returncode == int(fails), (args, result.stderr)


class Backend(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def serve_git(self):
        parsed = urllib.parse.urlsplit(self.path)
        length = int(self.headers.get("Content-Length", 0))
        env = dict(os.environ, PATH_INFO=parsed.path, GIT_PROJECT_ROOT=str(self.server.root),
                   QUERY_STRING=parsed.query, GIT_HTTP_EXPORT_ALL="1", REMOTE_USER="fixture",
                   REQUEST_METHOD=self.command, CONTENT_TYPE=self.headers.get("Content-Type", ""),
                   CONTENT_LENGTH=str(length))
        response = subprocess.check_output(["git", "http-backend"], input=self.rfile.read(length), env=env)
        headers, body = response.split(b"\r\n\r\n", 1)
        if self.command == "POST" and self.server.damage:
            body = body[:-1] + bytes([body[-1] ^ 1])
        self.send_response(200)
        for line in headers.decode().splitlines():
            key, value = line.split(": ", 1)
            self.send_header(key, value)
        self.end_headers()
        self.wfile.write(body)

    do_GET = serve_git
    do_POST = serve_git


def roundtrip(server, fmt):
    seed = server.root / ("seed-" + fmt)
    seed.mkdir()
    git(seed, "init", "-q", "--object-format=" + fmt, "-b", "topic/test")
    for i in range(6):
        (seed / "binary").write_bytes(b"data\x00" * 5000 + bytes([i]))
        git(seed, "add", "binary")
        git(seed, "commit", "-qm", "version " + str(i))
    remote = server.root / (fmt + ".git")
    git(seed, "clone", "-q", "--bare", ".", remote)
    git(remote, "repack", "-ad")
    url = f"http://127.0.0.1:{server.server_port}/{remote.name}"
    dest = server.root / ("clone " + fmt)
    server.damage = True
    mini("clone", url, dest, fails=True)
    assert not dest.exists()
    server.damage = False
    mini("clone", url, dest)
    assert git(dest, "rev-parse", "--show-object-format").decode() == fmt
    assert git(dest, "symbolic-ref", "HEAD") == b"refs/heads/topic/test"
    assert git(dest, "rev-parse", "@{upstream}") == git(remote, "rev-parse", "HEAD")
    assert git(dest, "remote", "get-url", "origin").decode() == url
    assert git(dest, "status", "--porcelain") == b""
    assert (dest / "binary").read_bytes() == (seed / "binary").read_bytes()
    mini("clone", url, dest, fails=True)
    (dest / "note").write_bytes(b"written by MiniGit\n")
    mini("add", dest, "note")
    mini("commit", dest, "publish")
    mini("push", dest, url, "topic/test")
    assert git(remote, "show", "HEAD:note") == b"written by MiniGit"
    git(remote, "fsck", "--strict")
    empty = server.root / ("empty-" + fmt + ".git")
    git(seed, "init", "--bare", "-q", "--object-format=" + fmt, "-b", "topic/test", empty)
    mini("push", dest, url.replace(remote.name, empty.name), "topic/test")
    assert git(empty, "rev-parse", "HEAD") == git(dest, "rev-parse", "HEAD")
    git(empty, "fsck", "--strict")
    mini("branch", dest, "feature")
    mini("push", dest, url, "feature")
    assert git(remote, "rev-parse", "feature") == git(dest, "rev-parse", "HEAD")
    old = git(seed, "rev-parse", "HEAD")
    (seed / "dirty").write_bytes(b"do not modify")
    mini("push", seed, url, "topic/test", fails=True)
    mini("fetch", seed, url, "topic/test")
    assert git(seed, "rev-parse", "FETCH_HEAD") == git(remote, "rev-parse", "HEAD")
    assert git(seed, "rev-parse", "HEAD") == old
    assert (seed / "dirty").read_bytes() == b"do not modify"
    (seed / "dirty").unlink()
    mini("merge", seed, "FETCH_HEAD")
    assert git(seed, "rev-parse", "HEAD") == git(remote, "rev-parse", "HEAD")
    git(seed, "fsck", "--strict")
    before = (seed / ".git/FETCH_HEAD").read_bytes()
    server.damage = True
    mini("fetch", seed, url, "topic/test", fails=True)
    assert (seed / ".git/FETCH_HEAD").read_bytes() == before
    mini("fetch", seed, url, "topic/test", "--auth", fails=True)
    mini("fetch", seed, "file:///tmp/repo", fails=True)
    print("PASS", fmt, "HTTP clone, fetch, fast-forward push, corruption and stale tip rejection")


with tempfile.TemporaryDirectory() as temp, http.server.HTTPServer(("127.0.0.1", 0), Backend) as server:
    server.root = Path(temp)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        for fmt in ("sha1", "sha256"):
            roundtrip(server, fmt)
    finally:
        server.shutdown()
