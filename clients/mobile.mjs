// Accountless phone client. All requests use same-origin device credentials.
// Device credentials authenticate requests. The QR fragment carries the separate
// encryption secret, which is never sent to the relay or included in HTTP logs.
const chunkSize = 1024 * 1024
export const maxSize = 250 * chunkSize
const ascii = new TextEncoder()
const utf8 = new TextDecoder('utf-8', { fatal: true })
const hex = bytes => Array.from(new Uint8Array(bytes), b => b.toString(16).padStart(2,'0')).join('')
const random = n => hex(crypto.getRandomValues(new Uint8Array(n)))
const asKey = value => Uint8Array.from(value.match(/../g), pair => parseInt(pair,16))
const digest = async text => hex(await crypto.subtle.digest('SHA-256', ascii.encode(text)))
const to64 = bytes => btoa(String.fromCharCode(...new Uint8Array(bytes))).replaceAll('+','-').replaceAll('/','_').replace(/=+$/,'')
const from64 = text => Uint8Array.from(atob(text.replaceAll('-','+').replaceAll('_','/')), c => c.charCodeAt(0))
const validToken = s => typeof s === 'string' && /^[a-f0-9]{64}$/.test(s)
const validId = s => typeof s === 'string' && /^[a-f0-9]{32}$/.test(s)
const checkSize = size => {
  if (!Number.isInteger(size) || size < 0 || size > maxSize)
    throw Error('Choose a file of 250 MiB or less.')
}

// Store structured-cloned, non-extractable keys. Never persist the QR string,
// raw bearer token or root bytes. A compromised same-origin page could still
// invoke the keys, so the phone page has no third-party scripts.
const hmac = {name:'HMAC',hash:'SHA-256',length:256}
const storageError = () => Error('Cannot save pairing in this browser. Allow site storage and use a regular tab.')
async function stored(change) {
  if (!globalThis.indexedDB) throw storageError()
  const db = await new Promise((resolve,reject)=>{
    const r=indexedDB.open('perch-device-v2',1)
    r.onupgradeneeded=()=>r.result.createObjectStore('pair')
    r.onsuccess=()=>resolve(r.result)
    r.onerror=r.onblocked=()=>reject(storageError())
  })
  try {
    return await new Promise((resolve,reject)=>{
      const tx=db.transaction('pair',change?'readwrite':'readonly')
      const table=tx.objectStore('pair')
      const request=table.get('current')
      let result, error
      request.onsuccess=()=>{
        try {
          result=request.result || null
          if(change) {
            result=change(result)
            if(result) table.put(result,'current')
            else table.delete('current')
          }
        } catch(e) { error=e;tx.abort() }
      }
      tx.oncomplete=()=>resolve(result)
      tx.onabort=()=>reject(error || storageError())
    })
  } finally { db.close() }
}
function replace(previous,next) {
  return stored(current=>{
    if(current?.id!==previous?.id || current?.peer!==previous?.peer)
      throw Error('Pairing changed in another tab. Reload this page.')
    return next
  })
}
export async function forget() { await stored(()=>null) }
export async function rejectPairing() {
  const device=await stored()
  if(!device) return
  try { await request(device,'reject',{}) }
  catch(error) { if(error.status!==401) throw error }
  await replace(device,null)
}
async function credential(device) {
  return hex(await crypto.subtle.sign('HMAC',device.auth,ascii.encode('perch-device-v2')))
}

async function request(device, path, data, signal, raw = false) {
  // Reuse the exact encrypted bytes and transfer ID on a lost acknowledgement.
  const retry=raw || data instanceof ArrayBuffer || path==='offer' || path==='finish'
  for(let attempt=0;;attempt++) {
    signal?.throwIfAborted()
    try { return await requestOnce(device,path,data,signal,raw) }
    catch(error) {
      signal?.throwIfAborted()
      if (!retry || attempt>=2 || !(error instanceof TypeError || [502,503,504].includes(error.status))) throw error
      await new Promise(resolve=>setTimeout(resolve,attempt?800:250))
    }
  }
}
async function requestOnce(device, path, data, signal, raw) {
  const upload = data instanceof ArrayBuffer
  const headers = {'X-Perch-Token':await credential(device)}
  if (data !== undefined) headers['Content-Type'] = upload ? 'application/octet-stream' : 'application/json'
  const response = await fetch('/api/'+path, {
    method: upload ? 'PUT' : data === undefined ? 'GET' : 'POST',
    body: upload ? data : JSON.stringify(data), headers, signal,
    redirect: 'error', credentials: 'omit', cache: 'no-store', referrerPolicy: 'no-referrer'
  })
  if (raw && response.ok) return response.arrayBuffer()
  const value = await response.json().catch(() => null)
  if (response.ok && !value) throw new TypeError('Incomplete relay response.')
  if (!response.ok || !value) {
    const message = response.status===401
      ? 'This phone is no longer paired. Scan a fresh code on the laptop.'
      : value?.message || ('Inbox unavailable (' + response.status + '). Reopen this page or check your connection.')
    throw Object.assign(Error(message), {status:response.status,code:value?.error})
  }
  return value
}

// The role and both authenticated device identities bind the pairing code
// and keys to exactly one peer pair. Symmetric PRF keyed with random QR bytes.
async function derive(device, pcHash, label) {
  const phoneHash = await digest(await credential(device))
  return crypto.subtle.sign('HMAC', device.root, ascii.encode(['perch-v1',pcHash,phoneHash,label].join('|')))
}
async function unpack(device, response) {
  const {state,peer,expires} = response
  if (response.role!=='phone' || !['pending','paired'].includes(state) || !validToken(peer))
    throw Error('Invitation expired. Scan a new code on your laptop.')
  if (device.peer && device.peer !== peer) throw Error('Pairing changed. Reconnect your phone.')
  if (state==='paired' && device.peer!==peer) throw Error('Unconfirmed device. Restart pairing.')
  const codeKey = await derive(device,peer,'verify')
  const code = String(new DataView(codeKey).getUint32(0) % 1000000).padStart(6,'0')
  return {state,code,expires,url:'',confirmed:response.confirmed===true && device.peer===peer}
}
export async function status() {
  const device = await stored()
  if (!device) return {state:'unlinked',confirmed:false}
  try { return await unpack(device,await request(device,'status')) }
  catch (e) {
    if (e.status===401) return {state:'unlinked',confirmed:false}
    throw e
  }
}
export async function join(hash) {
  const parts = /^#pair=([a-f0-9]{64})\.([a-f0-9]{64})$/.exec(hash)
  if (!parts) throw Error('This code is incomplete. Scan again.')
  if (!globalThis.crypto?.subtle) throw Error('Pair from a secure browser page.')
  const [,invite,root] = parts
  const old=await stored()
  const id=await digest(hash)
  if(old) {
    const prior=await status()
    if(prior.state!=='unlinked') {
      if(old.id===id) return prior
      throw Object.assign(Error('Already paired. Tap Try again to return to your inbox.'),{code:'already-linked'})
    }
  }
  const device=old?.id===id ? old : {
    id, auth:await crypto.subtle.generateKey(hmac,false,['sign']),
    root:await crypto.subtle.importKey('raw',asKey(root),hmac,false,['sign'])
  }
  // Save before consuming a one-use invitation. A reload after a lost join
  // response can recover the pending session from /status.
  await replace(old,device)
  return unpack(device,await request(device,'join',{invite}))
}
export async function confirm(displayedCode) {
  const device = await stored()
  if (!device) throw Error('Pair your phone first.')
  const state = await request(device,'status')
  const current = await unpack(device,state)
  if (displayedCode !== current.code) throw Error('Pairing changed. Check both codes again.')
  if (state.state==='paired') return unpack(device,state)
  // Pin before submitting so a lost success response cannot lose the verified peer.
  await replace(device,{...device,peer:state.peer})
  device.peer=state.peer
  const result = await request(device,'confirm',{peer:state.peer})
  return unpack(device,result)
}
async function paired() {
  const d=await stored()
  if (!d || !validToken(d.peer)) throw Error('Pair your phone first.')
  return d
}

// One unique derived AES key per random 128-bit transfer ID and direction.
// Nonce zero protects the filename. Chunks are numbered from one.
async function fileKey(d,role,id,size) {
  if(!validId(id)) throw Error('Invalid transfer ID.')
  checkSize(size)
  const bytes = await derive(d,d.peer,['file',role,id,size].join('|'))
  return crypto.subtle.importKey('raw',bytes,'AES-GCM',false,['encrypt','decrypt'])
}
function params(index) {
  const iv = new Uint8Array(12)
  new DataView(iv.buffer).setUint32(8,index)
  return {name:'AES-GCM',iv,tagLength:128}
}
async function open(key,index,data) {
  try { return await crypto.subtle.decrypt(params(index),key,data) }
  catch { throw Error('Integrity check failed. Ask the sender to resend the file.') }
}
async function items(d,signal) {
  const {items} = await request(d,'list',undefined,signal)
  return Promise.all(items.map(async ({id,size,meta,expires,outgoing})=>{
    const key = await fileKey(d,outgoing?'phone':'pc',id,size)
    try {
      if (typeof meta!=='string' || meta.length>4096) throw Error('Invalid file details.')
      const name = utf8.decode(await open(key,0,from64(meta)))
        .replace(/[\/\\:\x00-\x1f\x7f\u202a-\u202e\u2066-\u2069]/g,'_')
      return {id,size,name,expires,outgoing}
    } catch {
      return {id,size,name:'Damaged file',expires,outgoing,damaged:true}
    }
  }))
}
export async function list(signal) { return items(await paired(),signal) }
export async function remove(id,signal) {
  if (!validId(id)) throw Error('Invalid transfer ID.')
  return request(await paired(),'remove',{id},signal)
}
export async function send(file,progress=()=>{},signal) {
  const d=await paired(), id=random(16), size=file.size
  const key=await fileKey(d,'phone',id,size)
  const name=ascii.encode(file.name || 'File')
  if(name.length>2048) throw Error('Shorten this filename and try again.')
  const meta=to64(await crypto.subtle.encrypt(params(0),key,name))
  await request(d,'offer',{id,size,meta},signal)
  try {
    const count=Math.max(1,Math.ceil(size/chunkSize))
    progress(0)
    for(let i=0;i<count;++i) {
      const chunk=await file.slice(i*chunkSize,(i+1)*chunkSize).arrayBuffer()
      const encrypted=await crypto.subtle.encrypt(params(i+1),key,chunk)
      await request(d,'chunk/'+id+'/'+i,encrypted,signal)
      progress(Math.floor(99*(i+1)/count))
    }
    signal?.throwIfAborted()
  } catch (err) {
    request(d,'remove',{id}).catch(()=>{})
    throw err
  }
  // A timeout or cancellation after publication must never delete a ready file.
  try { await request(d,'finish',{id},signal) }
  catch(err) {
    if(err.status && err.status<500) throw err
    throw Error('Upload unconfirmed. Check Sent before retrying.')
  }
  progress(100)
  return id
}
export async function receive(id,progress=()=>{},signal,writeChunk) {
  const d=await paired()
  const entry=(await items(d,signal)).find(file=>file.id===id && !file.outgoing)
  if (!entry) throw Error('This file is no longer available.')
  if (entry.damaged) throw Error('Damaged file details. Ask the sender to resend.')
  const {name,size}=entry
  const key=await fileKey(d,'pc',id,size)
  const chunks=[], count=Math.max(1,Math.ceil(size/chunkSize))
  progress(0)
  for(let i=0;i<count;++i) {
    const encrypted=await request(d,'chunk/'+id+'/'+i,undefined,signal,true)
    if (encrypted.byteLength !== 16+Math.min(chunkSize,size-i*chunkSize))
      throw Error('Incomplete download. Retry the transfer.')
    const bytes=await open(key,i+1,encrypted)
    if(writeChunk) await writeChunk(bytes)
    else chunks.push(new Blob([bytes]))
    progress(Math.floor(99*(i+1)/count))
  }
  signal?.throwIfAborted()
  const file=writeChunk ? undefined : new File(chunks,name,{type:'application/octet-stream'})
  progress(100)
  return file
}
