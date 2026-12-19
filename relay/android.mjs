// One-click private Android session. No firewall rule or background service.
import {spawn,execFileSync} from 'node:child_process'
import {existsSync} from 'node:fs'
import {join} from 'node:path'
import {fileURLToPath} from 'node:url'

const root=fileURLToPath(new URL('../',import.meta.url))
const sdk=join(process.env.LOCALAPPDATA,'Android','Sdk','platform-tools','adb.exe')
const adb=existsSync(sdk)?sdk:'adb.exe'
const port='tcp:47831'
const run=(exe,...args)=>execFileSync(exe,args,{stdio:'inherit',windowsHide:true,timeout:30000})
let relay, forwarded=false, stopping=false
function stop() {
  if(stopping) return
  stopping=true
  if(forwarded) {
    try { run(adb,'-d','reverse','--remove',port) }
    catch { console.warn('Disconnect USB to clear the temporary port forward.') }
  }
  relay?.close().catch(()=>{process.exitCode=1})
}
try {
  if(Number(process.versions.node.split('.')[0])<24) throw Error('Install Node.js 24 or newer.')
  const {startLocal}=await import('./local.mjs')
  run(join(root,'PerchSetup.exe'),'--local')
  relay=await startLocal(join(process.env.LOCALAPPDATA,'Perch','Accountless','local'))
  process.once('SIGINT',stop)
  process.once('SIGTERM',stop)
  console.log('Connect one Android phone by USB and authorize this PC on the phone.')
  run(adb,'-d','reverse','--no-rebind',port,port)
  forwarded=true
  console.log('Open Transfer in Perch. Keep this window open. Press Ctrl+C to stop.')
  const widget=spawn(join(root,'Perch.exe'),[],{stdio:'ignore',cwd:root,windowsHide:true})
  widget.once('error',()=>{console.error('Could not launch Perch.exe.');process.exitCode=1;stop()})
  widget.unref()
} catch(error) {
  stop()
  console.error(error.code==='EADDRINUSE'?'A relay is already using port 47831. Close it before restarting.':
    error.code==='ENOENT'?'Check Android SDK Platform Tools and the extracted Perch folder.':
    error.message)
  process.exitCode=1
}
