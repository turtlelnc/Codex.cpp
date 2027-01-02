// Two API dialects and three agents, with no external model or credentials.
const {spawn} = require('node:child_process');
const assert = require('node:assert/strict');
const fs = require('node:fs'), os = require('node:os'), path = require('node:path');
const http = require('node:http');
const root = fs.mkdtempSync(path.join(os.tmpdir(), 'agent-group-'));
fs.writeFileSync(path.join(root,'AGENTS.md'),'WORKSPACE_FIXTURE_RULE');
const calls = [];
let active=0,peak=0,retries=0,hold=false,largeAnswers=false;
const delegate = (id, agent) => ({
  type: 'function_call', name: 'subagent', call_id: id,
  arguments: JSON.stringify({agent, task:'task for '+agent})
});
const provider = http.createServer(async (req,res) => {
  let data='';
  for await(const chunk of req) data+=chunk;
  const body=JSON.parse(data);
  calls.push({body,url:req.url,key:req.headers.authorization});
  res.setHeader('Content-Type','application/json');
  if(body.model==='left' && body.input[0].content.includes('checkpoint-limit')){
    res.end(JSON.stringify({output:[{type:'message',role:'assistant',
      content:[{type:'output_text',text:largeAnswers?'x'.repeat(64000):'small'}]}]}));
    return;
  }
  if(body.model==='left' && body.input[0].content.includes('oversize-test')){
    res.end(JSON.stringify({output:[{type:'message',role:'assistant',
      content:[{type:'output_text',text:'x'.repeat(64001)}]}]}));
    return;
  }
  if(body.model==='left' && body.input[0].content.includes('retry-test') && retries++===0){
    res.writeHead(400); res.end('{}'); return;
  }
  if (body.model==='left'||body.model==='right') {
    while(hold) await new Promise(r=>setTimeout(r,15));
    peak=Math.max(peak,++active);
    await new Promise(r=>setTimeout(r,body.model==='left'?160:90));
    --active;
  }
  if(body.tools?.some(t=>t.name==='read_file') && ['left','right'].includes(body.model)
     && body.input.at(-1).role==='user'){
    res.end(JSON.stringify({output:[{type:'function_call',name:'read_file',
      call_id:'read-'+body.model,arguments:JSON.stringify({path:'fixture.txt'})}]}));
    return;
  }
  if(body.messages) {
    const call={name:'agent_proof',call_id:'nested',arguments:JSON.stringify({task:'verify'})};
    const message=body.messages.at(-1).role==='tool'
      ? {content:'reviewed worker'}
      : {reasoning_content:'preserve',content:null,tool_calls:[{type:'function',id:call.call_id,
          function:{name:call.name,arguments:call.arguments}}]};
    res.end(JSON.stringify({choices:[{message}]}));
  } else {
    if(body.model==='lead' && body.input.at(-1).role==='user'
       && body.input.at(-1).content.includes('duplicate-call-fixture')){
      res.end(JSON.stringify({output:[delegate('duplicate','left'),delegate('duplicate','right')]}));
      return;
    }
    const output=body.model==='lead' && body.input.at(-1).role==='user' && body.tools?.some(t=>t.name==='subagent')
      ? [delegate('call-'+calls.length,'reviewer')]
      : [{type:'message',role:'assistant',content:[{type:'output_text',text:body.model==='left'?'{"approved":true}':'done '+body.model}]}];
    if(body.model==='lead' && body.input.at(-1).role==='user' && body.tools?.some(t=>t.name==='subagent_batch')){
      output[0]={type:'function_call',name:'subagent_batch',call_id:'fan',arguments:JSON.stringify({
        tasks:['left','right'].map(agent=>({agent,task:'inspect'}))
      })};
    }
    res.end(JSON.stringify({output}));
  }
});
const listen = server => new Promise(resolve=>server.listen(0,'127.0.0.1',()=>resolve(server.address().port)));
let service,browser;
async function wait(fn) {
  for(let i=0;i<300;++i){
    if(await fn())return;
    await new Promise(r=>setTimeout(r,50));
  }
  throw Error('Timed out waiting for WebUI');
}
(async()=>{
  const base='http://127.0.0.1:'+await listen(provider);
  const probe=http.createServer();
  const port=await listen(probe);
  await new Promise(r=>probe.close(r));
  const origin='http://127.0.0.1:'+port;
  service=spawn(path.resolve(process.argv[2]),['web','--port',String(port),'--root',root],{
    env:{...process.env,CODEX_CPP_HOME:path.join(root,'profile'),NO_PROXY:'127.0.0.1',no_proxy:'127.0.0.1'}
  });
  let headers;
  await wait(async()=>{
    const response=await fetch(origin+'/api/me').catch(()=>null);
    if(!response)return false;
    headers={'Content-Type':'application/json',Origin:origin,'X-Codex-Protocol':'1',
      Cookie:response.headers.get('set-cookie').split(';')[0],'X-CSRF-Token':(await response.json()).csrf};
    return true;
  });
  async function rpc(op,params={},expected=200) {
    const response=await fetch(origin+'/api/rpc',{method:'POST',headers,body:JSON.stringify({op,...params})});
    const data=await response.json();
    assert.equal(response.status,expected,JSON.stringify(data));
    return data.result;
  }
  const initial=await rpc('preferences');
  assert.equal(initial.subagents,true);
  const first=await rpc('provider_save',{name:'first',base_url:base+'/v1',models:['lead'],api:'responses',key:'primary'});
  const second=await rpc('provider_save',{name:'second',base_url:base+'/v1',models:['review'],api:'chat',key:'secondary'});
  await rpc('provider_use',{id:first.id});
  const group={root:'lead',prompt:'shared rules',tools:['read_file'],agents:[
    {id:'lead',model:'lead',provider:first.id,tools:['*'],children:['reviewer']},
    {id:'reviewer',model:'review',provider:second.id,prompt:'check work',tools:['read_file'],children:['worker']},
    {id:'worker',tool:'proof',provider:'current',model:'worker',tools:[],children:[]}
  ]};
  group.agents[2].children=['lead'];
  await rpc('preferences_save',{agent_group:group},400);
  assert.deepEqual(await rpc('preferences'),initial);
  group.agents[2].children=[];
  await rpc('preferences_save',{agent_group:group});
  async function send(text){
    await rpc('send',{text,request_id:text.replace(/[^a-z]/g,'-')});
    await wait(async()=>{
      const snap=await rpc('snapshot');
      if(snap.busy)return false;
      assert.equal(snap.error,'');
      return true;
    });
  }
  for(const turn of ['first','second']){
    const start=calls.length;
    await send(turn);
    const batch=calls.slice(start);
    assert.deepEqual(batch.map(c=>c.body.model),['lead','review','worker','review','lead']);
    assert.deepEqual(batch.map(c=>c.key),['Bearer primary','Bearer secondary','Bearer primary','Bearer secondary','Bearer primary']);
    assert.deepEqual(batch[0].body.tools.map(t=>t.name),['read_file','subagent']);
    assert.equal(batch[0].url,'/v1/responses');
    assert.equal(batch[1].url,'/v1/chat/completions');
    assert.deepEqual(batch[1].body.tools.map(t=>t.function.name),['read_file','agent_proof']);
    assert.match(batch[1].body.messages[1].content,/WORKSPACE_FIXTURE_RULE/);
    assert.doesNotMatch(JSON.stringify(batch[2].body.input),/WORKSPACE_FIXTURE_RULE/);
    assert.match(batch[1].body.messages[0].content,/shared rules[\s\S]*check work/);
    assert.equal(batch[2].body.tools,undefined);
    assert.equal(batch[2].body.tool_choice,undefined);
    assert.equal(batch[2].body.input.length,1);
    const history=batch[3].body.messages;
    assert.equal(history.at(-2).reasoning_content,'preserve');
    assert.equal(history.at(-2).tool_calls[0].id,history.at(-1).tool_call_id);
    const input=batch[4].body.input;
    assert.equal(input.at(-1).call_id,input.at(-2).call_id);
    assert.match(input.at(-1).output,/reviewed worker/);
    assert.equal(input.filter(i=>i.type==='function_call_output').length,turn==='first'?1:2);
  }
  const fan={root:'lead',agents:[{id:'lead',provider:first.id,model:'lead',children:['left','right'],tools:[]},
    ...['left','right'].map(id=>({id,model:id,tools:[],children:[]}))]};
  await rpc('preferences_save',{agent_group:fan});
  await send('fanout');
  assert.equal(peak,2);
  const outputs=JSON.parse(calls.at(-1).body.input.at(-1).output);
  assert.deepEqual(outputs.map(o=>o.agent),['left','right']);
  const events=(await rpc('snapshot')).events.filter(e=>e.type==='task.state'&&e.payload.status==='completed');
  assert(events.some(e=>e.payload.agent==='left'&&e.payload.requests===1));
  const unavailable=structuredClone(fan);
  unavailable.agents.find(n=>n.id==='right').provider='missing-provider';
  await rpc('preferences_save',{agent_group:unavailable});
  const missingStart=calls.length;
  await send('partial fanout');
  assert.deepEqual(calls.slice(missingStart).map(c=>c.body.model),['lead','left','lead']);
  const partial=JSON.parse(calls.at(-1).body.input.at(-1).output);
  assert.deepEqual(partial.map(r=>r.exit_code),[0,2]);
  assert.match(partial[1].output,/Unknown SubAgent provider/);
  const taskEvents=(await rpc('snapshot')).events.filter(e=>e.type==='task.state');
  const unavailableTask=taskEvents.find(e=>e.payload.agent==='right'&&e.payload.status==='queued');
  assert(taskEvents.some(e=>e.payload.id===unavailableTask.payload.id&&e.payload.status==='failed'));
  await rpc('preferences_save',{agent_group:fan});
  const malformedStart=calls.length;
  await rpc('send',{text:'duplicate-call-fixture',request_id:'duplicate-call-fixture'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  const malformed=await rpc('snapshot');
  assert.match(malformed.error,/duplicate tool call ID/);
  assert.deepEqual(calls.slice(malformedStart).map(c=>c.body.model),['lead']);
  assert.deepEqual(malformed.events.filter(e=>e.type==='turn.completed').map(e=>e.payload.status),['error']);
  hold=true;
  const controlStart=calls.length;
  await rpc('send',{text:'controls',request_id:'controls'});
  let snapshot, running;
  await wait(async()=>{
    snapshot=await rpc('snapshot');
    running=snapshot.events.filter(e=>e.type==='task.state'&&e.payload.controllable).map(e=>e.payload);
    return running.length===2 && calls.slice(controlStart).filter(c=>['left','right'].includes(c.body.model)).length===2;
  });
  const control=(agent,action,session=snapshot.session_id,status=200)=>rpc('task_control',{
    action,task_id:running.find(t=>t.agent===agent).id,expected_session:session
  },status);
  await control('left','cancel','wrong',400);
  await control('left','pause');
  await control('right','cancel');
  await control('right','resume',snapshot.session_id,400);
  await wait(async()=> (await rpc('snapshot')).events.some(e=>e.type==='task.state'&&e.payload.status==='cancelled'));
  assert.equal((await rpc('snapshot')).busy,true);
  hold=false;
  await control('left','resume');
  await wait(async()=> !(await rpc('snapshot')).busy);
  const reports=JSON.parse(calls.at(-1).body.input.at(-1).output);
  assert.deepEqual(reports.map(r=>r.exit_code),[0,125]);
  await control('left','retry',snapshot.session_id,400);
  hold=true;
  const retryStart=calls.length;
  await rpc('send',{text:'retry once',request_id:'retry-once'});
  await wait(async()=>{
    snapshot=await rpc('snapshot');
    running=snapshot.events.filter(e=>e.type==='task.state'&&e.payload.controllable).map(e=>e.payload);
    return running.length===2 && calls.slice(retryStart).filter(c=>['left','right'].includes(c.body.model)).length===2;
  });
  await control('left','retry');
  await control('left','pause');
  await control('left','resume');
  await control('left','retry',snapshot.session_id,400);
  await wait(async()=>calls.slice(retryStart).filter(c=>c.body.model==='left').length===2);
  hold=false;
  await wait(async()=>!(await rpc('snapshot')).busy);
  assert.equal(calls.slice(retryStart).filter(c=>c.body.model==='left').length,2);
  fs.writeFileSync(path.join(root,'fixture.txt'),'READ_ONLY_FIXTURE');
  for(const n of fan.agents.slice(1)) n.tools=['read_file'];
  await rpc('preferences_save',{agent_group:fan});
  peak=0;
  const readStart=calls.length;
  await send('readbatch');
  assert.equal(peak,2);
  const reads=calls.slice(readStart).filter(c=>c.body.input.at(-1).type==='function_call_output' && c.body.model!=='lead');
  assert.equal(reads.length,2);
  for(const {body} of reads){
    assert.equal(body.input.at(-1).call_id,'read-'+body.model);
    assert.match(body.input.at(-1).output,/READ_ONLY_FIXTURE/);
  }
  fan.schedule='serial';
  fan.workflows={series:[{id:'pair',type:'parallel',tasks:['left','right'].map(agent=>({agent,prompt:'inspect'}))}]};
  await rpc('preferences_save',{agent_group:fan});
  peak=0;
  await send('/workflow run series sample');
  assert.equal(peak,1);
  for(const n of fan.agents.slice(1)) n.tools=[];
  fan.schedule='auto';
  fan.workflows={interrupt:[{id:'review',type:'agent',agent:'left',retry:2,fallback:'right'}]};
  await rpc('preferences_save',{agent_group:fan});
  hold=true;
  const cancelStart=calls.length;
  await rpc('send',{text:'/workflow run interrupt sample',request_id:'cancel-workflow'});
  await wait(async()=>{
    snapshot=await rpc('snapshot');
    running=snapshot.events.filter(e=>e.type==='task.state'&&e.payload.controllable).map(e=>e.payload);
    return running.length===1 && calls.length>cancelStart;
  });
  await control('left','cancel');
  await wait(async()=>!(await rpc('snapshot')).busy);
  hold=false;
  const stopped=(await rpc('snapshot')).events;
  assert.equal((await rpc('snapshot')).error,'Task stopped');
  assert.deepEqual(calls.slice(cancelStart).map(c=>c.body.model),['left']);
  assert.deepEqual(stopped.filter(e=>e.type==='task.state' && e.payload.agent==='review')
    .map(e=>e.payload.status),['running','cancelled']);
  assert.deepEqual(stopped.filter(e=>e.type==='turn.completed').map(e=>e.payload.status),['interrupted']);
  await send('/workflow resume interrupt');
  assert.deepEqual(calls.slice(cancelStart).map(c=>c.body.model),['left','left']);
  // A parallel workflow needs every result. Unlike an ordinary batch, a
  // cancelled branch must stop its peers and leave queued requests unsent.
  for(const earlierFailure of [true,false]){
    const firstPrompt=earlierFailure?'oversize-test':'hold-peer';
    fan.workflows={interrupt:[{id:'pair',type:'parallel',tasks:[
      {agent:'left',prompt:firstPrompt},{agent:'right',prompt:'cancel-me'},
      {agent:'left',prompt:'queued'}
    ]}]};
    await rpc('preferences_save',{agent_group:fan});
    hold=true;
    const start=calls.length;
    await rpc('send',{text:'/workflow run interrupt parallel',request_id:'cancel-parallel-'+earlierFailure});
    await wait(async()=>{
      snapshot=await rpc('snapshot');
      const states=snapshot.events.filter(e=>e.type==='task.state').map(e=>e.payload);
      running=states.filter(t=>t.controllable);
      return running.length===2 && calls.length>=start+2 &&
        (!earlierFailure || states.some(t=>t.agent==='left'&&t.status==='failed'));
    });
    if(!earlierFailure) await control('left','pause');
    await control('right','cancel');
    await wait(async()=> (await rpc('snapshot')).events.some(e=>e.type==='task.state' &&
      e.payload.agent==='right' && e.payload.status==='cancelled'));
    // No provider reply should be needed for the other in-flight request.
    await wait(async()=>!(await rpc('snapshot')).busy);
    hold=false;
    const events=(await rpc('snapshot')).events;
    assert.equal(calls.length-start,2,'queued work started after cancellation');
    const tasks=events.filter(e=>e.type==='task.state').map(e=>e.payload);
    const queued=tasks.filter(t=>t.status==='queued');
    assert.equal(queued.length,3);
    assert.deepEqual(queued.map(t=>tasks.filter(e=>e.id===t.id).at(-1).status),
      [earlierFailure?'failed':'cancelled','cancelled','cancelled']);
    assert.equal(tasks.findLast(t=>t.agent==='pair').status,'cancelled');
    assert.deepEqual(events.filter(e=>e.type==='turn.completed').map(e=>e.payload.status),['interrupted']);
  }
  await rpc('send',{text:'/workflow resume interrupt',request_id:'resume-parallel'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  assert.equal((await rpc('snapshot')).error,'');
  fan.workflows={overflow:[{id:'answer',type:'agent',agent:'left',
    prompt:'oversize-test',retry:1,fallback:'right'}]};
  await rpc('preferences_save',{agent_group:fan});
  const overflowStart=calls.length;
  await send('/workflow run overflow sample');
  assert.deepEqual(calls.slice(overflowStart).map(c=>c.body.model),['left','left','right']);
  const terminal=(await rpc('snapshot')).events.filter(e=>e.type==='task.state' &&
    ['left','right'].includes(e.payload.agent) && ['failed','completed'].includes(e.payload.status));
  assert.deepEqual(terminal.slice(-3).map(e=>[e.payload.agent,e.payload.status]),
    [['left','failed'],['left','failed'],['right','completed']]);
  // Repeating an identical request cannot make it fit the remaining budget.
  // The alternate agent has a smaller prompt and can still finish the step.
  const limited=structuredClone(fan);
  limited.input_budget='1500';
  limited.agents.find(n=>n.id==='left').prompt='large prompt '.repeat(900);
  limited.workflows={limited:[{id:'answer',type:'agent',agent:'left',retry:3,fallback:'right'}]};
  await rpc('preferences_save',{agent_group:limited});
  const limitedStart=calls.length;
  await send('/workflow run limited sample');
  assert.deepEqual(calls.slice(limitedStart).map(c=>c.body.model),['right']);
  const budgetEvents=(await rpc('snapshot')).events.filter(e=>e.type==='task.state' &&
    e.payload.agent==='left' && e.payload.status==='failed' && e.payload.requests===0 &&
    e.payload.preview.includes('budget exhausted'));
  assert.equal(budgetEvents.length,1);
  const flow=[
    {id:'check',type:'agent',agent:'left',prompt:'retry-test',retry:1},
    {id:'ok',type:'condition',from:'check',key:'approved',equals:true},
    {id:'skip',type:'agent',agent:'left',if:{from:'ok',equals:false}},
    {id:'pause',type:'checkpoint',pause:true},
    {id:'report',type:'agent',agent:'right',inputs:['check'],if:{from:'ok',equals:true}},
    {id:'final',type:'join',inputs:['check','report']}
  ];
  fan.workflows={audit:[{id:'cycle',type:'subworkflow',name:'audit'}]};
  await rpc('preferences_save',{agent_group:fan},400);
  fan.workflows.audit=flow;
  await rpc('preferences_save',{agent_group:fan});
  const begin=calls.length;
  await send('/workflow run audit sample');
  assert.equal(retries,2);
  assert.equal(calls.length,begin+2);
  await rpc('preferences_save',{agent_group:{...fan,prompt:'changed instructions'}});
  await rpc('send',{text:'/workflow resume audit',request_id:'changed'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  assert.match((await rpc('snapshot')).error,/No safe checkpoint/);
  assert.equal(calls.length,begin+2);
  await rpc('preferences_save',{agent_group:fan});
  // A second record makes the checkpoint ambiguous. Never replay the old ready prefix.
  const sessions=path.join(root,'.codex_cpp','sessions');
  const audit=fs.readdirSync(sessions).find(file=>file.includes('.flow-') &&
    file.endsWith('.json') && JSON.parse(fs.readFileSync(path.join(sessions,file),'utf8')).state==='ready');
  assert(audit,'paused workflow checkpoint missing');
  const checkpoint=path.join(sessions,audit);
  const original=fs.readFileSync(checkpoint,'utf8');
  const extraState=JSON.stringify({...JSON.parse(original),state:'in_progress'});
  const missing=JSON.parse(original);
  delete missing.values.pause;
  const changed=JSON.parse(original);
  changed.task='different task';
  const stripped=JSON.parse(original);
  delete stripped.checksum;
  for(const [reason,invalid] of [
    ['extra',original+extraState+'\n'],['truncated',original.trimEnd()],
    ['missing-result',JSON.stringify(missing)+'\n'],['changed-task',JSON.stringify(changed)+'\n'],
    ['missing-checksum',JSON.stringify(stripped)+'\n']
  ]){
    fs.writeFileSync(checkpoint,invalid);
    await rpc('send',{text:'/workflow resume audit',request_id:'bad-checkpoint-'+reason});
    await wait(async()=>!(await rpc('snapshot')).busy);
    assert.match((await rpc('snapshot')).error,/corrupt workflow checkpoint/);
    assert.equal(calls.length,begin+2);
    assert.equal(fs.readFileSync(checkpoint,'utf8'),invalid);
  }
  // Older releases stored the same binding without the v2 prefix or checksum.
  const legacy=JSON.parse(original);
  assert.match(legacy.signature,/^v2:/);
  legacy.signature=legacy.signature.slice(3);
  delete legacy.checksum;
  fs.writeFileSync(checkpoint,JSON.stringify(legacy)+'\n');
  await send('/workflow resume audit');
  const upgraded=JSON.parse(fs.readFileSync(checkpoint,'utf8'));
  assert.equal(upgraded.state,'done');
  assert.match(upgraded.signature,/^v2:/);
  assert(upgraded.checksum);
  assert.equal(calls.length,begin+3);
  assert.equal(calls.at(-1).body.model,'right');
  assert.match(calls.at(-1).body.input[0].content,/approved/);
  // Eight individually valid answers overflow the aggregate JSON result limit.
  // A safe retry must retain the earlier cursor and all charged requests.
  fan.workflows={limit:[{id:'start',type:'checkpoint'},
    {id:'collect',type:'parallel',tasks:Array.from({length:8},()=>({agent:'left',prompt:'checkpoint-limit'}))}]};
  await rpc('preferences_save',{agent_group:fan});
  const beforeLimit=calls.length;
  largeAnswers=true;
  await rpc('send',{text:'/workflow run limit large-set',request_id:'checkpoint-limit'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  largeAnswers=false;
  const failedSave=await rpc('snapshot');
  assert.match(failedSave.error,/Workflow result budget exhausted/);
  assert.equal(calls.length-beforeLimit,8);
  const readCheckpoint=task=>fs.readdirSync(sessions).filter(file=>file.includes('.flow-')&&file.endsWith('.json'))
    .map(file=>JSON.parse(fs.readFileSync(path.join(sessions,file),'utf8'))).find(row=>row.task===task);
  const prior=readCheckpoint('large-set');
  assert.equal(prior.state,'ready');
  assert.deepEqual(prior.values,{start:true});
  assert.equal(prior.remaining,24);
  assert(prior.budget<1000000);
  assert.deepEqual(failedSave.events.filter(e=>e.type==='task.state'&&e.payload.agent==='collect')
    .map(e=>e.payload.status),['running','failed']);
  await send('/workflow resume limit');
  const completed=readCheckpoint('large-set');
  assert.equal(completed.state,'done');
  assert.equal(completed.remaining,16);
  assert(completed.budget<prior.budget);
  assert.deepEqual(completed.values.collect,Array(8).fill('small'));
  assert.equal(calls.length-beforeLimit,16);
  // A tool-enabled step must retain its in-progress marker on the same error.
  const unsafeLimit=structuredClone(fan);
  unsafeLimit.agents.find(agent=>agent.id==='left').tools=['read_file'];
  await rpc('preferences_save',{agent_group:unsafeLimit});
  largeAnswers=true;
  await rpc('send',{text:'/workflow run limit large-set',request_id:'unsafe-limit'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  largeAnswers=false;
  assert.match((await rpc('snapshot')).error,/Workflow result budget exhausted/);
  assert.equal(readCheckpoint('large-set').state,'in_progress');
  await rpc('send',{text:'/workflow resume limit',request_id:'unsafe-limit-resume'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  assert.match((await rpc('snapshot')).error,/No safe checkpoint/);
  assert.equal(calls.length-beforeLimit,24);
  // The WebUI stop action terminates the child before it can finish the step.
  // Every request already received by the provider must survive that exit.
  fan.workflows={halt:[{id:'pair',type:'parallel',tasks:['left','right'].map(agent=>({agent,prompt:'inspect'}))}]};
  await rpc('preferences_save',{agent_group:fan});
  const beforeStop=calls.length;
  hold=true;
  await rpc('send',{text:'/workflow run halt stop-test',request_id:'stop-pair'});
  await wait(async()=>calls.length>=beforeStop+2);
  await rpc('stop');
  await wait(async()=>!(await rpc('snapshot')).busy);
  hold=false;
  const halted=readCheckpoint('stop-test');
  assert.equal(halted.state,'ready');
  assert.deepEqual(halted.values,{});
  assert.equal(halted.remaining,30);
  assert(halted.budget<1000000);
  await send('/workflow resume halt');
  const resumed=readCheckpoint('stop-test');
  assert.equal(resumed.state,'done');
  assert.equal(resumed.remaining,28);
  assert.equal(1000000-resumed.budget,2*(1000000-halted.budget));
  assert.equal(calls.length-beforeStop,4);
  const extra=[
    {id:'seq',type:'sequence',steps:[{id:'a',type:'agent',agent:'left'}]},
    {id:'route',type:'switch',from:'seq',key:'approved',cases:{true:'accept'},default:'reject'},
    {id:'twice',type:'loop',count:2,steps:[{id:'b',type:'agent',agent:'right'}]}
  ];
  fan.workflows={extra,wrapped:[{id:'call',type:'subworkflow',name:'extra'}]};
  await rpc('preferences_save',{agent_group:fan});
  const from=calls.length;
  await send('/workflow run wrapped hello');
  assert.deepEqual(calls.slice(from).map(c=>c.body.model),['left','right','right']);
  const review=JSON.parse(fs.readFileSync(path.join(__dirname,'../examples/workflows/review.json'),'utf8'));
  const example=structuredClone(initial.agent_group);
  example.agents.find(n=>n.id==='helper').model='left';
  example.workflows={review};
  await rpc('preferences_save',{agent_group:example});
  const startExample=calls.length;
  await send('/workflow run review sample');
  await send('/workflow resume review');
  assert.equal(calls.length-startExample,3);
  assert((await rpc('snapshot')).events.some(e=>e.type==='task.state'&&e.payload.status==='skipped'));
  // Stop during a write approval. No automatic replay of an ambiguous mutation.
  const writer=structuredClone(fan);
  writer.agents[0].tools=['write_file'];
  writer.workflows={write:[{id:'save',type:'tool',tool:'write_file',
    arguments:{path:'should-not-exist.txt',content:'interrupted'}}]};
  await rpc('preferences_save',{agent_group:writer});
  await rpc('send',{text:'/workflow run write',request_id:'write-start'});
  await wait(async()=>!!(await rpc('snapshot')).pending?.call_id);
  await rpc('stop');
  await wait(async()=>!(await rpc('snapshot')).busy);
  await rpc('send',{text:'/workflow resume write',request_id:'write-resume'});
  await wait(async()=>!(await rpc('snapshot')).busy);
  assert.match((await rpc('snapshot')).error,/No safe checkpoint/);
  assert(!fs.existsSync(path.join(root,'should-not-exist.txt')));
  await rpc('preferences_save',{agent_group:group});
  if(process.argv.includes('--browser')){
    browser=await require('playwright').chromium.launch({executablePath:process.env.CHROMIUM_PATH || '/usr/bin/chromium'});
    const page=await browser.newPage();
    await page.goto(origin);
    await page.locator('#settings-button').click();
    await page.locator('#settings-agents').click();
    const panel=page.locator('#settings-panel-agents');
    await panel.getByRole('button',{name:'保存分组',exact:true}).waitFor();
    assert.equal(await panel.locator('details').count(),3);
    await panel.getByPlaceholder('工作流名称').fill('quick');
    await panel.getByText('新建工作流').click();
    await panel.getByText('添加节点').click();
    await panel.getByLabel('任务提示词').fill('inspect');
    await panel.getByRole('button',{name:'保存分组',exact:true}).click();
    await panel.getByText('已保存，下次任务生效。').waitFor();
    assert.equal((await rpc('preferences')).agent_group.workflows.quick[0].prompt,'inspect');
    await panel.getByText('填写运行命令').click();
    assert.equal(await page.locator('#prompt').inputValue(),'/workflow run quick ');
    await page.locator('#settings-button').click();
    await page.locator('#settings-agents').click();
    await panel.locator('input[type=checkbox]').first().uncheck();
    await panel.getByRole('button',{name:'保存分组',exact:true}).click();
    await panel.getByText('已保存，下次任务生效。').waitFor();
  }else await rpc('preferences_save',{subagents:false});
  assert.equal((await rpc('preferences')).subagents,false);
  await send('disabled');
  assert(!calls.at(-1).body.tools.some(t=>t.name==='subagent'));
  console.log('PASS agent isolation, concurrent reads, serialized execution, controls, typed workflows and safe resume');
})().catch(e=>{console.error(e);process.exitCode=1}).finally(async()=>{
  hold=false;
  if(browser)await browser.close();
  service?.kill();
  provider.close();
  fs.rmSync(root,{recursive:true,force:true});
});
