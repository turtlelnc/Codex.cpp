"""Exercise MiniGit's SSH protocol using a local OpenSSH stand-in and real Git services."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

binary = Path(sys.argv[1]).resolve()
fixture_env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
                   GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="fixture@example.invalid",
                   GIT_COMMITTER_NAME="Fixture", GIT_COMMITTER_EMAIL="fixture@example.invalid")


def git(repo, *args):
    return subprocess.check_output(["git", "-C", repo, *args], env=fixture_env).strip()


with tempfile.TemporaryDirectory() as temporary:
    root = Path(temporary)
    tools = root / "tools"
    tools.mkdir()
    ssh = tools / "ssh"
    services = {name: shutil.which(name) for name in ("git-upload-pack", "git-receive-pack")}
    assert all(services.values())
    ssh.write_text(f"#!{sys.executable}\n" + f"""
import os
from pathlib import Path
import sys
args = sys.argv[1:]
assert '-oStrictHostKeyChecking=yes' in args, args
assert '-oBatchMode=yes' in args, args
assert args[-5:-2] == ['2222', '--', 'fixture@localhost'], args
service, path = args[-2:]
assert path == '/fixture.git', args
Path(os.environ['SSH_PID_FILE']).write_text(str(os.getpid()))
binary = {services!r}[service]
os.execv(binary, [binary, os.environ['FIXTURE_REPO']])
""")
    ssh.chmod(0o755)
    pid_file = root / "ssh-pid"
    remote = root / "fixture.git"
    environment = dict(fixture_env, PATH=str(tools), FIXTURE_REPO=str(remote), SSH_PID_FILE=str(pid_file))

    def mini(*args, fails=False):
        result = subprocess.run([binary, *args], env=environment, capture_output=True, timeout=30)
        assert (result.returncode != 0) == fails, (args, result.stderr)

    seed = root / "seed"
    seed.mkdir()
    git(seed, "init", "-q", "-b", "main")
    (seed / "data").write_bytes(b"Git over SSH\x00\n")
    git(seed, "add", "data")
    git(seed, "commit", "-qm", "seed")
    git(seed, "clone", "--bare", "-q", ".", remote)
    url = "ssh://fixture@localhost:2222/fixture.git"
    dest = root / "dest"
    for invalid in (url + ";echo", url + "/../other", url.replace("fixture@", "--fixture@"),
                    url.replace(":2222", ":0"), url + "?path"):
        mini("clone", invalid, dest, fails=True)
        assert not dest.exists() and not pid_file.exists()
    mini("clone", url, dest)
    assert (dest / "data").read_bytes() == (seed / "data").read_bytes()
    assert git(dest, "remote", "get-url", "origin").decode() == url
    (dest / "data").write_bytes(b"Next version\x00\n")
    mini("add", dest, "data")
    mini("commit", dest, "publish")
    mini("push", dest, url, "main")
    assert git(remote, "rev-parse", "main") == git(dest, "rev-parse", "main")
    shallow = root / "shallow"
    mini("clone", url, shallow, "--depth", "1")
    assert git(shallow, "rev-list", "--count", "HEAD") == b"1"
    mini("fetch", shallow, url, "--unshallow")
    assert git(shallow, "rev-list", "--count", "HEAD") == b"2"
    mini("push", dest, url, "main")  # up to date, no body sent
    pid = int(pid_file.read_text())
    try:
        os.kill(pid, 0)
    except ProcessLookupError:
        pass
    else:
        raise AssertionError("SSH subprocess survived an advertisement-only session")
    print("Git SSH clone/push interoperability passed")
