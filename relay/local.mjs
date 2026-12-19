// Private loopback adapter for the same worker and encrypted object format.
// No LAN listener, cookies, third-party modules or request logging.
import {createServer} from 'node:http'
import {once} from 'node:events'
import {readFile} from 'node:fs/promises'
import {join,resolve} from 'node:path'
import {pathToFileURL} from 'node:url'
import {randomUUID} from 'node:crypto'
import {DatabaseSync} from 'node:sqlite'
import worker from './accountless/server/index.js'

export class LocalBucket {
  constructor(path) {
    this.db=new DatabaseSync(path)
    this.db.exec(`PRAGMA busy_timeout=3000;
      PRAGMA secure_delete=ON;
      CREATE TABLE IF NOT EXISTS objects (
        key TEXT PRIMARY KEY, etag TEXT NOT NULL, uploaded INTEGER NOT NULL, data BLOB NOT NULL
      ) STRICT;`)
  }
  close() { this.db.close() }
  async get(key) {
    const row=this.db.prepare('SELECT * FROM objects WHERE key=?').get(key)
    if(!row) return null
    return {key,etag:row.etag,size:row.data.length,uploaded:new Date(row.uploaded),
      body:row.data,json:async()=>JSON.parse(new TextDecoder().decode(row.data))}
  }
  async put(key,value,{onlyIf}={}) {
    const bytes=Buffer.from(value), etag=randomUUID(), now=Date.now()
    let result
    if(onlyIf?.get?.('If-None-Match')==='*') {
      result=this.db.prepare('INSERT INTO objects VALUES(?,?,?,?) ON CONFLICT(key) DO NOTHING')
        .run(key,etag,now,bytes)
    } else if(onlyIf?.etagMatches) {
      result=this.db.prepare('UPDATE objects SET etag=?,uploaded=?,data=? WHERE key=? AND etag=?')
        .run(etag,now,bytes,key,onlyIf.etagMatches)
    } else throw Error('Conditional write required')
    return result.changes ? {key,etag,size:bytes.length} : null
  }
  async list({prefix,limit=1000,cursor=''}) {
    const rows=this.db.prepare(`SELECT key,etag,uploaded,length(data) AS size FROM objects
      WHERE key>? AND substr(key,1,length(?))=? ORDER BY key LIMIT ?`).all(cursor,prefix,prefix,limit+1)
    const objects=rows.slice(0,limit).map(row=>({...row,uploaded:new Date(row.uploaded)}))
    return {objects,truncated:rows.length>limit,cursor:objects.at(-1)?.key}
  }
  async delete(keys) {
    const drop=this.db.prepare('DELETE FROM objects WHERE key=?')
    this.db.exec('BEGIN IMMEDIATE')
    try {
      for(const key of [keys].flat()) drop.run(key)
      this.db.exec('COMMIT')
    } catch(error) { this.db.exec('ROLLBACK'); throw error }
  }
}

export async function startLocal(dir,port=47831) {
  const hash=(await readFile(join(dir,'bootstrap.txt'),'utf8')).trim()
  if(!/^[0-9a-f]{64}$/.test(hash)) throw Error('Run PerchSetup.exe --local first.')
  const bucket=new LocalBucket(join(dir,'inbox.sqlite'))
  const env={BUCKET:bucket,PERCH_BOOTSTRAP_HASH:hash}
  const server=createServer({requestTimeout:30000,headersTimeout:10000,maxHeaderSize:8192},async(req,res)=>{
    function reject(status) {
      res.writeHead(status,{'Cache-Control':'no-store',Connection:'close'})
      res.end()
    }
    try {
      const host='127.0.0.1:'+server.address().port
      const origin='http://'+host
      if(req.headers.host!==host || (req.headers.origin && req.headers.origin!==origin)) return reject(403)
      if(!/^\/(?![/\\])/.test(req.url) || req.url.includes('\\')) return reject(400)
      const max=req.method==='PUT'?1048576+16:req.method==='POST'?8192:0
      if(Number(req.headers['content-length'])>max) return reject(413)
      const chunks=[]
      let size=0
      for await(const part of req) {
        size+=part.length
        if(size>max) return reject(413)
        chunks.push(part)
      }
      const headers=new Headers(req.headers)
      headers.delete('cf-connecting-ip')
      const request=new Request(origin+req.url,{method:req.method,headers,body:size?Buffer.concat(chunks):undefined})
      const response=await worker.fetch(request,env)
      const data=Buffer.from(await response.arrayBuffer())
      res.writeHead(response.status,Object.fromEntries(response.headers))
      res.end(data)
    } catch { if(!res.headersSent) reject(500); else res.destroy() }
  })
  server.maxConnections=24
  server.setTimeout(35000,socket=>socket.destroy())
  const sweep=()=>worker.scheduled({},env).catch(()=>console.warn('Inbox cleanup will retry.'))
  try {
    server.listen(port,'127.0.0.1')
    await once(server,'listening')
    await sweep()
  } catch(error) {
    server.close()
    bucket.close()
    throw error
  }
  const interval=setInterval(sweep,15*60*1000)
  interval.unref()
  const close=async()=>{
    clearInterval(interval)
    await new Promise(resolve=>server.close(resolve))
    bucket.close()
  }
  return {origin:'http://127.0.0.1:'+server.address().port,close}
}

if(process.argv[1] && import.meta.url===pathToFileURL(resolve(process.argv[1])).href) {
  try {
    if(process.argv.length!==4 || process.argv[2]!=='--dir') throw Error('Expected --dir <profile>')
    const relay=await startLocal(process.argv[3])
    console.log('Perch local relay listening at '+relay.origin+' (loopback only).')
    const shutdown=()=>relay.close().catch(()=>{process.exitCode=1})
    process.once('SIGINT',shutdown)
    process.once('SIGTERM',shutdown)
  } catch(error) {
    console.error('Cannot start Perch relay. Check setup, port 47831 and profile access.',error.code||'')
    process.exitCode=1
  }
}
