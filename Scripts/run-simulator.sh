#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")/.."

device="${1:?pass an iPad simulator UUID from xcrun simctl list devices available}"
build="${2:-${TMPDIR:-/tmp}/codex-ios-simulator}"
bundle=local.codex.iosprototype
mkdir -p Logs
xcrun simctl bootstatus "$device" -b > Logs/simulator-boot.log 2>&1
xcodebuild -project CodexPrototype.xcodeproj -scheme CodexPrototype \
    -destination "platform=iOS Simulator,id=$device" -derivedDataPath "$build" \
    -jobs 3 build > Logs/simulator-build.log 2>&1

app="$build/Build/Products/Debug-iphonesimulator/CodexPrototype.app"
xcrun simctl terminate "$device" "$bundle" >/dev/null 2>&1 || true
xcrun simctl install "$device" "$app"
data="$(xcrun simctl get_app_container "$device" "$bundle" data)"
last="$data/Documents/last-run.txt"
previous="$(head -1 "$last" 2>/dev/null || true)"
xcrun simctl launch "$device" "$bundle" --run-acceptance | tee Logs/simulator-launch.log

for ((attempt=0; attempt<90; attempt++)); do
    if [[ -s "$last" && "$(head -1 "$last")" != "$previous" ]]; then
        cp "$last" Logs/simulator-acceptance.txt
        cat Logs/simulator-acceptance.txt
        python3 Scripts/check-transcript.py Logs/simulator-acceptance.txt
        exit
    fi
    sleep 1
done
echo "Timed out waiting for a fresh App transcript" >&2
exit 1
