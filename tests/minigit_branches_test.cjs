const assert = require('node:assert/strict');
const { execFileSync, spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const app = path.resolve(process.argv[2]);
const git = process.argv[3] || 'git';
const scratch = fs.mkdtempSync(path.join(os.tmpdir(), 'codex-minigit-branches-'));

function command(root, ...args) {
  return execFileSync(git, ['-C', root, '-c', 'commit.gpgsign=false', ...args], { encoding: 'utf8' });
}

function branches(root, minigit) {
  return spawnSync(app, ['--native-agent-git', root], {
    encoding: 'utf8',
    input: JSON.stringify({
      tool: 'git_read',
      arguments: { operation: 'branches', reference: '', limit: 20 },
      minigit_branches: minigit,
    }) + '\n',
  });
}

function lines(result) {
  assert.equal(result.status, 0, result.stderr);
  return result.stdout.trim().split(/\r?\n/).sort();
}

try {
  for (const format of ['sha1', 'sha256']) {
    const root = fs.mkdtempSync(path.join(scratch, format));
    command(root, 'init', '--quiet', '--initial-branch=main', `--object-format=${format}`);
    assert.deepEqual(lines(branches(root, true)), ['']);
    command(root, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
      'commit', '--quiet', '--allow-empty', '-m', 'First');
    command(root, 'branch', 'topic/packed');
    command(root, 'pack-refs', '--all');
    command(root, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
      'commit', '--quiet', '--allow-empty', '-m', 'Second');
    command(root, 'branch', 'topic/loose');
    const expected = command(root, 'for-each-ref', '--format=%(refname:lstrip=2) %(objectname)', 'refs/heads')
      .trim().split(/\r?\n/).sort();
    assert.deepEqual(lines(branches(root, true)), expected);
    if (format === 'sha1') assert.deepEqual(lines(branches(root, false)), expected);
    const outside = path.join(scratch, 'external-' + format);
    fs.mkdirSync(outside);
    fs.writeFileSync(path.join(outside, '.git'), 'gitdir: ' + path.join(root, '.git') + '\n');
    assert.notEqual(branches(outside, true).status, 0);
    fs.rmSync(path.join(outside, '.git'));
    fs.mkdirSync(path.join(outside, '.git'));
    fs.writeFileSync(path.join(outside, '.git', 'commondir'), path.join(root, '.git') + '\n');
    assert.notEqual(branches(outside, true).status, 0);
  }
  console.log('PASS MiniGit branch worker matches Git for packed, loose, and overridden refs');
} finally {
  fs.rmSync(scratch, { recursive: true, force: true });
}
