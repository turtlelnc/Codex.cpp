#!/bin/sh
# Optional Linux integration test. Run as an ordinary user with sshd installed.
set -eu
test "$(id -u)" != 0 || { echo 'Run this test as a non-root user' >&2; exit 1; }
mini=$(realpath "$1")
root=$(mktemp -d "$HOME/minigit-ssh.XXXXXXXX")
cleanup() {
    if [ -n "${pid:-}" ]; then
        kill "$pid" 2>/dev/null || true
        wait "$pid" || true
    fi
    rm -rf "$root"
}
trap cleanup EXIT
export GIT_CONFIG_GLOBAL=/dev/null GIT_CONFIG_NOSYSTEM=1
export GIT_AUTHOR_NAME=Fixture GIT_AUTHOR_EMAIL=test@example.invalid
export GIT_COMMITTER_NAME=Fixture GIT_COMMITTER_EMAIL=test@example.invalid
unset SSH_AUTH_SOCK
port=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')
for key in host client; do
    ssh-keygen -q -t ed25519 -N '' -f "$root/$key"
done
cat >"$root/config" <<CONFIG
ListenAddress 127.0.0.1
Port $port
HostKey $root/host
PidFile $root/pid
AuthorizedKeysFile $root/client.pub
AuthenticationMethods publickey
PasswordAuthentication no
KbdInteractiveAuthentication no
DisableForwarding yes
PermitTTY no
CONFIG
/usr/sbin/sshd -D -e -f "$root/config" &
pid=$!
tries=0
while [ ! -s "$root/pid" ]; do
    kill -0 "$pid"
    tries=$((tries + 1))
    [ "$tries" -lt 100 ] || exit 1
    sleep 0.05
done
git init -q -b main "$root/seed"
echo first >"$root/seed/file"
git -C "$root/seed" add file
git -C "$root/seed" commit -qm first
git clone -q --bare "$root/seed" "$root/repo.git"
# Isolate the test key and trust store without touching ~/.ssh.
cat >"$root/ssh" <<'WRAPPER'
#!/bin/sh
exec /usr/bin/ssh -i "$SSH_TEST/client" -oIdentitiesOnly=yes \
    -oUserKnownHostsFile="$SSH_TEST/known" -oGlobalKnownHostsFile=/dev/null "$@"
WRAPPER
chmod 700 "$root/ssh"
export SSH_TEST="$root" PATH="$root:$PATH"
url="ssh://$(id -un)@127.0.0.1:$port$root/repo.git"
touch "$root/known"
if "$mini" clone "$url" "$root/unknown"; then
    echo 'Accepted an unknown host key' >&2
    exit 1
fi
printf '[127.0.0.1]:%s %s\n' "$port" "$(cat "$root/host.pub")" >"$root/known"
"$mini" clone "$url" "$root/work"
echo second >"$root/work/file"
"$mini" add "$root/work" file
"$mini" commit "$root/work" second
"$mini" push "$root/work" "$url" main
"$mini" fetch "$root/seed" "$url" main
test "$(git -C "$root/seed" rev-parse FETCH_HEAD)" = "$(git -C "$root/work" rev-parse HEAD)"
git -C "$root/repo.git" fsck --strict
echo 'PASS OpenSSH host verification, public key authentication, clone, push and fetch'
