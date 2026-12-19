import test from 'node:test';
import assert from 'node:assert/strict';
import {createHash,randomBytes} from 'node:crypto';
import {perchApi,perchSweep} from '../../backend/api.mjs';
import {MockR2} from '../../backend/mock-r2.mjs';

const random=(n=32)=>randomBytes(n).toString('hex');
const hash=s=>createHash('sha256').update(s).digest('hex');
test('fail closed, expire invites, enforce reservations and clean up abandoned uploads',async t=>{
  const pc=random(),phone=random(),env={BUCKET:new MockR2()};
  const now=Date.now();
  let offset=0;
  t.mock.method(Date,'now',()=>now+offset);
  async function call(token,route,body,expected=200) {
    const response=await perchApi(new Request('https://private.example/api/'+route,{
      method:body===undefined?'GET':body instanceof Uint8Array?'PUT':'POST',
      headers:{'X-Perch-Token':token},
      body:body instanceof Uint8Array?body:JSON.stringify(body)
    }),env);
    assert.equal(response.status,expected,route);
    return response.json();
  }
  await call(pc,'setup',{},403);
  env.PERCH_BOOTSTRAP_HASH=hash(pc);
  await call(pc,'setup',{});
  let invite=random();
  await call(pc,'invite',{invite});
  offset+=120001;
  await call(phone,'join',{invite},410);
  invite=random();
  const cancelled=random();
  await call(pc,'invite',{invite});
  await call(cancelled,'join',{invite});
  await call(pc,'reject',{},403);
  await call(pc,'invite',{invite:random()},409);
  await call(cancelled,'reject',{});
  await call(cancelled,'status',undefined,401);
  assert.equal((await call(pc,'status')).state,'alone');
  invite=random();
  await call(pc,'invite',{invite});
  await call(phone,'join',{invite});
  await call(random(),'join',{invite},410);
  await call(pc,'confirm',{peer:hash(phone)});
  await call(phone,'confirm',{peer:hash(pc)});
  await call(phone,'reject',{},409);
  const offer=(size,id=random(16))=>({size,id,meta:'YQ'});
  const max=250*1024**2;
  await call(pc,'offer',offer(max+1),413);
  const large=offer(max);
  await call(pc,'offer',large);
  await call(pc,'offer',offer(max));
  await call(pc,'chunk/'+large.id+'/249',new Uint8Array(1024**2+16));
  await call(pc,'chunk/'+large.id+'/250',new Uint8Array(16),400);
  await call(pc,'finish',{id:large.id},409);
  await call(phone,'offer',offer(1),409);
  assert.deepEqual((await call(phone,'list')).items,[]);
  offset+=3600001;
  const file=offer(0);
  await call(pc,'offer',file);
  const route='chunk/'+file.id+'/0';
  await call(pc,route,new Uint8Array(15),400);
  await call(pc,route,new Uint8Array(16));
  await call(phone,route,undefined,403);
  await call(pc,'finish',{id:file.id});
  assert.equal((await call(phone,'list')).items.length,1);
  offset+=24*3600000;
  await call(phone,route,undefined,404);
  await perchSweep(env);
  assert.deepEqual((await call(phone,'list')).items,[]);
  assert.equal([...env.BUCKET.objects.keys()].some(key=>key.includes('/chunks/')),false);
});
