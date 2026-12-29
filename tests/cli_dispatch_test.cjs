// Exercise multiple command groups in one session without contacting a provider.
const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'codex-cli-'));
try {
  const root = path.join(temp, 'project');
  fs.mkdirSync(root);
  const commands = [
    '/help', '/plan on', '/goal regression', '/goal', '/plan off',
    '/settings', '/history', '/quit', '/goal should-not-run',
  ];
  const result = spawnSync(path.resolve(process.argv[2]), [
    '--root', root, '--ui', 'plain', '--provider', 'custom',
    '--base-url', 'http://127.0.0.1:1', '--model', 'fixture', '--no-api-key',
  ], {
    cwd: temp, input: commands.join('\n') + '\n', encoding: 'utf8', timeout: 15000,
    env: { ...process.env, CODEX_CPP_HOME: path.join(temp, 'home') },
  });
  if (result.error) throw result.error;
  assert.equal(result.status, 0, result.stderr);
  assert.match(result.stdout, /\/help  show available commands/);
  assert.match(result.stdout, /Plan mode enabled[\s\S]*Current goal: regression[\s\S]*Plan mode disabled/);
  assert.match(result.stdout, /Settings require TUI mode/);
  assert.match(result.stdout, /7: \/history/);
  assert.doesNotMatch(result.stdout, /should-not-run/);
  console.log('PASS plain CLI help, command state, history and quit');
} finally {
  fs.rmSync(temp, { recursive: true, force: true });
}
