"""Assert the acceptance evidence in a fresh transcript exported by the App."""

import json
import re
import sys
from pathlib import Path


def check(condition, reason):
    if not condition:
        raise SystemExit(reason)


lines = Path(sys.argv[1]).read_text().splitlines()
check(lines[-1] == "RESULT: PASS", "suite did not pass")
check("expected -1, got -1, reads=0" in lines, "default deny missing")
check("expected 5, got 4, reads=1" in lines, "seeded mismatch missing")
check(lines.count("expected 5, got 5, reads=1") == 3, "successful grants missing")

hashes = {}
metrics = {}
for line in lines:
    artifact = re.fullmatch(r"(\w+) plugin_status\.wasm sha256=([0-9a-f]{64})", line)
    if artifact:
        hashes[artifact[1]] = artifact[2]
    stage, _, body = line.partition(" ")
    if body.startswith("{"):
        metrics[stage] = json.loads(body)

for build in ("initial", "bug", "restored", "recovery"):
    for stage in ("clang", "lld"):
        result = metrics[f"{build}.{stage}"]
        check(result["status"] in {"ok", "exit"} and result["exit_code"] == 0
              and result["entered"] and result["instructions"] > 0
              and result["peak_rss_bytes"] > 0, f"{build} {stage} evidence missing")
check(hashes["initial"] == hashes["restored"] == hashes["recovery"] != hashes["bug"],
      "artifact hashes do not verify")

queued = metrics["compiler_queue_cancel"]
check(queued["status"] == "cancel" and not queued["entered"]
      and queued["load_ms"] == queued["instructions"] == 0, "queued cancellation evidence missing")
check("PASS queued compiler cancelled before module load" in lines, "queue assertion missing")
for stage in ("clang_cancel", "spin_cancel"):
    result = metrics[stage]
    check(result["status"] == "cancel" and result["entered"] and result["instructions"] > 0,
          f"{stage} did not cancel in the interpreter")
print("Transcript verified")
