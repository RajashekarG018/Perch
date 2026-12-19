// Single-owner queue. A provisioned PC and one QR-paired phone authenticate
// with separate device credentials. No login cookie or platform identity.
// R2 conditional writes serialize enrollment, revocation, quotas and publication.
// Never return an object key, device credential, or signed storage URL.
const BASE = 'perch/v1/', INDEX = BASE + 'state.json', CHUNKS = BASE + 'chunks/';
const MiB = 1024 * 1024, MIN = 60000, DAY = 1440 * MIN;
const fileLimit = 250 * MiB, inboxLimit = 2 * fileLimit;
const TOKEN = /^[0-9a-f]{64}$/, ID = /^[0-9a-f]{32}$/;
const noStore = {'Cache-Control':'private, no-store', 'X-Content-Type-Options':'nosniff', 'Cross-Origin-Resource-Policy':'same-origin'};
const encoder = new TextEncoder();
const json = (data, status = 200) => Response.json(data, {status, headers:noStore});
const requireThat = (ok, status, error, message) => {
  if (!ok) throw json({error, message}, status);
};
const bad = ok => requireThat(ok, 400, 'invalid', 'Check the request and try again.');
const allowed = ok => requireThat(ok, 403, 'denied', 'This device cannot do that.');
const authorized = ok => requireThat(ok, 401, 'unauthorized', 'Pair this device again.');
const conflict = (ok, message) => requireThat(ok, 409, 'conflict', message);
const throttled = ok => requireThat(ok, 429, 'limit', 'Too many requests. Please wait before retrying.');
const delay = ms => new Promise(resolve => setTimeout(resolve, ms));
const digest = async token => Array.from(new Uint8Array(await crypto.subtle.digest('SHA-256',encoder.encode(token))), n => n.toString(16).padStart(2,'0')).join('');
const validHash = v => typeof v === 'string' && TOKEN.test(v);
const hashEquals = (a,b) => {
  if (!validHash(a) || !validHash(b)) return false;
  let diff = 0;
  for (let i=0;i<64;i++) diff |= a.charCodeAt(i) ^ b.charCodeAt(i);
  return diff === 0;
};
const conditionalCreate = () => ({onlyIf:new Headers({'If-None-Match':'*'})});
const roleOf = (s,h) => hashEquals(s.pc,h) ? 'pc' : hashEquals(s.phone,h) ? 'phone' : '';
const prefix = f => CHUNKS + f.slot + '/';
const count = f => Math.max(1,Math.ceil(f.size/MiB));
const chunkBytes = (f,i) => Math.min(MiB, f.size - i*MiB) + 16;
const statusOf = (s,role) => ({ok:true,role,state:s.state,
  peer:(role==='pc'?s.phone:s.pc) || '',confirmed:!!s[role+'OK'],expires:s.until || 0});
const initial = pc => ({version:1,pc,phone:'',state:'alone',until:0,invite:'',pcOK:false,phoneOK:false,
  files:[],spent:[],retired:[],invites:[],usage:{day:-1}});
function resetPair(s) {
  if (s.phone) s.retired = [s.phone,...s.retired].slice(0,128);
  Object.assign(s,{phone:'',state:'alone',until:0,invite:'',pcOK:false,phoneOK:false,files:[]});
}
function prune(s,now) {
  if (s.until && s.until <= now) resetPair(s);
  s.files = s.files.filter(f=>f.expires>now);
}

// Short-window abuse control is per isolate. Hard limits on
// invitations, storage reservations and daily traffic are enforced below.
const rates = new Map();
function limit(key,n) {
  const now=Date.now();
  let window = rates.get(key);
  if (!window || window.end<=now) {
    if (rates.size>=512) rates.delete(rates.keys().next().value);
    rates.set(key, window={end:now+MIN,requests:0});
  }
  throttled(++window.requests<=n);
}

async function readIndex(bucket) {
  const obj = await bucket.get(INDEX);
  if (!obj) return {s:null,etag:null};
  const s = await obj.json();
  if (s?.version!==1 || !validHash(s.pc) || !Array.isArray(s.files)) throw Error('Unknown index');
  return {s,etag:obj.etag};
}
async function discard(bucket, files) {
  const keys = files.flatMap(f=>Array.from({length:count(f)},(_,i)=>prefix(f)+i));
  if (keys.length) await bucket.delete(keys);
}
// Work is retried on contention, so work() must not perform non-idempotent IO.
// One 500 MiB pair fits a compact manifest. Each reserved chunk is immutable.
async function commit(bucket,work) {
  for (let attempt=0;attempt<6;attempt++) {
    const {s:prev,etag} = await readIndex(bucket);
    const now = Date.now(), before = prev?.files || [];
    if (prev) prune(prev,now);
    const s = await work(prev,now);
    if (s===null) return null;
    const options = etag ? {onlyIf:{etagMatches:etag}} : conditionalCreate();
    // Include a fresh revision even when payloads repeat. Avoid ABA after revoke.
    s.revision = crypto.randomUUID();
    let saved;
    try {
      saved = await bucket.put(INDEX,JSON.stringify(s),options);
    } catch(e) {
      if (!/429|Too Many Requests|rate.?limit|slow.?down/i.test(String(e))) throw e;
      await delay(1050);
      continue;
    }
    if (!saved) { await delay(40 + attempt*60); continue; }
    const removed = before.filter(f=>!s.files.some(r=>r.slot===f.slot));
    // A failed purge or a PUT racing cancellation is repaired by perchSweep.
    if (removed.length) await discard(bucket,removed).catch(()=>{});
    return s;
  }
  throw json({error:'busy',message:'Inbox is busy. Retry in a moment.'},503);
}

export async function perchSweep(env) {
  const b = env.BUCKET;
  await commit(b, (s,now) => {
    if (!s) return null;
    if ((s.lastSweep||0)>now-5*MIN) return null;
    s.lastSweep=now;
    return s;
  });
  // List before reading the authoritative manifest. Slots are never reused.
  // Keep recent orphans briefly so in-flight cancellation can settle.
  let cursor,removed=0;
  do {
    const page = await b.list({prefix:CHUNKS,limit:500,cursor});
    const {s} = await readIndex(b);
    if (!s) break;
    const live = new Set(s.files.map(f=>f.slot));
    const keys = page.objects.filter(o => !live.has(o.key.slice(CHUNKS.length).split('/')[0])
      && Number(o.uploaded) < Date.now()-5*MIN).map(o=>o.key);
    if (keys.length) await b.delete(keys);
    removed+=keys.length;
    cursor = page.truncated ? page.cursor : undefined;
  } while (cursor);
  return {ok:true,removed};
}

async function bodyOf(request,max) {
  const len=request.headers.get('content-length');
  if (len!==null) requireThat(/^\d+$/.test(len) && +len<=max,413,'too_large','Request exceeds the allowed size.');
  if (!request.body) return new Uint8Array();
  const stream=request.body.getReader();
  const bytes=new Uint8Array(max);
  let offset=0;
  try {
    while (true) {
      const {value,done}=await stream.read();
      if (done) break;
      if (offset+value.length>max) {
        stream.cancel().catch(()=>{});
        throw json({error:'too_large',message:'Request exceeds the allowed size.'},413);
      }
      bytes.set(value,offset);
      offset+=value.length;
    }
  } finally { stream.releaseLock(); }
  return bytes.subarray(0,offset);
}
async function jsonBody(request) {
  const bytes=await bodyOf(request,8192);
  if (!bytes.length) return {};
  let obj;
  try { obj=JSON.parse(new TextDecoder().decode(bytes)); } catch { bad(false); }
  bad(obj && typeof obj==='object' && !Array.isArray(obj));
  return obj;
}
function findFile(s,id,now) {
  bad(typeof id==='string' && ID.test(id));
  const f=s.files.find(f=>f.id===id);
  requireThat(f && f.expires>now,404,'missing','File expired or removed.');
  return f;
}
function paired(s,h) {
  const role=roleOf(s,h);
  authorized(role);
  conflict(s.state==='paired','Finish pairing both devices first.');
  return role;
}
async function verifyChunks(bucket,f) {
  const lengths=new Map();
  let cursor;
  do {
    const page=await bucket.list({prefix:prefix(f),limit:count(f),cursor});
    for (const obj of page.objects) lengths.set(obj.key,obj.size);
    cursor=page.truncated ? page.cursor : undefined;
  } while (cursor && lengths.size<count(f));
  for (let i=0; i<count(f); i++) {
    conflict(lengths.get(prefix(f)+i)===chunkBytes(f,i),'Upload is incomplete. Retry the file.');
  }
}

async function handle(request,env,ctx) {
  const url=new URL(request.url), method=request.method;
  const path=url.pathname.slice(5), b=env.BUCKET;
  requireThat(url.pathname.startsWith('/api/'),404,'missing','Unknown operation.');
  allowed(url.protocol==='https:' || ['127.0.0.1','localhost','[::1]'].includes(url.hostname));
  allowed(!request.headers.has('Origin') || request.headers.get('Origin')===url.origin);
  allowed(!request.headers.has('Sec-Fetch-Site') || request.headers.get('Sec-Fetch-Site')==='same-origin');
  bad(!url.search);
  const token=request.headers.get('X-Perch-Token');
  authorized(validHash(token));
  const client=request.headers.get('CF-Connecting-IP') || 'private';
  const isEnroll = ['join','invite','setup'].includes(path);
  limit((isEnroll?'enroll:':'api:')+client,isEnroll?40:1600);
  const h=await digest(token);
  const chunk=/^chunk\/([0-9a-f]{32})\/(0|[1-9]\d{0,2})$/.exec(path);
  requireThat(chunk ? (method==='GET'||method==='PUT') :
    (method==='GET'?['list','status']:method==='POST'?
      ['setup','invite','join','confirm','reject','revoke','offer','finish','remove','sweep']:[]).includes(path),
    404,'missing','Unknown operation.');
  const data=method==='POST'?await jsonBody(request):{};
  if (isEnroll || path==='confirm' || path==='reject' || path==='revoke') {
    const s=await commit(b,async(s,now)=>{
      if (path==='setup') {
        if (!s) {
          allowed(hashEquals(h,env.PERCH_BOOTSTRAP_HASH));
          return initial(h);
        }
        if (hashEquals(s.pc,h)) return s;
        const recovery=request.headers.get('X-Perch-Recovery');
        authorized(validHash(recovery) && hashEquals(await digest(recovery),env.PERCH_RECOVERY_HASH));
        allowed(!hashEquals(s.phone,h) && !s.retired.includes(h));
        const replacement=initial(h);
        replacement.usage=s.usage;
        replacement.retired=[s.pc,s.phone,...s.retired].filter(Boolean).slice(0,128);
        return replacement;
      }
      authorized(s);
      const role=roleOf(s,h);
      if (path==='join') {
        bad(validHash(data.invite));
        requireThat(s.state==='waiting' && hashEquals(s.invite,await digest(data.invite)), 410,
          'expired','Invitation expired or used. Scan a fresh QR code.');
        allowed(!role && !s.retired.includes(h) && h!==s.invite);
        s.phone=h;
        s.state='pending';
        s.invite='';
        s.until=now+2*MIN;
        return s;
      }
      authorized(role);
      if (path==='reject') {
        allowed(role==='phone');
        conflict(s.state==='pending','Pairing has already ended.');
        resetPair(s);
        return s;
      }
      if (path==='confirm') {
        conflict(s.state==='pending' || s.state==='paired','Pairing invitation expired.');
        allowed(hashEquals(data.peer,role==='pc'?s.phone:s.pc));
        s[role+'OK']=true;
        if (s.pcOK && s.phoneOK) { s.state='paired'; s.until=0; }
        return s;
      }
      allowed(role==='pc');
      if (path==='revoke') { resetPair(s); return s; }
      conflict(s.state!=='paired','Unpair your current phone before connecting another.');
      conflict(s.state!=='pending','Cancel the current invitation first.');
      bad(validHash(data.invite) && data.invite!==token);
      const ih=await digest(data.invite);
      s.invites=s.invites.filter(x=>x.at>now-DAY);
      if (s.state==='waiting' && s.invite===ih) return s;
      conflict(!s.invites.some(x=>x.h===ih),'Use a fresh invitation.');
      throttled(s.invites.length<100);
      resetPair(s);
      s.invite=ih;
      s.invites.push({at:now,h:ih});
      s.state='waiting';
      s.until=now+2*MIN;
      return s;
    });
    return path==='reject' ? json({ok:true}) : json(statusOf(s,roleOf(s,h)));
  }

  if (path==='offer'||path==='finish'||path==='remove') {
    const {id,size,meta}=data;
    bad(typeof id==='string' && ID.test(id));
    const s=await commit(b,async(s,now)=>{
      authorized(s);
      const role=paired(s,h);
      if (path==='offer') {
        requireThat(Number.isSafeInteger(size) && size>=0 && size<=fileLimit,413,'too_large','Maximum size is 250 MiB per file.');
        bad(typeof meta==='string' && /^[a-zA-Z0-9_-]{1,4096}={0,2}$/.test(meta) && meta.length<=4096);
        // A lost acknowledgement may replay the same reservation. Never extend
        // its lifetime, double-charge quota or accept a different payload.
        const prior=s.files.find(f=>f.id===id);
        if (prior && !prior.ready && prior.by===role && prior.size===size && prior.meta===meta) return s;
        s.spent=s.spent.filter(x=>x.at>now-2*DAY);
        conflict(!s.spent.some(x=>x.id===id) && !s.files.some(f=>f.id===id),'Transfer ID already used.');
        requireThat(s.files.length<128 && s.files.filter(f=>!f.ready).length<6 &&
          s.files.reduce((sum,f)=>sum+f.size,size)<=inboxLimit,409,'quota','Inbox full. Remove an item or wait for expiry.');
        const day=Math.floor(now/DAY);
        if(s.usage.day!==day) s.usage={day,bytes:0,count:0};
        requireThat(s.usage.bytes+size<=1024*MiB && s.usage.count<500,429,'quota','Daily transfer limit reached.');
        s.usage.bytes+=size;
        s.usage.count++;
        s.spent.push({id,at:now});
        s.files.push({id,size,meta,by:role,slot:crypto.randomUUID(),expires:now+60*MIN,ready:false});
      } else {
        const f=findFile(s,id,now);
        if (path==='finish') {
          allowed(f.by===role);
          if (!f.ready) {
            await verifyChunks(b,f);
            f.ready=true;
            f.expires=Date.now()+DAY;
          }
        } else {
          allowed(f.ready || f.by===role);
          s.files=s.files.filter(other=>other!==f);
        }
      }
      return s;
    });
    return json({ok:true,expires:s.files.find(f=>f.id===id)?.expires||0});
  }
  const {s}=await readIndex(b);
  authorized(s);
  const now=Date.now();
  const dirty=(s.until && s.until<=now)||s.files.some(f=>f.expires<=now);
  prune(s,now);
  const role=roleOf(s,h);
  authorized(role);
  if (path==='sweep') { allowed(role==='pc'); return json(await perchSweep(env)); }
  if (path==='status'||path==='list') {
    if (dirty || (s.lastSweep||0)<=now-60*MIN) {
      const cleanup=perchSweep(env).catch(()=>{});
      if(ctx?.waitUntil) ctx.waitUntil(cleanup); else await cleanup;
    }
    if (path==='status') return json(statusOf(s,role));
    paired(s,h);
    const items=s.files.filter(f=>f.ready).map(({id,size,meta,expires,by})=>({id,size,meta,expires,outgoing:by===role})).reverse();
    return json({items});
  }
  paired(s,h);
  const f=findFile(s,chunk[1],now), i=Number(chunk[2]);
  bad(i<count(f));
  const key=prefix(f)+i;
  if (method==='PUT') {
    allowed(f.by===role && !f.ready);
    const len=chunkBytes(f,i);
    const bytes=await bodyOf(request,len);
    bad(bytes.length===len);
    const saved=await b.put(key,bytes,conditionalCreate());
    if (!saved) {
      // A retry can acknowledge identical ciphertext, never overwrite it.
      const existing=await b.get(key);
      conflict(existing && existing.size===bytes.length,'Chunk no longer available.');
      const previous=new Uint8Array(await new Response(existing.body).arrayBuffer());
      conflict(previous.length===bytes.length && previous.every((v,j)=>v===bytes[j]),'Different chunk already stored.');
    }
    return json({ok:true});
  }
  allowed(f.by!==role && f.ready);
  const obj=await b.get(key);
  requireThat(obj && obj.size===chunkBytes(f,i),410,'missing','File unavailable. Ask the sender to retry.');
  return new Response(obj.body,{headers:{...noStore,'Content-Type':'application/octet-stream','Content-Length':String(obj.size)}});
}

export async function perchApi(request,env,ctx) {
  try { return await handle(request,env,ctx); }
  catch(e) {
    if (e instanceof Response) return e;
    return json({error:'storage',message:'Transfer storage unavailable. Please retry.'},503);
  }
}
