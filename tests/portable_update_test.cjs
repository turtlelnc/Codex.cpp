const fs = require("node:fs"),
  path = require("node:path"),
  os = require("node:os"),
  assert = require("node:assert/strict"),
  crypto = require("node:crypto"),
  { spawn, spawnSync } = require("node:child_process");
const source = path.resolve(process.argv[2]),
  root = fs.mkdtempSync(path.join(os.tmpdir(), "codex-update-test-")),
  profile = path.join(root, "data"),
  exe = path.join(root, "codex-test" + (process.platform === "win32" ? ".exe" : "")),
  candidate = path.join(root, "candidate" + (process.platform === "win32" ? ".exe" : "")),
  env = {
    ...process.env,
    CODEX_CPP_HOME: path.join(root, "unused"),
    CODEX_CPP_PORTABLE_DIR: "",
    CODEX_CPP_PORTABLE_PROJECT: "",
  };
fs.copyFileSync(source, exe);
fs.chmodSync(exe, 0o700);
fs.copyFileSync(source, candidate);
if (process.platform === "darwin") {
  const p = spawnSync(
    "/usr/bin/codesign",
    ["--force", "--sign", "-", "--identifier", "dev.codex.portable-update-test", candidate],
    { encoding: "utf8" },
  );
  assert.equal(p.status, 0, p.stderr);
} else fs.appendFileSync(candidate, "\nportable-update-fixture\n");
let active;
const hash = (file) => crypto.createHash("sha256").update(fs.readFileSync(file)).digest("hex"),
  oldHash = hash(exe),
  newHash = hash(candidate);
assert.notEqual(oldHash, newHash);
// macOS /var is an OS-managed alias; exercise canonical profile roots on POSIX.
const profileOption = process.platform === "win32" ? profile : path.join(root, "alias", "data");
if (process.platform !== "win32") fs.symlinkSync(root, path.join(root, "alias"), "dir");
function run(args, code = 0) {
  const p = spawnSync(exe, ["--portable-dir", profileOption, ...args], {
    env,
    cwd: root,
    encoding: "utf8",
    timeout: 30000,
  });
  assert.ifError(p.error);
  assert.equal(p.status, code, p.stderr + "\n" + p.stdout);
  return p;
}
async function wait(fn) {
  for (let i = 0; i < 1000; i++) {
    if (await fn()) return;
    await new Promise((r) => setTimeout(r, 25));
  }
  throw Error("update test timeout");
}
async function install(action, expected, expectedError) {
  // Successive negative cases must each observe their own helper's receipt.
  const receipt = path.join(profile, "updates", "result.json");
  fs.rmSync(receipt, { force: true });
  run(["update", action, "--yes"]);
  await wait(() => {
    if (!fs.existsSync(receipt)) return false;
    const result = JSON.parse(fs.readFileSync(receipt, "utf8"));
    assert.equal(result.status, expected, action + ": " + JSON.stringify(result));
    if (expectedError) assert.match(result.error, expectedError);
    return true;
  });
}
(async () => {
  try {
    assert.equal(JSON.parse(run(["update", "status"]).stdout).status, "idle");
    fs.mkdirSync(path.join(profile, "user"), { recursive: true });
    const secret = path.join(profile, "user", "auth.json");
    fs.writeFileSync(secret, "retained-account-fixture");
    run(["update", "stage", candidate, "--sha256", "0".repeat(64)], 2);
    assert.equal(hash(exe), oldHash);
    assert(!fs.existsSync(path.join(profile, "updates", "pending.json")));
    const wrong = path.join(root, "wrong-cpu.bin"),
      bytes = fs.readFileSync(candidate);
    if (process.platform === "win32") {
      const pe = bytes.readUInt32LE(0x3c);
      bytes.writeUInt16LE(0, pe + 4);
    } else if (process.platform === "darwin") bytes.writeUInt32LE(0, 4);
    else bytes.writeUInt16LE(0, 18);
    fs.writeFileSync(wrong, bytes);
    run(["update", "stage", wrong, "--sha256", hash(wrong)], 2);
    assert.equal(hash(exe), oldHash);
    const staged = JSON.parse(run(["update", "stage", candidate, "--sha256", newHash]).stdout);
    assert.equal(staged.status, "ready");
    assert.equal(hash(exe), oldHash);
    run(["update", "install"], 2);
    assert.equal(hash(exe), oldHash);
    active = spawn(
      exe,
      [
        "--portable-dir",
        profile,
        "--portable-project",
        "fixture",
        "-i",
        "--ui",
        "plain",
        "--provider",
        "custom",
        "--base-url",
        "http://127.0.0.1:9",
        "--no-api-key",
        "--model",
        "fixture",
      ],
      { cwd: root, env, stdio: ["pipe", "pipe", "pipe"] },
    );
    let logs = "";
    active.stdout.on("data", (b) => (logs += b));
    active.stderr.on("data", (b) => (logs += b));
    await wait(() => {
      if (active.exitCode !== null) throw Error(logs);
      return logs.includes("codex>");
    });
    run(["update", "install", "--yes"], 2);
    assert.equal(hash(exe), oldHash);
    active.stdin.write("/quit\n");
    await new Promise((r) => active.once("exit", r));
    active = null;
    if (process.platform === "win32") {
      // Hold a read-only handle through the first replacement attempt, like
      // an indexer scanning the image. Let the helper finish without relaunch.
      const holder = spawn("powershell.exe", ["-NoProfile", "-NonInteractive", "-Command", `
        $ErrorActionPreference = 'Stop'
        $handle = [IO.File]::OpenRead($env:TEST_IMAGE)
        try {
          Write-Output 'locked'
          for ($i=0; $i -lt 600; $i++) {
            if ([IO.File]::Exists($env:TEST_RECOVERY)) { Start-Sleep -Milliseconds 400; exit 0 }
            Start-Sleep -Milliseconds 50
          }
          exit 1
        } finally { $handle.Dispose() }
      `], { env: { ...env, TEST_IMAGE: exe, TEST_RECOVERY: path.join(profile, "updates", "recovery.json") } });
      let output = "";
      holder.stdout.on("data", (data) => (output += data));
      holder.stderr.on("data", (data) => (output += data));
      try {
        await wait(() => {
          if (holder.exitCode !== null) throw Error(output);
          return output.includes("locked");
        });
        await install("install", "installed");
        await wait(() => holder.exitCode !== null);
        assert.equal(holder.exitCode, 0, output);
      } finally {
        if (holder.exitCode === null) holder.kill();
      }
    } else await install("install", "installed");
    assert.equal(hash(exe), newHash);
    assert.equal(fs.readFileSync(secret, "utf8"), "retained-account-fixture");
    const receipt = JSON.parse(fs.readFileSync(path.join(profile, "updates", "installed.json")));
    assert.equal(hash(path.join(root, receipt.backup)), oldHash);
    await install("rollback", "rolled_back");
    assert.equal(hash(exe), oldHash);
    assert.equal(fs.readFileSync(secret, "utf8"), "retained-account-fixture");
    const installedMeta = path.join(profile, "updates", "installed.json");
    fs.rmSync(installedMeta);
    fs.mkdirSync(installedMeta);
    run(["update", "stage", candidate, "--sha256", newHash]);
    if (process.platform === "win32") {
      await install("install", "failed", /metadata failed; previous executable restored/);
    } else run(["update", "install", "--yes"], 2);
    assert.equal(hash(exe), oldHash, "metadata failure must restore previous executable");
    assert.equal(fs.readFileSync(secret, "utf8"), "retained-account-fixture");
    fs.rmSync(installedMeta, { recursive: true });
    run(["update", "stage", candidate, "--sha256", newHash]);
    const payload = path.join(profile, "updates", "payload-" + newHash + ".bin");
    fs.chmodSync(payload, 0o600);
    fs.appendFileSync(payload, "tampered");
    if (process.platform === "win32") {
      await install("install", "failed", /Staged update changed/);
    } else run(["update", "install", "--yes"], 2);
    assert.equal(hash(exe), oldHash);
    assert.equal(fs.readFileSync(secret, "utf8"), "retained-account-fixture");
    console.log(
      "PASS actual executable stage/install/rollback, current-image Windows helper lifecycle, independent SHA/CPU checks, explicit consent, active-task refusal, backup retention, portable credential preservation and staged tamper rejection",
    );
  } finally {
    if (active) {
      active.kill();
      await new Promise((r) => active.once("exit", r));
    }
    await new Promise((r) => setTimeout(r, 300));
    fs.rmSync(root, { recursive: true, force: true, maxRetries: 30, retryDelay: 100 });
  }
})().catch((e) => {
  console.error(e);
  process.exitCode = 1;
});
