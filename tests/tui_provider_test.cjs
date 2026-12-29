// Exercise the real Linux TUI through a pseudo-terminal and a loopback model.
const assert = require('node:assert/strict');
const {spawn, spawnSync} = require('node:child_process');
const fs = require('node:fs');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');

const binary = path.resolve(process.argv[2]);
const temp = fs.mkdtempSync(path.join(os.tmpdir(), 'tui-provider-'));
const project = path.join(temp, 'project');
const home = path.join(temp, 'home');
const registry = path.join(home, 'web-providers.json');
const fakeKey = 'test-key-never-print-this';
const canceledKey = 'discard-test-key-never-print-this';
const quote = value => "'" + value.replaceAll("'", "'\\''") + "'";
const requests = [];
const env = {...process.env, TERM: 'xterm-256color', COLUMNS: '120', LINES: '40',
  CODEX_CPP_HOME: home, CODEX_CPP_PORTABLE_DIR: '', CODEX_CPP_PORTABLE_PROJECT: '',
  CODEX_CPP_BASE_URL: '', CODEX_CPP_MODEL: '', NO_PROXY: '127.0.0.1', no_proxy: '127.0.0.1'};
const fixture = http.createServer((req, res) => {
  let raw = '';
  req.on('data', chunk => raw += chunk);
  req.on('end', () => {
    requests.push({auth: req.headers.authorization, body: JSON.parse(raw)});
    res.writeHead(200, {'Content-Type': 'application/json'});
    res.end(JSON.stringify({id: 'fixture', output: [{type: 'message', role: 'assistant',
      content: [{type: 'output_text', text: 'Loopback fixture reply'}]}]}));
  });
});
let child, output, diagnostics, stage = 'startup';

async function wait(predicate) {
  for (let i = 0; i < 400; i++) {
    if (await predicate()) return;
    if (child?.exitCode != null) break;
    await new Promise(resolve => setTimeout(resolve, 25));
  }
  throw Error('TUI state timeout at ' + stage);
}
async function send(keys, title) {
  const mark = output.length;
  child.stdin.write(keys);
  if (title) {
    stage = title;
    await wait(() => output.slice(mark).includes(title));
  }
}
async function start() {
  output = '';
  diagnostics = '';
  const command = [binary, '--root', project, '--ui', 'tui', '--no-tools'].map(quote).join(' ');
  child = spawn('script', ['-q', '-e', '-c', command, '/dev/null'], {detached: true, env});
  child.stdout.on('data', chunk => output += chunk);
  child.stderr.on('data', chunk => diagnostics += chunk);
  stage = 'TUI startup';
  await wait(() => output.includes('Codex'));
}
async function menu() {
  await send('/', '/provider');
  await send('provider\r', 'Providers and account');
}
function assertNoSecret(value) {
  assert(!value.includes(fakeKey) && !value.includes(canceledKey), 'secret appeared in terminal output, process arguments or history');
}
async function close() {
  await send('/', '/provider');
  await send('quit\r');
  await new Promise(resolve => child.once('close', resolve));
  assert.equal(child.exitCode, 0);
  assertNoSecret(output);
  assertNoSecret(diagnostics);
}

async function run() {
  fs.mkdirSync(project);
  await new Promise(resolve => fixture.listen(0, '127.0.0.1', resolve));
  const base = 'http://127.0.0.1:' + fixture.address().port;
  await start();
  await menu();
  assert(output.includes('Codex (active)'));
  await send('2', 'Provider name');
  await send('Loopback fixture\r', 'Provider API base URL');
  await send('\x7f'.repeat(40) + base + '\r', 'Provider API');
  await send('1', 'Model IDs');
  await send('fixture-model\r', 'API key (blank for no key)');
  await send(fakeKey, '*'.repeat(fakeKey.length));
  assertNoSecret(output);
  const processes = spawnSync('ps', ['-eo', 'args='], {encoding: 'utf8'});
  assert.equal(processes.status, 0);
  assertNoSecret(processes.stdout);
  await send('\r', 'Provider saved');
  await send('1', 'Provider set to custom (fixture-model)');
  const saved = JSON.parse(fs.readFileSync(registry, 'utf8'));
  assert.equal(saved.active, saved.providers[0].id);
  assert.equal(saved.providers[0].key === fakeKey, true, 'stored fixture key should match');
  assert.equal(fs.statSync(registry).mode & 0o077, 0);
  await menu();
  assert(output.includes('Loopback fixture (active)'));
  await send('3', 'Provider name');
  await send('Discarded fixture\r', 'Provider API base URL');
  await send('\x7f'.repeat(40) + base + '\r', 'Provider API');
  await send('1', 'Model IDs');
  await send('discarded-model\r', 'API key (blank for no key)');
  await send(canceledKey, '*'.repeat(canceledKey.length));
  await send('\x1b');
  // Render the slash command only once the secret form has closed.
  await new Promise(resolve => setTimeout(resolve, 150));
  await menu();
  await send('\x1b');
  await new Promise(resolve => setTimeout(resolve, 150));
  assert(JSON.stringify(JSON.parse(fs.readFileSync(registry, 'utf8'))) === JSON.stringify(saved),
    'cancelled addition changed the saved providers');
  await send('First provider task\r', 'Loopback fixture reply');
  await close();

  await start();
  await menu();
  assert(output.includes('Loopback fixture (active)'));
  await send('2', 'Use provider');
  await send('2', 'Enter model ID');
  await send('2', 'Model ID');
  await send('invalid model\r', 'Invalid model name');
  await send('After restart task\r', 'Loopback fixture reply');
  // Explicit commands still work and can restore the live saved profile.
  await send('/provider deepseek\r', 'Provider set to deepseek');
  await send('/provider custom\r', 'Provider set to custom (fixture-model)');
  await send('After explicit switch task\r', 'Loopback fixture reply');
  await close();

  assert.equal(requests.length, 3);
  for (const request of requests) {
    assert(request.auth === 'Bearer ' + fakeKey, 'loopback request did not use the saved fixture credential');
    assert.equal(request.body.model, 'fixture-model');
  }
  assert(JSON.stringify(requests[2].body).includes('After restart task'), 'switch should keep conversation history');

  const plain = spawnSync(binary, ['--root', project, '--ui', 'plain', '--no-tools'], {
    input: '/provider\n/provider deepseek\n/provider custom\n/quit\n', encoding: 'utf8', env,
  });
  assert.equal(plain.status, 0);
  assert(plain.stdout.includes('codex-cpp --ui tui and enter /provider'));
  assert(plain.stdout.includes('Provider set to deepseek'));
  assert(plain.stdout.includes('Provider set to custom (fixture-model)'));
  assertNoSecret(plain.stdout + plain.stderr);

  const oneShot = spawn(binary, ['--root', project, '--provider', 'custom', '--base-url', base,
    '--api', 'responses', '--model', 'cli-model', '--no-api-key', '--no-tools', 'Explicit startup task'], {env});
  let oneShotOutput = '';
  for (const stream of [oneShot.stdout, oneShot.stderr]) stream.on('data', chunk => oneShotOutput += chunk);
  assert.equal(await new Promise(resolve => oneShot.once('close', resolve)), 0);
  assert(oneShotOutput.includes('Loopback fixture reply'));
  assert.equal(requests.length, 4);
  assert(requests[3].auth === undefined, 'explicit no-key startup sent credentials');
  assert.equal(requests[3].body.model, 'cli-model');
  assertNoSecret(oneShotOutput);

  const audit = directory => {
    for (const entry of fs.readdirSync(directory, {withFileTypes: true})) {
      const file = path.join(directory, entry.name);
      if (entry.isDirectory()) audit(file);
      else if (file !== registry && entry.isFile()) assertNoSecret(fs.readFileSync(file, 'utf8'));
    }
  };
  audit(temp);
  console.log('PASS real TUI provider add/select/list, masked input, cancellation, invalid model, restart, explicit switch and plain and one-shot CLI compatibility');
}

run().catch(error => {
  console.error(error);
  process.exitCode = 1;
}).finally(async () => {
  if (child?.exitCode === null) {
    process.kill(-child.pid, 'SIGTERM');
    await new Promise(resolve => child.once('close', resolve));
  }
  fixture.close();
  fs.rmSync(temp, {recursive: true, force: true});
});
