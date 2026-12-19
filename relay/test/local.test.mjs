import test from 'node:test'
import assert from 'node:assert/strict'
import {createHash,randomBytes} from 'node:crypto'
import {tmpdir} from 'node:os'
import {mkdtemp,readFile,rm,writeFile} from 'node:fs/promises'
import {join} from 'node:path'
import {request} from 'node:http'
import {startLocal} from '../local.mjs'
import {useTestStorage} from '../test-support/storage.mjs'
import * as phone from '../../clients/mobile.mjs'

const random=()=>randomBytes(32).toString('hex')
const hash=s=>createHash('sha256').update(s).digest('hex')
test('private loopback, two approvals, expiry, offline pickup after SQLite restart and revocation',async()=>{
  const dir=await mkdtemp(join(tmpdir(),'perch-local-'))
  const pc=random(), invite=random(), root=random()
  const original=globalThis.fetch, idb=globalThis.indexedDB
  let server
  try {
    await assert.rejects(startLocal(dir,0))
    await writeFile(join(dir,'bootstrap.txt'),hash(pc))
    server=await startLocal(dir,0)
    useTestStorage()
    globalThis.fetch=(path,options)=>original(new URL(path,server.origin),options)
    const api=(token,route,data,extra={})=>fetch('/api/'+route,{
      method:data===undefined?'GET':'POST',body:JSON.stringify(data),
      headers:{'X-Perch-Token':token,...extra}
    })
    const post=async(path,data,expected=200)=>{
      const r=await api(pc,path,data)
      assert.equal(r.status,expected,path)
      return r.json()
    }
    const hostCheck=await new Promise((resolve,reject)=>{
      const req=request(server.origin,{headers:{Host:'wrong.invalid'}},r=>{r.resume();resolve(r.statusCode)})
      req.once('error',reject);req.end()
    })
    assert.equal(hostCheck,403)
    assert.equal((await fetch('/')).status,200)
    assert.equal((await fetch('/api/status')).status,401)
    assert.equal((await api(pc,'setup',{}, {Origin:'https://other.invalid'})).status,403)
    assert.equal((await api(pc,'setup',{}, {'Sec-Fetch-Site':'cross-site'})).status,403)
    assert.equal((await api(random(),'setup',{})).status,403)
    await post('setup',{})
    await post('invite',{invite})
    const pending=await phone.join('#pair='+invite+'.'+root)
    assert.equal((await api(random(),'join',{invite})).status,410)
    await post('list',undefined,409)
    await post('confirm',{peer:random()},403)
    const {peer}=await post('status')
    await post('confirm',{peer})
    await post('list',undefined,409)
    assert.equal((await phone.confirm(pending.code)).state,'paired')
    await post('invite',{invite:random()},409)
    const bytes=Buffer.alloc(1024*1024+23,37)
    const id=await phone.send(new File([bytes],'private-example.txt'))
    await server.close()
    server=null
    const disk=await readFile(join(dir,'inbox.sqlite'))
    for(const raw of [pc,invite,root,'private-example.txt',bytes.subarray(0,128)]) assert.ok(!disk.includes(raw))
    server=await startLocal(dir,0)
    assert.equal((await phone.status()).state,'paired')
    const [item]=(await post('list')).items
    assert.equal(item.id,id)
    assert.equal(item.outgoing,false)
    assert.ok(item.expires>Date.now()+23*3600000)
    for(let i=0;i<2;i++) {
      const r=await api(pc,'chunk/'+id+'/'+i)
      assert.equal(r.status,200)
      assert.equal((await r.arrayBuffer()).byteLength,(i?23:1048576)+16)
    }
    await post('revoke',{})
    assert.equal((await phone.status()).state,'unlinked')
    await post('list',undefined,409)
    await post('invite',{invite},409)
  } finally {
    globalThis.fetch=original
    globalThis.indexedDB=idb
    await server?.close()
    await rm(dir,{recursive:true,force:true,maxRetries:4})
  }
})
