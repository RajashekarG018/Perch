import * as mobile from '/mobile.mjs'

const $ = id => document.getElementById(id)
const show = (id, visible) => { $(id).hidden = !visible }
let tab = 'incoming', files = [], active = null, paired = false, generation = 0
let inboxPollUntil = 0, pairingBusy = false
let deadline = 0, reconnectTimer, failures = 0
let invitation = location.hash
if (invitation) history.replaceState(null, '', location.pathname + location.search)
const notice = (message = '', error = false) => {
  $('notice').textContent = message
  $('notice').classList.toggle('error', error)
}
function explain(error) {
  if (error?.name === 'AbortError') return 'Cancelled.'
  if (error instanceof TypeError) return 'Cannot reach the relay. Check the connection and try again.'
  return error?.message || 'Something went wrong. Try again.'
}
function countdown() {
  if (!deadline) return
  const seconds = Math.max(0, Math.ceil((deadline - Date.now()) / 1000))
  $('deadline').textContent = seconds ? 'Confirm within ' + Math.floor(seconds/60) + ':' + String(seconds%60).padStart(2,'0') : 'Checking invitation…'
}
function setView(state) {
  clearTimeout(reconnectTimer)
  failures = 0
  show('connection', false)
  deadline = state.state === 'pending' ? state.expires : 0
  countdown()
  paired = state.state === 'paired'
  if (!paired) {
    $('list').replaceChildren()
    files = []; selection(); notice()
  }
  if (state.state !== 'pending') $('digits').textContent = ''
  if (paired) inboxPollUntil = Date.now() + 120000
  show('desk', paired); show('landing', !paired)
  show('pairing', state.state === 'pending'); show('intro', state.state === 'unlinked')
  show('forget', paired); show('retry', false)
  $('chip').textContent = paired ? 'Paired' : 'Transfer'
  if (state.state === 'pending') {
    $('heading').textContent = 'Verify pairing'
    $('hint').textContent = state.confirmed ? 'Approve the matching code on your laptop.' : 'Only approve if all six digits match your laptop.'
    $('digits').textContent = state.code
    $('agree').disabled = state.confirmed
    $('agree').textContent = state.confirmed ? 'Waiting for laptop' : 'Codes match'
  } else if (!paired) {
    $('heading').textContent = 'Your devices'
    $('hint').textContent = location.hostname === '127.0.0.1'
      ? 'Keep the USB connection and the laptop relay open.'
      : 'Pair this browser with your laptop to transfer files.'
  }
}
async function initialize() {
  if (pairingBusy || active) return
  pairingBusy = true
  ++generation
  show('retry', false)
  try {
    const state = invitation ? await mobile.join(invitation) : await mobile.status()
    invitation = ''
    setView(state)
    if (paired) await refresh()
  } catch (error) {
    if (error.status === 410 || error.status === 401 || error.code === 'already-linked' || !/^#pair=[a-f0-9]{64}\.[a-f0-9]{64}$/.test(invitation)) invitation = ''
    if (!invitation) setView({state:'unlinked'})
    $('heading').textContent = 'Could not connect'
    $('hint').textContent = explain(error)
    show('retry', true)
  } finally { pairingBusy = false }
}
window.addEventListener('hashchange', () => {
  const next = location.hash
  if (!next) return
  history.replaceState(null, '', location.pathname + location.search)
  if (active || pairingBusy || paired) {
    if (paired) notice('This browser is already paired.')
    return
  }
  invitation = next
  initialize()
})
function bytes(n) {
  return n < 1024 ? `${n} B` : n < 1048576 ? `${(n/1024).toFixed(1)} KiB` : `${(n/1048576).toFixed(1)} MiB`
}
function button(label, action, secondary = false) {
  const el = document.createElement('button')
  el.textContent = label
  if (secondary) el.className = 'secondary'
  el.addEventListener('click', action)
  return el
}
async function remove(id) {
  if (active) return
  await operation('Removing file', async signal => {
    await mobile.remove(id, signal)
    notice('Removed from the inbox.')
  })
}
function render(items) {
  const list = $('list')
  list.replaceChildren()
  const visible = items.filter(item => item.outgoing === (tab === 'outgoing'))
  if (!visible.length) {
    const empty = document.createElement('p')
    empty.className = 'empty'; empty.textContent = tab === 'incoming' ? 'No files waiting.' : 'No sent files waiting.'
    list.append(empty); return
  }
  for (const item of visible) {
    const card = document.createElement('article'); card.className = 'file'
    const name = document.createElement('b'); name.textContent = item.name || 'File'
    const info = document.createElement('p')
    const minutes = Math.max(0, Math.ceil((item.expires - Date.now()) / 60000))
    const left = minutes >= 60 ? Math.ceil(minutes/60)+' h left' : minutes ? minutes+' min left' : 'Expired'
    info.textContent = item.damaged ? 'Could not verify the filename. Request a resend.' : bytes(item.size)+' · '+left
    if (item.damaged) info.className = 'warning'
    card.append(name, info)
    const actions = document.createElement('div')
    actions.className = 'actions'
    if (!item.outgoing && !item.damaged) actions.append(button('Download', () => download(item)))
    const action = item.damaged ? 'Remove' : item.outgoing ? 'Withdraw' : 'Decline'
    actions.append(button(action, () => {
      if (confirm(action+' “'+item.name+'”? This removes the inbox copy for both devices.')) remove(item.id)
    }, true))
    card.append(actions)
    list.append(card)
  }
}
async function refresh() {
  if (!paired || active) return
  clearTimeout(reconnectTimer)
  const version = ++generation
  try {
    const items = await mobile.list()
    if (version !== generation || active) return
    failures = 0
    show('connection', false)
    render(items)
  } catch (error) {
    if (version !== generation) return
    if (error?.status === 401) {
      setView({state:'unlinked'}); $('hint').textContent = explain(error)
    } else if (error instanceof TypeError || [502,503,504].includes(error.status)) {
      const delay = Math.min(30, 2 ** ++failures)
      $('connection').textContent = 'Relay disconnected. Retrying in '+delay+' s. Your inbox may be out of date.'
      show('connection', true)
      if (!document.hidden) reconnectTimer = setTimeout(refresh,delay*1000)
    } else notice(explain(error), true)
  }
}
async function operation(label, task) {
  if (active) return
  ++generation
  const controller = new AbortController(); active = controller
  $('working').textContent = label; $('progress').value = 0
  show('operation', true); notice()
  for (const id of ['choose','ship','clear','refresh','forget']) $(id).disabled = true
  $('list').inert = true
  try { await task(controller.signal, n => { $('progress').value = n }) }
  catch (error) { notice(explain(error), error?.name !== 'AbortError') }
  finally {
    active = null; show('operation', false)
    for (const id of ['choose','ship','clear','refresh','forget']) $(id).disabled = false
    $('list').inert = false
    await refresh()
  }
}
async function download(item) {
  await operation('Verifying download', async (signal, progress) => {
    if (typeof window.showSaveFilePicker === 'function') {
      const handle = await window.showSaveFilePicker({suggestedName:item.name})
      const stream = await handle.createWritable()
      try {
        await mobile.receive(item.id, progress, signal, bytes => stream.write(bytes))
        await stream.close()
      } catch (error) {
        await stream.abort().catch(()=>{})
        throw error
      }
      notice('Verified and saved.')
    } else {
      const file = await mobile.receive(item.id, progress, signal)
      const url = URL.createObjectURL(file)
      const link = document.createElement('a'); link.href = url; link.download = file.name
      document.body.append(link); link.click(); link.remove()
      setTimeout(() => URL.revokeObjectURL(url), 60000)
      notice('Download requested. Confirm it saved before removing the inbox copy.')
    }
    const confirm = button('I saved it · Remove copy', () => remove(item.id), true)
    $('notice').append(confirm)
  })
}
$('choose').onclick = () => $('pick').click()
function selection() {
  show('selection', files.length > 0)
  $('selected').replaceChildren()
  $('ship').textContent = files.length===1 ? 'Send file' : 'Send '+files.length+' files'
  for (const file of files) {
    const row = document.createElement('div')
    row.className='picked'
    const name = document.createElement('span')
    name.textContent=file.name+' · '+bytes(file.size)
    const removeFile = button('×', () => {
      if(active) return
      files = files.filter(f=>f!==file)
      selection()
    },true)
    removeFile.setAttribute('aria-label','Remove '+file.name+' from selection')
    row.append(name, removeFile)
    $('selected').append(row)
  }
  $('total').textContent = bytes(files.reduce((sum,f)=>sum+f.size,0))+' selected'
}
function addFiles(input) {
  if(active || !paired) return
  let skipped=0
  for(const file of input) {
    if(file.size>mobile.maxSize || files.length>=128) { skipped++;continue }
    if(!files.some(f=>f.name===file.name && f.size===file.size && f.lastModified===file.lastModified)) files.push(file)
  }
  selection()
  notice(skipped ? skipped+' skipped. Select up to 128 files of 250 MiB each.' : '',!!skipped)
}
$('pick').onchange = () => {
  const chosen = Array.from($('pick').files || [])
  $('pick').value = ''
  if (!chosen.length) return
  addFiles(chosen)
}
document.addEventListener('paste',event=>{
  if(paired && !active && event.clipboardData?.files.length) {
    event.preventDefault()
    addFiles(event.clipboardData.files)
  }
})
document.addEventListener('dragover',event=>event.preventDefault())
document.addEventListener('drop',event=>{
  event.preventDefault()
  addFiles(event.dataTransfer.files)
})
$('clear').onclick = () => { files = []; selection() }
$('ship').onclick = () => operation('Uploading files', async (signal, progress) => {
  const count=files.length
  while (files.length) {
    const file = files[0]
    $('working').textContent = `Sending ${count-files.length+1} of ${count} · ${file.name}`
    await mobile.send(file, progress, signal)
    files.shift(); selection()
  }
  notice('Ready for pickup on your laptop.')
  $('outgoing').click()
})
$('cancel').onclick = () => active?.abort()
for (const id of ['incoming','outgoing']) $(id).onclick = () => {
  tab = id
  inboxPollUntil = Date.now() + 120000
  for (const other of ['incoming','outgoing']) $(other).setAttribute('aria-pressed', String(other === id))
  refresh()
}
$('refresh').onclick = () => { inboxPollUntil = Date.now() + 120000; refresh() }
$('agree').onclick = async () => {
  if (pairingBusy) return
  pairingBusy = true
  ++generation
  $('agree').disabled = true
  try { setView(await mobile.confirm($('digits').textContent)); if (paired) await refresh() }
  catch (error) { $('hint').textContent = explain(error); $('agree').disabled = false }
  finally { pairingBusy = false }
}
async function forget() {
  if (active || pairingBusy) return
  pairingBusy = true
  ++generation
  try {
    await mobile.forget()
    invitation = ''
    setView({state:'unlinked'})
    $('hint').textContent = 'Browser keys removed. Unpair on the laptop before creating another invitation.'
  } catch (error) {
    if (paired) notice(explain(error), true)
    else $('hint').textContent = explain(error)
  } finally { pairingBusy = false }
}
$('refuse').onclick = async () => {
  if (pairingBusy) return
  pairingBusy = true
  ++generation
  try {
    await mobile.rejectPairing()
    invitation = ''
    setView({state:'unlinked'})
    $('hint').textContent = 'Pairing cancelled. Create a fresh invitation on your laptop.'
  } catch (error) { $('hint').textContent = explain(error) }
  finally { pairingBusy = false }
}
$('forget').onclick = () => {
  if (active || pairingBusy || !confirm('Remove the keys from this browser? Unpair on your laptop to clear the inbox.')) return
  return forget()
}
$('retry').onclick = initialize
// Keep pairing responsive without repeatedly reading a background inbox.
let checkingPair = false
setInterval(countdown,1000)
setInterval(async () => {
  if (document.hidden || active || pairingBusy || checkingPair || $('pairing').hidden) return
  checkingPair = true
  const version = generation
  try {
    const state = await mobile.status()
    if (version !== generation || $('pairing').hidden) return
    setView(state)
    if (paired) await refresh()
  } catch (error) { if (version === generation) $('hint').textContent = explain(error) }
  finally { checkingPair = false }
}, 3000)
setInterval(async () => {
  if (!document.hidden && !active && paired && !failures && Date.now() < inboxPollUntil) await refresh()
}, 15000)
document.addEventListener('visibilitychange', () => {
  if (document.hidden) clearTimeout(reconnectTimer)
  if (!document.hidden && paired) { inboxPollUntil = Date.now() + 120000; refresh() }
})
window.addEventListener('online', () => { if (!document.hidden && paired) refresh() })
initialize()
