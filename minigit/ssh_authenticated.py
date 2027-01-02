"""Loopback public-key transport test using system OpenSSH and real Git services."""
import asyncio
from contextlib import ExitStack
import os
from pathlib import Path
import subprocess
import sys
import tempfile

import asyncssh


class Server(asyncssh.SSHServer):
    def __init__(self, key):
        self.key = key

    def public_key_auth_supported(self):
        return True

    def validate_public_key(self, username, key):
        return username == "fixture" and key == self.key


async def main(root, cleanup):
    binary = Path(sys.argv[1]).resolve()
    remote = root / "repo.git"
    seed = root / "seed"
    work = root / "work"
    env = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1",
               GIT_AUTHOR_NAME="Fixture", GIT_AUTHOR_EMAIL="test@example.invalid",
               GIT_COMMITTER_NAME="Fixture", GIT_COMMITTER_EMAIL="test@example.invalid")
    env.pop("SSH_AUTH_SOCK", None)

    def git(repo, *args):
        return subprocess.check_output(["git", "-C", repo, *args], env=env).strip()

    async def mini(*args, fail=False):
        proc = await asyncio.create_subprocess_exec(binary, *args, env=env)
        try:
            code = await asyncio.wait_for(proc.wait(), 40)
            assert code == int(fail), (args, code)
        finally:
            if proc.returncode is None:
                proc.kill()
                await proc.wait()

    async def relay(source, sink):
        while data := await source.read(65536):
            sink.write(data)
            await sink.drain()
        sink.write_eof()

    async def serve(session):
        # No shell or user-selected paths. Only the temporary bare repo is served.
        commands = {"git-upload-pack /repo.git": "upload-pack",
                    "git-receive-pack /repo.git": "receive-pack"}
        if session.command not in commands:
            session.exit(1)
            return
        child = await asyncio.create_subprocess_exec(
            "git", commands[session.command], remote, env=env,
            stdin=asyncio.subprocess.PIPE, stdout=asyncio.subprocess.PIPE)
        incoming = asyncio.create_task(relay(session.stdin, child.stdin))
        try:
            await relay(child.stdout, session.stdout)
            session.exit(await child.wait())
        finally:
            incoming.cancel()
            await asyncio.gather(incoming, return_exceptions=True)
            if child.returncode is None:
                child.kill()
                await child.wait()

    seed.mkdir()
    git(seed, "init", "-q", "-b", "main")
    (seed / "data").write_bytes(os.urandom(256 * 1024))
    git(seed, "add", "data")
    git(seed, "commit", "-qm", "first")
    git(seed, "clone", "-q", "--bare", ".", remote)
    host = asyncssh.generate_private_key("ssh-ed25519")
    client = asyncssh.generate_private_key("ssh-ed25519")
    async with await asyncssh.create_server(
        lambda: Server(client.convert_to_public()), "127.0.0.1", 0,
        server_host_keys=[host], process_factory=serve, encoding=None
    ) as listener:
        port = listener.get_port()
        url = f"ssh://fixture@127.0.0.1:{port}/repo.git"
        if os.name == "nt":
            # The Windows transport uses the system client's default key paths.
            # Only create new files on an ephemeral GitHub-hosted runner.
            if os.getenv("RUNNER_ENVIRONMENT") != "github-hosted":
                raise RuntimeError("Windows test requires a disposable GitHub runner")
            keys = Path.home() / ".ssh"
            keys.mkdir(exist_ok=True)
        else:
            keys = root
            wrapper = root / "ssh"
            wrapper.write_text('#!/bin/sh\nexec /usr/bin/ssh -i "$KEYS/id_ed25519" '
                               '-oUserKnownHostsFile="$KEYS/known_hosts" "$@"\n')
            wrapper.chmod(0o700)
            env.update(KEYS=str(keys), PATH=str(root) + os.pathsep + env["PATH"])
        known = "known_hosts2" if (keys / "known_hosts").exists() else "known_hosts"
        for name, data in [("id_ed25519", client.export_private_key()),
                           (known, f"[127.0.0.1]:{port} ".encode() + host.export_public_key())]:
            path = keys / name
            with path.open("xb") as stream:
                cleanup.callback(path.unlink)
                path.chmod(0o600)
                stream.write(data)
        await mini("clone", url.replace("fixture@", "other@"), work, fail=True)
        assert not work.exists()
        await mini("clone", url, work)
        assert (work / "data").read_bytes() == (seed / "data").read_bytes()
        (work / "data").write_bytes(os.urandom(512 * 1024))
        await mini("add", work, "data")
        await mini("commit", work, "second")
        await mini("push", work, url, "main")
        await mini("fetch", seed, url, "main")
        assert git(seed, "rev-parse", "FETCH_HEAD") == git(work, "rev-parse", "HEAD")
        git(remote, "fsck", "--strict")
        print("PASS authenticated SSH clone, push, fetch and fsck")


with tempfile.TemporaryDirectory() as temp, ExitStack() as cleanup:
    asyncio.run(main(Path(temp), cleanup))
