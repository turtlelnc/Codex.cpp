"""Exercise MiniGit's three-way merge using repositories created by Git."""
import pathlib
import subprocess
import sys
import tempfile


MINIGIT = pathlib.Path(sys.argv[1]).resolve()


def git(repo, *args):
    return subprocess.check_output(["git", "-C", str(repo), *args], text=True).strip()


def write(repo, name, text):
    (repo / name).write_bytes(text.encode("utf-8"))


def init(repo):
    repo.mkdir()
    git(repo, "init", "-q", "-b", "main")
    git(repo, "config", "user.name", "Merge fixture")
    git(repo, "config", "user.email", "merge@example.com")
    git(repo, "config", "core.autocrlf", "false")
    git(repo, "config", "commit.gpgsign", "false")


def commit(repo):
    git(repo, "add", "-A")
    git(repo, "commit", "-qm", "fixture")
    return git(repo, "rev-parse", "HEAD")


def merge(repo, branch, status=0):
    result = subprocess.run(
        [str(MINIGIT), "merge", str(repo), branch], text=True, capture_output=True
    )
    assert result.returncode == status, (result.stdout, result.stderr)
    return result


def check_parents(repo, ours, theirs):
    assert git(repo, "show", "-s", "--format=%P", "HEAD") == f"{ours} {theirs}"
    assert git(repo, "status", "--porcelain") == ""


def disjoint(repo):
    init(repo)
    write(repo, "text", "one\ntwo\nthree\nfour\nfive\nsix\nseven\n")
    commit(repo)
    git(repo, "branch", "other")
    write(repo, "text", "ONE\ntwo\nthree\nfour\nFIVE\nsix\nseven\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    write(repo, "text", "one\nTWO\nthree\nfour\nfive\nsix\nSEVEN\n")
    theirs = commit(repo)
    git(repo, "checkout", "-q", "main")

    merge(repo, "other")
    assert (repo / "text").read_bytes() == b"ONE\nTWO\nthree\nfour\nFIVE\nsix\nSEVEN\n"
    check_parents(repo, ours, theirs)


def rename_and_edit(repo):
    init(repo)
    write(repo, "old", "original\n")
    commit(repo)
    git(repo, "branch", "other")
    write(repo, "old", "modified\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    git(repo, "mv", "old", "new")
    theirs = commit(repo)
    git(repo, "checkout", "-q", "main")

    merge(repo, "other")
    assert not (repo / "old").exists()
    assert (repo / "new").read_bytes() == b"modified\n"
    check_parents(repo, ours, theirs)


def modified_rename(repo, ambiguous=False):
    init(repo)
    write(repo, "old", "common one\ncommon two\ncommon three\nleft\nright\n")
    commit(repo)
    git(repo, "branch", "other")
    write(repo, "old", "common one\ncommon two\ncommon three\nours\nright\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    git(repo, "mv", "old", "new")
    write(repo, "new", "common one\ncommon two\ncommon three\nleft\ntheirs\n")
    if ambiguous:
        write(repo, "another", "common one\ncommon two\ncommon three\nsimilar\n")
    theirs = commit(repo)
    git(repo, "checkout", "-q", "main")
    if ambiguous:
        merge(repo, "other", status=1)
        assert git(repo, "rev-parse", "HEAD") == ours
        assert not (repo / "new").exists()
        return
    merge(repo, "other")
    assert not (repo / "old").exists()
    assert (repo / "new").read_bytes() == b"common one\ncommon two\ncommon three\nours\ntheirs\n"
    check_parents(repo, ours, theirs)


def independent_bases(repo):
    init(repo)
    write(repo, "base", "original\n")
    commit(repo)
    git(repo, "branch", "other")
    write(repo, "first", "first base\n")
    first = commit(repo)
    git(repo, "checkout", "-q", "other")
    write(repo, "second", "second base\n")
    second = commit(repo)
    git(repo, "checkout", "-q", "main")
    git(repo, "merge", "-q", "--no-ff", "-m", "first merge", "other")
    tree = git(repo, "rev-parse", "HEAD^{tree}")
    reverse = git(repo, "commit-tree", tree, "-p", second, "-p", first, "-m", "reverse merge")
    git(repo, "branch", "-f", "other", reverse)
    write(repo, "left", "ours\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    write(repo, "right", "theirs\n")
    theirs = commit(repo)
    git(repo, "checkout", "-q", "main")
    assert set(git(repo, "merge-base", "--all", "HEAD", "other").splitlines()) == {first, second}
    merge(repo, "other")
    assert (repo / "left").read_bytes() == b"ours\n"
    assert (repo / "right").read_bytes() == b"theirs\n"
    check_parents(repo, ours, theirs)


def detect_conflicts(repo, renames):
    init(repo)
    write(repo, "file", "original\n")
    write(repo, "clean", "original\n")
    commit(repo)
    git(repo, "branch", "other")
    if renames:
        git(repo, "mv", "file", "first")
    else:
        write(repo, "file", "left\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    if renames:
        git(repo, "mv", "file", "second")
    else:
        write(repo, "file", "right\n")
    write(repo, "clean", "opposite change\n")
    commit(repo)
    git(repo, "checkout", "-q", "main")
    index = (repo / ".git" / "index").read_bytes()

    result = merge(repo, "other", status=1)
    assert "file" in result.stdout + result.stderr
    assert git(repo, "rev-parse", "HEAD") == ours
    assert (repo / ".git" / "index").read_bytes() == index
    assert (repo / "clean").read_bytes() == b"original\n"
    assert git(repo, "status", "--porcelain") == ""


def directory_conflict(repo):
    init(repo)
    write(repo, "base", "original\n")
    commit(repo)
    git(repo, "branch", "other")
    write(repo, "new", "file\n")
    ours = commit(repo)
    git(repo, "checkout", "-q", "other")
    (repo / "new").mkdir()
    write(repo, "new/child", "directory entry\n")
    commit(repo)
    git(repo, "checkout", "-q", "main")

    merge(repo, "other", status=1)
    assert git(repo, "rev-parse", "HEAD") == ours
    assert (repo / "new").read_bytes() == b"file\n"
    assert git(repo, "status", "--porcelain") == ""


def checkout(repo):
    init(repo)
    write(repo, "original", "before\n")
    first = commit(repo)
    git(repo, "checkout", "-qb", "nested/topic")
    write(repo, "original", "after\n")
    (repo / "sub").mkdir()
    write(repo, "sub/added", "tracked\n")
    last = commit(repo)
    git(repo, "checkout", "-q", "main")

    def switch(branch, status=0):
        cmd = [str(MINIGIT), "checkout", str(repo), branch]
        result = subprocess.run(cmd, capture_output=True)
        assert result.returncode == status, result.stderr

    (repo / "sub").mkdir()
    write(repo, "sub/added", "untracked\n")
    index = repo / ".git/index"
    before = index.read_bytes()
    switch("nested/topic", 1)
    assert git(repo, "rev-parse", "HEAD") == first
    assert index.read_bytes() == before
    assert (repo / "original").read_bytes() == b"before\n"
    assert (repo / "sub/added").read_bytes() == b"untracked\n"
    (repo / "sub/added").unlink()
    switch("nested/topic")
    assert git(repo, "rev-parse", "HEAD") == last
    assert (repo / "sub/added").read_bytes() == b"tracked\n"
    write(repo, "original", "dirty\n")
    switch("main", 1)
    assert (repo / "original").read_bytes() == b"dirty\n"
    write(repo, "original", "after\n")
    switch("main")
    assert not (repo / "sub/added").exists()
    merge(repo, "nested/topic")
    assert git(repo, "rev-parse", "HEAD") == last
    assert git(repo, "status", "--porcelain") == ""


with tempfile.TemporaryDirectory() as directory:
    root = pathlib.Path(directory)
    checkout(root / "checkout")
    disjoint(root / "disjoint")
    rename_and_edit(root / "rename-edit")
    modified_rename(root / "modified-rename")
    modified_rename(root / "ambiguous-rename", ambiguous=True)
    independent_bases(root / "independent-bases")
    detect_conflicts(root / "overlap", False)
    detect_conflicts(root / "rename-rename", True)
    directory_conflict(root / "directory-conflict")

print("PASS three-way merge interoperability")
