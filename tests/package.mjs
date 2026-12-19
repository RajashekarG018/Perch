// Exercise the release executables and the SQLite relay using a disposable
// Windows profile. Bind only the exact loopback port allowed in production.
import assert from 'node:assert/strict'
import {execFile,spawn} from 'node:child_process'
import {promisify} from 'node:util'
import {once} from 'node:events'
import {mkdtemp,rm,readFile} from 'node:fs/promises'
import {tmpdir} from 'node:os'
import {join} from 'node:path'
import {fileURLToPath} from 'node:url'
import {setTimeout as sleep} from 'node:timers/promises'
const origin='http://127.0.0.1:47831'
const cwd=fileURLToPath(new URL('../release/Perch-accountless/',import.meta.url))
const dir=await mkdtemp(join(tmpdir(),'perch-release-'))
const env={...process.env,LOCALAPPDATA:dir}
const setup=arg=>promisify(execFile)(join(cwd,'PerchSetup.exe'),[arg],{cwd,env,windowsHide:true})
const profile=join(dir,'Perch','Accountless','local')
let child
async function relay() {
  child=spawn(process.execPath,['relay/local.mjs','--dir',profile],{cwd,env,windowsHide:true,stdio:'inherit'})
  for(let i=0;i<80;i++) {
    if(child.exitCode!==null) throw Error('Local server failed to start')
    await sleep(100)
    const page=await fetch(origin,{signal:AbortSignal.timeout(1200)}).catch(()=>null)
    if(page?.ok) {
      assert.ok((await page.text()).includes('Perch'))
      assert.equal((await fetch(origin+'/api/status')).status,401)
      assert.match((await setup('--check')).stdout,/connected \(alone\)/)
      return
    }
  }
  throw Error('Timed out waiting for the loopback server')
}
async function stop() {
  if(!child?.pid || child.exitCode!==null || child.signalCode) return
  const exited=once(child,'exit')
  child.kill()
  await exited
}
try {
  const busy=await fetch(origin,{signal:AbortSignal.timeout(1200)}).then(()=>true,()=>false)
  assert.ok(!busy,'Stop the running local test relay before running package verification')
  await setup('--local')
  const bootstrap=await readFile(join(profile,'bootstrap.txt'),'utf8')
  assert.match(bootstrap.trim(),/^[a-f0-9]{64}$/)
  await assert.rejects(setup('http://192.168.1.99'))
  await relay()
  await stop()
  await setup('--local')
  assert.equal(await readFile(join(profile,'bootstrap.txt'),'utf8'),bootstrap)
  await relay()
  console.log('Packaged PC setup, loopback authentication, transport checks and server restart passed.')
} finally {
  await stop()
  await rm(dir,{recursive:true,force:true,maxRetries:5,retryDelay:150})
}
