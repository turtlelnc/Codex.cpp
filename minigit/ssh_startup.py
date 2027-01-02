"""Confirm that MiniGit starts OpenSSH, then handles an interrupted handshake."""
from pathlib import Path
import socket
import subprocess
import sys
import tempfile

with tempfile.TemporaryDirectory() as root, socket.socket() as listener:
    listener.bind(("127.0.0.1", 0))
    listener.listen(1)
    listener.settimeout(10)
    url = f"ssh://127.0.0.1:{listener.getsockname()[1]}/fixture.git"
    dest = Path(root) / "clone"
    with subprocess.Popen([sys.argv[1], "clone", url, dest], stderr=subprocess.PIPE) as child:
        try:
            conn, _ = listener.accept()
            with conn:
                conn.settimeout(5)
                with conn.makefile("rb") as stream:
                    assert stream.readline(256).startswith(b"SSH-2.0-OpenSSH")
            _, error = child.communicate(timeout=10)
            assert child.returncode == 1 and b"SSH" in error, error
            assert not dest.exists()
        finally:
            if child.poll() is None:
                child.kill()
print("PASS OpenSSH client identification and interrupted handshake")
