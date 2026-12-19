// Manual, loopback-only browser verification. Run after build.ps1 -Test.
// The launch link redirects to a disposable native QR. No user profile is read.
import {createServer} from 'node:http'
import {once} from 'node:events'
import {createInterface} from 'node:readline'
import {spawn} from 'node:child_process'
import {tmpdir} from 'node:os'
import {join} from 'node:path'
import {fileURLToPath} from 'node:url'
import {mkdtemp,writeFile,rm} from 'node:fs/promises'
import {startLocal} from '../relay/local.mjs'
const dir=await mkdtemp(join(tmpdir(),'perch-preview-'))
const exe=fileURLToPath(new URL('../build/interop.exe',import.meta.url))
const client=spawn(exe,[],{stdio:['pipe','pipe','inherit'],windowsHide:true})
const lines=createInterface({input:client.stdout})[Symbol.asyncIterator]()
async function command(op,params={}) {
  client.stdin.write(JSON.stringify({op,...params})+'\n')
  const response=JSON.parse((await lines.next()).value)
  if(!response.ok) throw Error(response.error)
  return response.result
}
const bootstrap=join(dir,'bootstrap.txt')
let relay, launch, timer, busy=false
try {
  await writeFile(bootstrap,'0'.repeat(64))
  relay=await startLocal(dir,0)
  const origin=relay.origin
  const {hash}=await command('configure',{origin,dir})
  await relay.close()
  await writeFile(bootstrap,hash)
  relay=await startLocal(dir,Number(new URL(origin).port))
  await command('status')
  launch=createServer(async(req,res)=>{
    if(req.url!=='/' || req.method!=='GET' || req.headers.host!=='127.0.0.1:'+launch.address().port || busy) {
      res.writeHead(404).end();return
    }
    busy=true
    try {
      const {url}=await command('invite')
      res.writeHead(302,{Location:url,'Cache-Control':'no-store','Referrer-Policy':'no-referrer'}).end()
    } catch { res.writeHead(409).end('Check the current pairing first.') }
    finally { busy=false }
  })
  launch.listen(0,'127.0.0.1')
  await once(launch,'listening')
  console.log('Open http://127.0.0.1:'+launch.address().port+'/ to scan a disposable test invitation.')
  console.log('Commands: status, approve <digits>, send, quit')
  const input=createInterface({input:process.stdin})
  timer=setTimeout(()=>input.close(),300000)
  for await(const line of input) {
    const cmd=line.trim()
    if(cmd==='quit') break
    if(busy) continue
    busy=true
    try {
      const state=await command('status')
      if(cmd==='status') console.log(state.state,state.code)
      else if(state.state==='pending' && cmd==='approve '+state.code) console.log((await command('confirm')).state)
      else if(state.state==='paired' && cmd==='send') {
        const path=join(dir,'Perch test.txt')
        await writeFile(path,'Disposable test message')
        await command('send',{path})
        console.log('Test upload complete')
      } else console.log('Check state and code.')
    } finally {busy=false}
  }
} finally {
  clearTimeout(timer)
  process.stdin.pause()
  process.stdin.unref?.()
  launch?.close()
  client.stdin.end()
  await relay?.close()
  if(client.exitCode===null) await once(client,'exit')
  await rm(dir,{recursive:true,force:true,maxRetries:5})
}
