const assert = require('node:assert/strict');
const { spawn } = require('node:child_process');
const fs = require('node:fs');
const http = require('node:http');
const os = require('node:os');
const path = require('node:path');

const binary = path.resolve(process.argv[2]);
const workspace = fs.mkdtempSync(path.join(os.tmpdir(), 'codex-provider-history-'));
const userText = (turn) => `Fixture prompt number ${turn}`;
const answer = (turn) => `FIXTURE_ANSWER_${turn}_END`;
const rounds = 110;
let completed = 0;
let failure;

const provider = http.createServer(async (req, res) => {
  try {
    const turn = completed + 1;
    let raw = '';
    for await (const chunk of req) raw += chunk;
    const body = JSON.parse(raw);
    assert.equal(req.method, 'POST');
    assert.equal(req.url, '/v1/chat/completions');
    assert.equal(body.model, 'strict-history');
    assert.equal(body.tools, undefined);
    assert.equal(body.tool_choice, undefined);
    if (turn === 1) {
      const instructions = body.messages.find(({ role }) => role === 'system')?.content;
      assert.match(instructions, /Prefer Git's SHA-256 object format/);
      assert.match(instructions, /current embedded Git tools require SHA-1/);
    }
    const conversation = body.messages.filter(({ role }) => role !== 'system' && role !== 'developer');
    assert.deepEqual(
      conversation.map(({ role, content }) => {
        if (role === 'user' && content.startsWith('# Available skills\n')) {
          const end = '</environment_context>\n\n';
          assert(content.includes(end));
          content = content.slice(content.indexOf(end) + end.length);
        }
        return { role, content };
      }),
      Array.from({ length: turn }, (_, i) => [
        { role: 'user', content: userText(i + 1) },
        ...(i + 1 === turn ? [] : [{ role: 'assistant', content: answer(i + 1) }]),
      ]).flat(),
    );
    completed = turn;
    res.setHeader('Content-Type', 'application/json');
    res.end(JSON.stringify({
      choices: [{ message: { role: 'assistant', content: answer(turn) }, finish_reason: 'stop' }],
    }));
  } catch (err) {
    failure ??= err;
    res.writeHead(400, { 'Content-Type': 'application/json' });
    res.end(JSON.stringify({ error: { code: 'invalid_request_error', message: 'Fixture rejected request' } }));
  }
});

async function run() {
  await new Promise((resolve, reject) => {
    provider.once('error', reject);
    provider.listen(0, '127.0.0.1', resolve);
  });
  const child = spawn(binary, [
    '--root', workspace, '--provider', 'custom', '--api', 'chat',
    '--base-url', `http://127.0.0.1:${provider.address().port}/v1`,
    '--model', 'strict-history', '--context-window', '131072',
    '--no-api-key', '--no-tools', '-i', '--ui', 'plain',
  ], {
    cwd: workspace,
    env: {
      ...process.env,
      CODEX_CPP_HOME: path.join(workspace, 'home'),
      CODEX_CPP_PORTABLE_DIR: '',
      CODEX_CPP_PORTABLE_PROJECT: '',
      NO_PROXY: '127.0.0.1',
      no_proxy: '127.0.0.1',
    },
  });
  let output = '';
  child.stdout.on('data', (chunk) => { output += chunk; });
  child.stderr.on('data', (chunk) => { output += chunk; });
  const exited = new Promise((resolve) => child.once('close', resolve));
  child.on('error', (err) => { failure ??= err; });

  async function expect(text) {
    const deadline = Date.now() + 10000;
    while (!output.includes(text)) {
      if (failure) throw failure;
      if (child.exitCode !== null || Date.now() > deadline)
        throw new Error(`Expected ${text}; process output: ${output.slice(-2000)}`);
      await new Promise((resolve) => setTimeout(resolve, 10));
    }
  }
  try {
    await expect('codex>');
    for (let turn = 1; turn <= rounds; ++turn) {
      child.stdin.write(userText(turn) + '\n');
      await expect(answer(turn));
    }
    child.stdin.end('/quit\n');
    const watchdog = setTimeout(() => child.kill('SIGKILL'), 3000);
    try {
      assert.equal(await exited, 0);
    } finally {
      clearTimeout(watchdog);
    }
    assert.equal(completed, rounds);
    console.log(`PASS ${rounds} strict Chat Completions rounds with complete ordered history`);
  } finally {
    if (child.exitCode === null && child.signalCode === null) child.kill('SIGKILL');
    await exited;
  }
}

run().catch((err) => {
  console.error(err);
  process.exitCode = 1;
}).finally(() => {
  provider.close();
  fs.rmSync(workspace, { recursive: true, force: true });
});
