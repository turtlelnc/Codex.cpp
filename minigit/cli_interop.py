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
