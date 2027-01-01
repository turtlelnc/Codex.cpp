"""Exercise standalone metadata writes with an independent Git client."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()


def native(command, root, *args, fails=False):
    result = subprocess.run(
        [binary, command, root, *args], capture_output=True,
        env=dict(os.environ, GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="fixture@example.invalid"),
    )
    if result.returncode != int(fails):
        raise RuntimeError(f"{command} {args}: exit {result.returncode}, {result.stderr!r}")
    return result.stdout.strip()


def git(root, *args):
    return subprocess.check_output(["git", "-C", root, *args]).strip()


with tempfile.TemporaryDirectory(prefix="minigit writes ") as directory:
    os.environ.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
    base = Path(directory)
    bare = base / "bare"
    bare.mkdir()
    for name in ("../escape", "refs//bad", "bad.lock", "bad/"):
        native("init-bare", bare, name, fails=True)
        assert not list(bare.iterdir())
    native("init-bare", bare, "shared")
    assert git(bare, "rev-parse", "--is-bare-repository") == b"true"
    assert git(bare, "symbolic-ref", "HEAD") == b"refs/heads/shared"
    native("init-bare", bare, "other", fails=True)
    assert git(bare, "symbolic-ref", "HEAD") == b"refs/heads/shared"

    for fmt in ("sha1", "sha256"):
        root = base / fmt
        root.mkdir()
        native("init", root, fmt)
        path = root / "two words"
        path.write_bytes(b"first\0commit")
        native("add", root, path.name)
        first = native("commit", root, "first")
        native("branch", root, "topic/one")
        native("branch", root, "topic/one", fails=True)
        assert git(root, "rev-parse", "topic/one") == first
        path.write_bytes(b"second")
        index = root / ".git/index"
        previous = index.read_bytes()
        lock = index.with_suffix(".lock")
        lock.write_bytes(b"held")
        native("add", root, path.name, fails=True)
        assert index.read_bytes() == previous and lock.read_bytes() == b"held"
        lock.unlink()
        native("add", root, path.name)
        second = native("commit", root, "second")
        assert git(root, "rev-parse", "HEAD") == second
        assert git(root, "rev-parse", "HEAD^") == first
        assert git(root, "show", "HEAD^:two words") == b"first\0commit"
        assert git(root, "show", "HEAD:two words") == b"second"
        assert git(root, "status", "--porcelain") == b""
        git(root, "fsck", "--strict")
        print("PASS", fmt, "metadata initialization, lock contention, commits and branches")
