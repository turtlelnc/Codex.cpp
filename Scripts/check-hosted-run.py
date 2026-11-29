"""Verify a fresh three-operation run using only isolated fixture state."""

import json
import sys
from collections import Counter
from pathlib import Path


def require(condition, detail):
    if not condition:
        raise SystemExit(detail)


root = Path(sys.argv[1])
project = sys.argv[2]
data = json.loads((root / "server.json").read_text())
jobs = [row for row in data["jobs"] if row["project"] == project and row["op"] == "send"]
status = [row["status"] for row in jobs]
print("project", project, "effective submissions", len(jobs), "states", status)
require(status == ["completed", "completed", "cancelled"], "Expected approve / deny / stop")
require(all(count == 1 for count in Counter(row["rid"] for row in jobs).values()), "duplicate request ID")
audit = data["projects"][project]["audit"]
decisions = [row["details"]["allow"] for row in audit if row["op"] == "approve"]
require(decisions == [True, False], "expected one approval and one rejection")
require(sum(row["op"] == "stop" for row in audit) == 1, "expected one stop")
workspace = root / "workspaces" / project
require(any(path.read_text() == "Codex iOS integration fixture\n"
            for path in workspace.rglob("note.txt")), "approved write missing")
require(not any(workspace.rglob("deny.txt")), "denied operation wrote a file")
require(not any(workspace.rglob("stop.txt")), "stopped operation wrote a file")
print("PASS server audit, request IDs, final states, approved file, denied/stopped file absence")
