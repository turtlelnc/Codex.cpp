#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."
device="${1:?pass the iPad USB UDID}"
destination="${2:-Logs/ipad-acceptance.txt}"
scratch="$(mktemp -d "${TMPDIR:-/tmp}/codex-ipad-log.XXXXXX")"
trap 'rm -rf -- "$scratch"' EXIT
mkdir -p Logs "$(dirname "$destination")"
ios-deploy --no-wifi --id "$device" --timeout 8 \
    --bundle_id local.codex.iosprototype \
    --download=/Documents/last-run.txt --to "$scratch" > Logs/ipad-log-transfer.txt 2>&1
for candidate in "$scratch/Documents/last-run.txt" "$scratch/last-run.txt"; do
    if [[ -s "$candidate" ]]; then
        mv "$candidate" "$destination"
        python3 Scripts/check-transcript.py "$destination"
        exit
    fi
done
echo 'No transcript pulled. See Logs/ipad-log-transfer.txt.' >&2
exit 1
