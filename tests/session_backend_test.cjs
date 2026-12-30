// Offline one-shot tasks exercise the same native turn replacement for all stores.
const {spawnSync}=require('node:child_process');
const assert=require('node:assert/strict');
const fs=require('node:fs'),path=require('node:path'),os=require('node:os');
const root=fs.mkdtempSync(path.join(os.tmpdir(),'store-'));
const [binary,plugin]=process.argv.slice(2).map(p=>path.resolve(p));
function run(backend,...args){
  const p=spawnSync(binary,['--plugin',plugin,'--root',root,'--provider','custom','--no-api-key',
    '--base-url','http://127.0.0.1:9','--model','demo','--session-backend',backend,'--json',...args],
    {encoding:'utf8',timeout:10000,env:{...process.env,CODEX_CPP_HOME:path.join(root,'profile')}});
  assert.equal(p.status,0,p.stderr);
  return p.stdout;
}
try {
  const task=['--','host_managed_demo'];
  assert.match(run('memory',...task),/Managed reply/);
  assert(!fs.existsSync(path.join(root,'.codex_cpp','sessions')));
  const start=run('sqlite',...task);
  const id=JSON.parse(start.split('\n').find(l=>l.includes('session.started'))).session_id;
  assert.equal(run('sqlite','--list-sessions').trim(),id);
  assert.match(run('sqlite','--resume',id,...task),/session.resumed/);
  assert.equal(run('jsonl','--list-sessions').trim(),'');
  console.log('PASS memory isolation and SQLite cross-process resume');
} finally {fs.rmSync(root,{recursive:true,force:true});}
