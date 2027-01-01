"""Compare MiniGit's binary output with Git in disposable repositories."""
import os
from pathlib import Path
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args])


def check(repo, command, *args, expected):
    # The reference tool is unavailable to the implementation being tested.
    actual = subprocess.check_output([binary, command, repo, *args], env=dict(os.environ, PATH=""))
    if actual != expected:
        raise RuntimeError(f"{command} {args} differs from Git in {repo}")


def compare(repo):
    check(repo, "ls-files", expected=git(repo, "ls-files", "--stage", "-z"))
    check(repo, "show", "dir/deep/data", expected=git(repo, "show", "HEAD:dir/deep/data"))
    for folder in ("", "dir", "dir/deep"):
        check(repo, "ls-tree", folder, expected=git(repo, "ls-tree", "-z", "HEAD:" + folder))


with tempfile.TemporaryDirectory(prefix="minigit-cli-") as tmp:
    os.environ.update(GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1")
    for fmt in ("sha1", "sha256"):
        root = Path(tmp) / fmt
        root.mkdir()
        git(root, "init", "-q", "--initial-branch=main", "--object-format=" + fmt)
        (root / "dir/deep").mkdir(parents=True)
        for name in ("dir/deep/data", "dir/two words", "dir.txt", "中文"):
            (root / name).write_bytes(b"fixture\x00data")
        if os.name == "posix":
            (root / "link").symlink_to("dir")
            (root / "tab\tand\nnewline").write_bytes(b"raw")
        git(root, "add", ".")
        git(root, "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
            "commit", "-qm", "base")
        # Keep similar binary revisions so Git can delta-compress the pack.
        for n in range(5):
            (root / "dir/deep/data").write_bytes(b"fixture\x00" * 2048 + bytes([n]))
            git(root, "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                "commit", "-qam", f"revision {n}")
        (root / "dir/deep/data").write_bytes(b"staged")
        git(root, "add", "dir/deep/data")
        compare(root)
        git(root, "repack", "-ad")
        git(root, "prune-packed")
        compare(root)
        linked = Path(tmp) / (fmt + "-linked")
        git(root, "worktree", "add", "-q", "--detach", linked)
        compare(linked)
        bare = Path(tmp) / (fmt + "-bare")
        git(root, "clone", "-q", "--bare", ".", bare)
        check(bare, "show", "dir/deep/data", expected=git(root, "show", "HEAD:dir/deep/data"))
        for invalid in ("link", "dir/../dir", "dir/deep/data", "missing"):
            result = subprocess.run([binary, "ls-tree", root, invalid], capture_output=True)
            if result.returncode != 1 or result.stdout:
                raise RuntimeError(f"Expected directory lookup to fail for {invalid}")
        for invalid in ("link", "link/deep/data", "dir", "missing"):
            result = subprocess.run([binary, "show", root, invalid], capture_output=True)
            if result.returncode != 1 or result.stdout:
                raise RuntimeError(f"Expected file lookup to fail for {invalid}")
        print("PASS", fmt, "loose and packed HEAD trees, staged index, linked worktree")

        check(root, "log", expected=git(root, "log", "-z", "--format=%H%x09%s"))
        check(root, "log", "HEAD~2", expected=git(root, "log", "-z", "--format=%H%x09%s", "HEAD~2"))
        (root / ".gitignore").write_text("*.tmp\n/ignored/\ndir/**/hidden\n")
        (root / "dir/.gitignore").write_text("!keep.tmp\n")
        (root / "ignored").mkdir()
        for name in ("ignored/a", "dir/deep/hidden", "dir/keep.tmp", "a.tmp", "dir/drop.tmp"):
            (root / name).write_text("sample")
        (root / "dir.txt").unlink()
        (root / "dir/deep/data").write_bytes(b"unstaged\n")
        records = git(root, "status", "--porcelain=v1", "--no-renames", "-uall", "-z")
        flags = {b"??": 128, b" D": 512, b"MM": 258}
        expected = sorted((item[3:], flags[item[:2]]) for item in records.split(b"\0") if item)
        check(root, "status", expected=b"".join(str(flag).encode()+b"\t"+name+b"\0" for name, flag in expected))
        if os.name == "posix":
            assert subprocess.run([binary, "diff", root], capture_output=True).returncode == 1
            git(linked, "rm", "-q", "link")
            git(linked, "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                "commit", "-qm", "remove link")
        (linked / "dir/deep/data").write_bytes(b"unstaged\n")
        (linked / "dir.txt").unlink()
        check(linked, "diff", expected=git(linked, "diff", "--no-renames", "HEAD"))


def native(root, op, *args, fails=False):
    env = dict(os.environ, PATH="", GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="test@example.invalid")
    result = subprocess.run([binary, op, root, *args], env=env, capture_output=True)
    if result.returncode != int(fails):
        raise RuntimeError(f"{op} {args}: {result.stderr!r}")
    return result.stdout.strip()


if os.name == "posix":
    with tempfile.TemporaryDirectory(prefix="minigit-write-") as tmp:
        for fmt in ("sha256", "sha1"):
            root = Path(tmp) / fmt
            root.mkdir()
            native(root, "init", *([] if fmt == "sha256" else [fmt]))
            native(root, "init", fails=True)
            assert git(root, "rev-parse", "--show-object-format").strip().decode() == fmt
            (root / "dir").mkdir()
            (root / "dir/a").write_bytes(b"staged\x00data")
            (root / "dir.txt").write_text("executable")
            (root / "dir.txt").chmod(0o755)
            (root / "link").symlink_to("dir/a")
            (root / ".gitignore").write_text("*.secret\n")
            (root / "key.secret").write_text("ignored")
            native(root, "add", "key.secret", fails=True)
            native(root, "add", "dir/a", "dir.txt", "link")
            check(root, "ls-files", expected=git(root, "ls-files", "--stage", "-z"))
            index = root / ".git/index"
            staged = index.read_bytes()
            (root / "dir/a").write_text("unstaged")
            for bad in ("../outside", ".git/config", "missing", "link/child"):
                native(root, "add", "dir/a", bad, fails=True)
                assert index.read_bytes() == staged
            first = native(root, "commit", "first")
            assert first == git(root, "rev-parse", "HEAD").strip()
            assert git(root, "show", "HEAD:dir/a") == b"staged\x00data"
            native(root, "commit", "empty", fails=True)
            git(root, "gc", "--quiet")
            (root / "dir.txt").unlink()
            native(root, "add", "dir.txt", "dir/a")
            for lock, op, arg in (("index.lock", "add", "dir/a"), ("HEAD.lock", "commit", "blocked"),
                                  ("refs/heads/main.lock", "commit", "blocked")):
                path = root / ".git" / lock
                path.write_bytes(b"held")
                before = index.read_bytes()
                native(root, op, arg, fails=True)
                assert index.read_bytes() == before and path.read_bytes() == b"held"
                assert git(root, "rev-parse", "HEAD").strip() == first
                path.unlink()
            second = native(root, "commit", "second")
            assert git(root, "rev-parse", "HEAD^").strip() == first
            assert git(root, "rev-parse", "HEAD").strip() == second
            assert git(root, "status", "--porcelain") == b"?? .gitignore\n"
            git(root, "checkout", "-qb", "topic/nested")
            git(root, "update-index", "--index-version=4")
            (root / "from-git").write_text("git staged file")
            git(root, "add", "from-git")
            native(root, "add", ".gitignore")
            native(root, "commit", "nested branch")
            assert git(root, "show", "HEAD:from-git") == b"git staged file"
            assert git(root, "rev-parse", "main").strip() == second
            assert git(root, "status", "--porcelain") == b""
            git(root, "fsck", "--strict", "--no-dangling")
            print("PASS", fmt, "native staging, commit, Git fsck and lock contention")

            # The checkout implementation refuses linked trees. Exercise clean
            # and conflicting transitions in an independent ordinary worktree.
            work = Path(tmp) / ("merge-" + fmt)
            work.mkdir()
            native(work, "init", fmt)
            note = work / "note"
            def save(content, message):
                note.write_text(content)
                native(work, "add", "note")
                return native(work, "commit", message)

            initial = save("one\ntwo\nthree\n", "base")
            native(work, "branch", "topic/test")
            native(work, "branch", "topic/test", fails=True)
            native(work, "checkout", "topic/test")
            side = save("ONE\ntwo\nthree\n", "topic")
            native(work, "checkout", "main")
            assert git(work, "rev-parse", "HEAD").strip() == initial
            native(work, "merge", "topic/test")
            assert git(work, "rev-parse", "HEAD").strip() == side
            native(work, "branch", "other")
            left = save("ONE\ntwo\nTHREE\n", "left")
            native(work, "checkout", "other")
            right = save("first\ntwo\nthree\n", "right")
            native(work, "merge", "main")
            assert note.read_text() == "first\ntwo\nTHREE\n"
            assert git(work, "rev-parse", "HEAD^1", "HEAD^2").splitlines() == [right, left]
            assert git(work, "status", "--porcelain") == b""
            native(work, "checkout", "main")
            saved = save("conflict\ntwo\nTHREE\n", "conflict")
            index = work / ".git/index"
            before = index.read_bytes()
            native(work, "merge", "other", fails=True)
            assert git(work, "rev-parse", "HEAD").strip() == saved
            assert index.read_bytes() == before and note.read_text().startswith("conflict")
            note.write_text("dirty")
            native(work, "checkout", "other", fails=True)
            assert note.read_text() == "dirty" and index.read_bytes() == before
            git(work, "fsck", "--strict", "--no-dangling")
            print("PASS", fmt, "branch, checkout, fast-forward, three-way merge and rollback")
