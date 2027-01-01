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
        request = self.rfile.read(length)
        if self.command == "POST":
            self.server.posts.append(request)
        response = subprocess.check_output(["git", "http-backend"], input=request, env=env)
        headers, body = response.split(b"\r\n\r\n", 1)
        if self.command == "POST" and self.server.damage:
            body = body[:-1] + bytes([body[-1] ^ 1])
        self.send_response(200)
        for line in headers.decode().splitlines():
            key, value = line.split(": ", 1)
            self.send_header(key, value)
        if self.command == "POST" and self.server.cut:
            self.server.cut -= 1
            self.send_header("Content-Length", str(len(body)))
            body = body[:len(body)//2]
            self.close_connection = True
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
    server.posts, server.cut = [], 0
    server.damage = True
    mini("clone", url, dest, fails=True)
    assert not dest.exists()
    server.damage = False
    shallow = server.root / ("shallow-" + fmt)
    mini("clone", url, shallow, "--depth", "0", fails=True)
    server.posts, server.cut = [], 1
    mini("clone", url, shallow, "--depth", "2")
    assert len(server.posts) == 2 and server.posts[0] == server.posts[1]
    assert git(shallow, "rev-list", "--count", "HEAD") == b"2"
    git(shallow, "fsck", "--strict")
    mini("log", shallow)
    mini("push", shallow, url, "topic/test", fails=True)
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
    server.posts, server.cut = [], 1
    mini("push", dest, url, "topic/test", fails=True)
    assert len(server.posts) == 1
    mini("fetch", shallow, url)
    assert b"have " + git(seed, "rev-parse", "HEAD") in server.posts[-1]
    assert git(shallow, "rev-list", "--count", "FETCH_HEAD") == b"3"
    mini("fetch", shallow, url, "--unshallow")
    assert b"have " not in server.posts[-1]
    assert git(shallow, "rev-list", "--count", "FETCH_HEAD") == b"7"
    assert git(shallow, "rev-parse", "--is-shallow-repository") == b"false"
    git(shallow, "fsck", "--strict")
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
    server.damage = False
    module_id = git(seed, "rev-parse", "HEAD").decode()
    git(seed, "update-index", "--add", "--cacheinfo", "160000", module_id, "deps/module")
    git(seed, "commit", "-qm", "gitlink")
    git(seed, "push", "-q", remote, "HEAD:refs/heads/modules")
    modules = server.root / ("modules-" + fmt)
    mini("clone", url, modules, "modules", "--depth", "1")
    assert list((modules / "deps/module").iterdir()) == []
    assert git(modules, "ls-files", "-s") == git(seed, "ls-files", "-s")
    assert git(modules, "status", "--porcelain") == b""
    git(modules, "fsck", "--strict")
    if os.name == "posix":
        git(seed, "reset", "--hard", "HEAD^")
        (seed / "dir").mkdir()
        link = seed / "dir/alias"
        link.symlink_to("../binary")
        git(seed, "add", "dir/alias")
        git(seed, "commit", "-qm", "safe relative link")
        git(seed, "push", "-q", remote, "HEAD:refs/heads/links")
        linked = server.root / ("links-" + fmt)
        mini("clone", url, linked, "links")
        assert os.readlink(linked / "dir/alias") == "../binary"
        assert git(linked, "status", "--porcelain") == b""
        for target in ("../../outside", "/etc/hosts", "../.git/config", "alias", "missing"):
            link.unlink()
            link.symlink_to(target)
            git(seed, "commit", "-qam", "unsupported link")
            git(seed, "push", "-q", remote, "HEAD:refs/heads/links")
            rejected = server.root / ("rejected-" + fmt)
            mini("clone", url, rejected, "links", fails=True)
            assert not rejected.exists() and not Path(str(rejected) + ".minigit-clone").exists()
    print("PASS", fmt, "HTTP clone, fetch, fast-forward push, corruption and stale tip rejection")


with tempfile.TemporaryDirectory() as temp, http.server.HTTPServer(("127.0.0.1", 0), Backend) as server:
    server.root = Path(temp)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        for fmt in ("sha1", "sha256"):
            roundtrip(server, fmt)
    finally:
        server.shutdown()
