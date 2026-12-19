import assert from 'node:assert/strict';
import {startLocal,LocalBucket} from '../relay/local.mjs';
import { spawn } from 'node:child_process';
import { createInterface } from 'node:readline';
import { mkdtemp, readFile, writeFile, rm, mkdir } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import { fileURLToPath } from 'node:url';
import * as mobile from '../clients/mobile.mjs';
import { useTestStorage } from '../relay/test-support/storage.mjs';
import { once } from 'node:events';
import { createHash } from 'node:crypto';
import { openAsBlob, createReadStream } from 'node:fs';
import { open } from 'node:fs/promises';

const dir=await mkdtemp(join(tmpdir(),'perch-interop-'));
// Reserve an ephemeral port so the Windows device is bound to its actual origin.
const bootstrap=join(dir,'bootstrap.txt');
await writeFile(bootstrap,'0'.repeat(64));
let server=await startLocal(dir,0);
const origin=server.origin;
const port=Number(new URL(origin).port);
async function restart() {
  await server.close();
  server=null;
  server=await startLocal(dir,port);
}
const exe=fileURLToPath(new URL('../build/interop.exe',import.meta.url));
let child,lines,childError;
function start() {
  child=spawn(exe,[],{stdio:['pipe','pipe','pipe'],windowsHide:true});
  child.stderr.resume();
  lines=createInterface({input:child.stdout})[Symbol.asyncIterator]();
  child.on('error',e=>{childError=e;});
}
async function stop() {
  const done=once(child,'exit');
  child.stdin.end();
  assert.equal((await done)[0],0);
}
start();
async function command(op,values={}) {
  if(childError) throw childError;
  child.stdin.write(JSON.stringify({op,...values})+'\n');
  const line=await lines.next();
  if(line.done) throw Error('Native process terminated');
  const reply=JSON.parse(line.value);
  if(!reply.ok) throw Error('Native '+op+' failed: '+reply.error);
  return reply.result;
}
const fetchOriginal=globalThis.fetch, storageOriginal=globalThis.indexedDB;
useTestStorage();
globalThis.fetch=(url,options)=>fetchOriginal(new URL(url,origin),options);
try {
  const configured=await command('configure',{origin,dir:join(dir,'state')});
  await writeFile(bootstrap,configured.hash);
  await restart();
  assert.equal((await command('status')).state,'alone');
  const cancelled=await command('invite');
  await mobile.join(new URL(cancelled.url).hash);
  await mobile.rejectPairing();
  assert.equal((await command('status')).state,'alone');
  assert.equal((await mobile.status()).state,'unlinked');
  const invitation=await command('invite');
  const pending=await mobile.join(new URL(invitation.url).hash);
  const desktop=await command('status');
  assert.equal(desktop.state,'pending');
  assert.ok(desktop.code===pending.code,'Pairing codes differ');
  await mobile.confirm(pending.code);
  assert.equal((await command('confirm')).state,'paired');
  assert.equal((await mobile.status()).state,'paired');
  const folder=join(dir,'received');
  await mkdir(folder);
  const broken=await mobile.send(new File(['damaged metadata'],'broken.txt'));
  const fixture=new LocalBucket(join(dir,'inbox.sqlite'));
  try {
    const key='perch/v1/state.json';
    const index=await fixture.get(key);
    const data=await index.json();
    data.files.find(f=>f.id===broken).meta='YQ';
    await fixture.put(key,JSON.stringify(data),{onlyIf:{etagMatches:index.etag}});
  } finally { fixture.close(); }
  assert.ok((await command('list')).find(f=>f.id===broken)?.damaged);
  await assert.rejects(command('receive',{id:broken,dir:folder}),/Damaged file/);
  const payload=Buffer.alloc(1024*1024+37);
  for(let i=0;i<payload.length;i++) payload[i]=(i*31+7)%256;
  for(const [name,bytes] of [['binary.bin',payload],['empty.txt',Buffer.alloc(0)]]) {
    const path=join(dir,name);
    await writeFile(path,bytes);
    await command('send',{path});
    await stop();
    await restart();
    const reloaded=await import('../clients/mobile.mjs?reload='+name);
    const sent=(await reloaded.list()).find(f=>!f.outgoing && f.name===name);
    assert.ok(sent,'Missing desktop upload');
    assert.deepEqual(Buffer.from(await (await reloaded.receive(sent.id)).arrayBuffer()),bytes);
    await reloaded.remove(sent.id);
    const id=await reloaded.send(new File([bytes],name));
    await restart();
    start();
    assert.equal((await command('configure',{origin,dir:join(dir,'state')})).hash,configured.hash);
    assert.equal((await command('status')).state,'paired');
    const received=await command('receive',{id,dir:folder});
    assert.deepEqual(await readFile(received),bytes);
    await command('remove',{id});
  }
  await command('remove',{id:broken});
  if(process.argv.includes('--large')) {
    const path=join(dir,'full-size.bin'), size=250*1024**2;
    const expected=createHash('sha256');
    const writer=await open(path,'wx');
    try {
      const part=Buffer.alloc(1024**2);
      for(let n=0;n<250;n++) {
        part.fill(n); expected.update(part);
        await writer.writeFile(part);
      }
    } finally { await writer.close(); }
    const checksum=expected.digest('hex');
    await command('send',{path});
    await stop();
    await restart();
    const sent=(await mobile.list()).find(f=>!f.outgoing && f.size===size);
    assert.ok(sent);
    const downloaded=createHash('sha256');
    let chunks=0;
    await mobile.receive(sent.id,undefined,undefined,async bytes=>{
      chunks++;
      downloaded.update(new Uint8Array(bytes));
    });
    assert.equal(chunks,250);
    assert.equal(downloaded.digest('hex'),checksum);
    const blob=await openAsBlob(path);
    const id=await mobile.send(new File([blob],'full-size.bin'));
    assert.equal((await mobile.list()).length,2);
    await assert.rejects(mobile.send(new File([blob,'x'],'too-large.bin')),/250 MiB/);
    await restart();
    start();
    await command('configure',{origin,dir:join(dir,'state')});
    const received=await command('receive',{id,dir:folder});
    const actual=createHash('sha256');
    for await(const bytes of createReadStream(received)) actual.update(bytes);
    assert.equal(actual.digest('hex'),checksum);
    await command('remove',{id});
    await mobile.remove(sent.id);
    console.log('250 MiB in each direction matched SHA-256 through restarts. Both files fit together.');
  }
  await command('revoke');
  assert.equal((await mobile.status()).state,'unlinked');
  const bucket=new LocalBucket(join(dir,'inbox.sqlite'));
  try { assert.equal((await bucket.list({prefix:'perch/v1/chunks/'})).objects.length,0); }
  finally { bucket.close(); }
  console.log('Native/mobile interop passed for binary and empty files in both directions.');
} finally {
  globalThis.fetch=fetchOriginal;
  globalThis.indexedDB=storageOriginal;
  child.stdin.end();
  if(child.exitCode===null) child.kill();
  await server?.close();
  await rm(dir,{recursive:true,force:true,maxRetries:5,retryDelay:200});
}
