import test from 'node:test';
import assert from 'node:assert/strict';
import { createHash, randomBytes, webcrypto } from 'node:crypto';
import { perchApi, perchSweep } from '../../backend/api.mjs';
import * as phone from '../../clients/mobile.mjs';
import { MockR2 } from '../../backend/mock-r2.mjs';
import { useTestStorage } from '../test-support/storage.mjs';

const random=n=>randomBytes(n).toString('hex');
const hash=s=>createHash('sha256').update(s).digest('hex');
const encode=s=>new TextEncoder().encode(s);
const keyBytes=s=>Uint8Array.from(Buffer.from(s,'hex'));
const iv=i=>{const b=new Uint8Array(12); new DataView(b.buffer).setUint32(8,i); return b;};
const base='https://private.example';
test('pair, transfer both ways, reject unauthorized and corrupt ciphertext, clean up',async()=>{
  const pc=random(32), invite=random(32), root=random(32), bucket=new MockR2();
  const env={BUCKET:bucket,PERCH_BOOTSTRAP_HASH:hash(pc)};
  const call=(token,path,data,extra={})=>perchApi(new Request(base+'/api/'+path,{
    method:data===undefined?'GET':data instanceof ArrayBuffer?'PUT':'POST',
    headers:{'X-Perch-Token':token,...extra},
    body:data===undefined?undefined:data instanceof ArrayBuffer?data:JSON.stringify(data)
  }),env);
  assert.equal((await call(random(32),'setup',{})).status,403);
  assert.equal((await call(pc,'setup',{})).status,200);
  assert.equal((await call(pc,'invite',{invite})).status,200);
  assert.equal((await call(random(32),'status')).status,401);
  const oldFetch=globalThis.fetch, oldStorage=globalThis.indexedDB;
  const storage=useTestStorage();
  let phoneToken;
  globalThis.fetch=(url,options)=>{
    assert.equal(options.credentials,'omit');
    assert.equal(options.redirect,'error');
    if(url==='/api/join') phoneToken=options.headers['X-Perch-Token'];
    return perchApi(new Request(new URL(url,base),options),env);
  };
  try {
    const pending=await phone.join('#pair='+invite+'.'+root);
    assert.equal(pending.state,'pending');
    const saved=storage.get('current');
    assert.equal(saved.root.extractable,false);
    assert.equal(saved.auth.extractable,false);
    await assert.rejects(crypto.subtle.exportKey('raw',saved.root));
    for(const secret of [root,invite,phoneToken]) assert.ok(!JSON.stringify(saved).includes(secret));
    assert.equal((await phone.join('#pair='+invite+'.'+root)).code,pending.code);
    await assert.rejects(phone.join('#pair='+random(32)+'.'+random(32)),{code:'already-linked'});
    await assert.rejects(phone.confirm('wrong'),/Pairing changed/);
    assert.equal((await phone.confirm(pending.code)).code,pending.code);
    const pcStatus=await (await call(pc,'status')).json();
    assert.equal(pcStatus.peer,hash(phoneToken));
    assert.equal((await call(pc,'confirm',{peer:pcStatus.peer})).status,200);
    assert.equal((await phone.status()).state,'paired');
    assert.equal((await call(random(32),'list')).status,401);
    const hmac=await webcrypto.subtle.importKey('raw',keyBytes(root),{name:'HMAC',hash:'SHA-256'},false,['sign']);
    const fileKey=async(role,id,size)=>webcrypto.subtle.importKey('raw',
      await webcrypto.subtle.sign('HMAC',hmac,encode(['perch-v1',hash(pc),hash(phoneToken),'file',role,id,size].join('|'))),
      'AES-GCM',false,['encrypt','decrypt']);
    const crypt=(key,i,data,op)=>webcrypto.subtle[op]({name:'AES-GCM',iv:iv(i),tagLength:128},key,data);
    const source=new File([new Uint8Array(1024*1024+17).fill(42)],'phone.bin');
    const normalFetch=globalThis.fetch;
    const dropped=new Set();
    globalThis.fetch=async(url,options)=>{
      const result=await normalFetch(url,options);
      if (result.ok && (['/api/offer','/api/finish'].includes(url) || url.endsWith('/0')) && !dropped.has(url)) {
        dropped.add(url);
        if(url==='/api/finish') return new Response('{"ok":',{status:200});
        throw new TypeError('Connection closed after commit');
      }
      return result;
    };
    const sent=await phone.send(source);
    globalThis.fetch=normalFetch;
    assert.equal(dropped.size,3);
    assert.equal((await phone.list()).length,1);
    const item=(await (await call(pc,'list')).json()).items.find(x=>x.id===sent);
    assert.equal(item.outgoing,false);
    const pk=await fileKey('phone',sent,item.size);
    assert.equal(new TextDecoder().decode(await crypt(pk,0,Buffer.from(item.meta,'base64url'),'decrypt')),'phone.bin');
    const parts=[];
    for(let i=0;i<2;i++) {
      const r=await call(pc,'chunk/'+sent+'/'+i);
      assert.equal(r.status,200);
      parts.push(await crypt(pk,i+1,await r.arrayBuffer(),'decrypt'));
    }
    assert.deepEqual(new Uint8Array(await new Blob(parts).arrayBuffer()),new Uint8Array(await source.arrayBuffer()));
    assert.equal((await call(phoneToken,'chunk/'+sent+'/0')).status,403);
    const id=random(16), plain=encode('desktop payload'), dk=await fileKey('pc',id,plain.length);
    const meta=Buffer.from(await crypt(dk,0,encode('desktop.txt'),'encrypt')).toString('base64url');
    assert.equal((await call(pc,'offer',{id,size:plain.length,meta})).status,200);
    assert.equal((await call(pc,'finish',{id})).status,409);
    const cipher=await crypt(dk,1,plain,'encrypt');
    assert.equal((await call(pc,'chunk/'+id+'/0',cipher)).status,200);
    assert.equal((await call(pc,'chunk/'+id+'/0',cipher)).status,200);
    const different=cipher.slice(0);
    new Uint8Array(different)[0]^=1;
    assert.equal((await call(pc,'chunk/'+id+'/0',different)).status,409);
    assert.equal((await call(pc,'finish',{id})).status,200);
    const received=await phone.receive(id);
    assert.equal(received.name,'desktop.txt');
    assert.equal(await received.text(),'desktop payload');
    const damaged=random(16);
    assert.equal((await call(pc,'offer',{id:damaged,size:0,meta:'YQ'})).status,200);
    assert.equal((await call(pc,'chunk/'+damaged+'/0',new ArrayBuffer(16))).status,200);
    assert.equal((await call(pc,'finish',{id:damaged})).status,200);
    assert.equal((await phone.list()).find(f=>f.id===damaged).damaged,true);
    await assert.rejects(phone.receive(damaged),/Damaged file details/);
    assert.equal(await (await phone.receive(id)).text(),'desktop payload');
    await phone.remove(damaged);
    // No acknowledgement, even on the last retry. Never delete ready data.
    globalThis.fetch=async(url,options)=>{
      const response=await normalFetch(url,options);
      if(url==='/api/finish') throw new TypeError('Offline after publication');
      return response;
    };
    await assert.rejects(phone.send(new File(['saved'],'uncertain.txt')),/Check Sent/);
    globalThis.fetch=normalFetch;
    const recovered=(await phone.list()).filter(f=>f.name==='uncertain.txt');
    assert.equal(recovered.length,1);
    await phone.remove(recovered[0].id);
    const chunk=[...bucket.objects].find(([k])=>k.includes('/chunks/') && k.endsWith('/0') && Buffer.from(bucket.objects.get(k).bytes).equals(Buffer.from(cipher)));
    assert.ok(chunk);
    chunk[1].bytes[0]^=1;
    await assert.rejects(phone.receive(id),/Integrity check failed/);
    await phone.remove(id);
    assert.equal(bucket.objects.has(chunk[0]),false);
    assert.equal((await call(pc,'revoke',{})).status,200);
    assert.equal((await phone.status()).state,'unlinked');
    await phone.forget();
    assert.equal(storage.size,0);
    assert.equal([...bucket.objects.keys()].filter(k=>k.includes('/chunks/')).length,0);
    await perchSweep(env);
  } finally {
    globalThis.fetch=oldFetch;
    globalThis.indexedDB=oldStorage;
  }
});
