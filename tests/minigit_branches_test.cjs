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

function branches(root) {
  return spawnSync(app, ['--native-agent-git', root], {
    encoding: 'utf8',
    input: JSON.stringify({
      tool: 'git_read',
      arguments: { operation: 'branches', reference: '', limit: 20 },
    }) + '\n',
  });
}

function read(root, operation, limit = 20) {
  const result = spawnSync(app, ['--native-agent-git', root], {
    encoding: 'utf8',
    input: JSON.stringify({ tool: 'git_read',
      arguments: { operation, reference: '', limit } }) + '\n',
  });
  assert.equal(result.status, 0, result.stderr);
  return JSON.parse(result.stdout);
}

function lines(result) {
  assert.equal(result.status, 0, result.stderr);
  return result.stdout.trim().split(/\r?\n/).sort();
}

try {
  for (const format of ['sha1', 'sha256']) {
    const root = fs.mkdtempSync(path.join(scratch, format));
    command(root, 'init', '--quiet', '--initial-branch=main', `--object-format=${format}`);
    assert.deepEqual(lines(branches(root)), ['']);
    command(root, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
      'commit', '--quiet', '--allow-empty', '-m', 'First');
    command(root, 'branch', 'topic/packed');
    command(root, 'pack-refs', '--all');
    command(root, '-c', 'user.name=Fixture', '-c', 'user.email=fixture@example.invalid',
      'commit', '--quiet', '--allow-empty', '-m', 'Second');
    command(root, 'branch', 'topic/loose');
    const expected = command(root, 'for-each-ref', '--format=%(refname:lstrip=2) %(objectname)', 'refs/heads')
      .trim().split(/\r?\n/).sort();
    assert.deepEqual(lines(branches(root)), expected);
    if (process.platform !== 'win32') {
      command(root, 'repack', '-ad');
      const head = command(root, 'rev-parse', 'HEAD').trim();
      assert.deepEqual(read(root, 'log', 1), {head, commits: [{id: head, summary: 'Second'}]});
      fs.mkdirSync(path.join(root, '.codex_cpp'));
      fs.writeFileSync(path.join(root, '.codex_cpp', 'secret'), 'hidden');
      fs.writeFileSync(path.join(root, 'note'), 'staged\n');
      command(root, 'add', 'note');
      fs.writeFileSync(path.join(root, 'note'), 'final\n');
      fs.writeFileSync(path.join(root, 'other'), 'untracked');
      assert.deepEqual(read(root, 'status'), {head, truncated: false,
        entries: [{path: 'note', flags: 257}, {path: 'other', flags: 128}]});
      const patch = read(root, 'diff');
      assert.equal(patch.backend, 'minigit');
      assert.equal(patch.diff, command(root, 'diff', 'HEAD'));
      const alias = path.join(scratch, 'alias-' + format);
      fs.linkSync(path.join(root, 'note'), alias);
      for (const operation of ['status', 'diff'])
        assert.throws(() => read(root, operation), /Linked worktree file denied|Hardlinked Git path denied/);
      fs.unlinkSync(alias);
      assert.throws(() => read(root, 'log', 101), /limit must be/);
    }
    const outside = path.join(scratch, 'external-' + format);
    fs.mkdirSync(outside);
    fs.writeFileSync(path.join(outside, '.git'), 'gitdir: ' + path.join(root, '.git') + '\n');
    assert.notEqual(branches(outside).status, 0);
    fs.rmSync(path.join(outside, '.git'));
    fs.mkdirSync(path.join(outside, '.git'));
    fs.writeFileSync(path.join(outside, '.git', 'commondir'), path.join(root, '.git') + '\n');
    assert.notEqual(branches(outside).status, 0);
  }
  if (process.platform !== 'win32') {
    const source = fs.mkdtempSync(path.join(scratch, 'source-'));
    const repo = fs.mkdtempSync(path.join(scratch, 'bare-'));
    const work = fs.mkdtempSync(path.join(scratch, 'work-'));
    const worker = (...args) => execFileSync(app, ['--native-git-command', repo, work, ...args],
      {encoding: 'utf8', env: {...process.env, PATH: ''}});
    command(source, 'init', '--quiet', '--initial-branch=main', '--object-format=sha1');
    const commit = message => command(source, '-c', 'user.name=Fixture',
      '-c', 'user.email=fixture@example.invalid', 'commit', '--quiet', '-m', message);
    fs.writeFileSync(path.join(source, 'public'), 'shared');
    command(source, 'add', 'public');
    commit('published');
    const published = command(source, 'rev-parse', 'HEAD').trim();
    command(source, 'checkout', '-qb', 'private');
    fs.writeFileSync(path.join(source, 'private'), 'private');
    command(source, 'add', 'private');
    commit('private');
    const secret = command(source, 'rev-parse', 'HEAD:private').trim();
    command(source, 'repack', '-ad');
    worker('init', '--bare', '--initial-branch=shared', repo);
    worker('fetch', path.join(source, '.git'), 'main:refs/heads/shared');
    assert.equal(command(repo, 'rev-parse', 'FETCH_HEAD').trim(), published);
    assert.equal(command(repo, 'show', 'HEAD:public'), 'shared');
    assert.equal(spawnSync(git, ['-C', repo, 'cat-file', '-e', secret]).status, 1);
    command(repo, 'fsck', '--strict', '--no-dangling');
  }
  console.log('PASS MiniGit worker reads, repository boundaries and local transfer isolation');
} finally {
  fs.rmSync(scratch, { recursive: true, force: true });
}
