#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."

mode="${1:-fixture}"
scratch="$(mktemp -d "${TMPDIR:-/tmp}/codex-remote-checks.XXXXXX")"
fixture_pid=
incompatible_pid=
tls_pid=
cleanup() {
    for pid in "$fixture_pid" "$incompatible_pid" "$tls_pid"; do
        if [[ -n "$pid" ]]; then
            kill "$pid" 2>/dev/null || true
            wait "$pid" 2>/dev/null || true
        fi
    done
    rm -rf -- "$scratch"
}
trap cleanup EXIT

swiftc -DDEBUG App/Remote/TeamAPI.swift Tests/ProtocolChecks.swift -o "$scratch/protocol"
if [[ "$mode" == hosted ]]; then
    "$scratch/protocol" hosted "${2:?path to a fresh hosted fixture connection.json}"
    exit
fi

python3 Tests/fixture_server.py > "$scratch/fixture.log" 2>&1 &
fixture_pid=$!
python3 Tests/fixture_server.py --port 18763 --protocol 9 > "$scratch/incompatible.log" 2>&1 &
incompatible_pid=$!
openssl req -x509 -newkey rsa:2048 -nodes -days 1 -subj /CN=localhost \
    -addext 'subjectAltName=IP:127.0.0.1' -keyout "$scratch/tls.key" -out "$scratch/tls.cert" 2>/dev/null
python3 Tests/fixture_server.py --port 18765 --cert "$scratch/tls.cert" --key "$scratch/tls.key" > "$scratch/tls.log" 2>&1 &
tls_pid=$!
for ((attempt=0; attempt<50; attempt++)); do
    if rg -q '^ready$' "$scratch/fixture.log" && rg -q '^ready$' "$scratch/incompatible.log" && rg -q '^ready$' "$scratch/tls.log"; then break; fi
    if ! kill -0 "$fixture_pid" "$incompatible_pid" "$tls_pid" 2>/dev/null; then
        cat "$scratch/fixture.log" "$scratch/incompatible.log"
        exit 1
    fi
    sleep .1
done

"$scratch/protocol" fixture
"$scratch/protocol" tls
if rg -q 'login attempted' "$scratch/incompatible.log" "$scratch/tls.log"; then
    echo "Credentials were sent to a rejected server" >&2
    exit 1
fi
swiftc -DDEBUG App/Remote/TeamAPI.swift App/Remote/TeamStorage.swift \
    App/Remote/RemoteAgentModel.swift Tests/ModelChecks.swift -o "$scratch/model"
"$scratch/model" "$scratch"
[[ "$(rg -c '^accepted beta ' "$scratch/fixture.log")" == 1 ]]
echo 'PASS fixture observed one accepted beta submission'
