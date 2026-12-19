# Perch private relay

This build pairs one laptop with one phone. The local relay listens only on 127.0.0.1 port 47831. It requires Node.js 24 or newer. Running it does not publish your inbox.

## Pair an Android phone over USB

1. Finish any timer or staged transfers and exit the running Perch widget from the tray. Only one widget can run at a time.
2. Connect a trusted Android phone with a data cable. Use Android SDK Platform Tools and authorize USB debugging only for your own PC. This grants debugging access to the PC. Disable debugging after testing.
3. Double-click **Start Android.cmd** in the extracted Perch-accountless folder to start the relay and widget. Keep the console and USB connection open. The launcher uses a temporary port forward. It does not add a firewall rule. For a relay-only session run `.\start-local.ps1 -AndroidUsb` in PowerShell and open Perch.exe separately.
4. In the widget, choose **Transfer → Create invitation**. Scan the QR with the phone and open it in a regular Chrome tab. Keep the QR private. It contains your encryption key. Check all six digits on both screens before confirming on both. If they differ, cancel and create a new invitation.
5. Bookmark the clean address `http://127.0.0.1:47831/` in the same browser. To test delayed pickup, send a file, exit the widget and open the bookmark. Send a reply and reopen the widget. The laptop saves received files under Downloads\Perch.
6. Press Ctrl+C to stop the server. Disconnect USB and turn off USB debugging when finished. Restart the same script to reconnect. The pairing and queued files survive restarts. **Unpair and clear** on the PC revokes phone access and removes the queue. Clearing browser data loses the phone keys. Pair again from the PC if that happens.

The phone needs the USB forward to reach this private copy. A running relay is required for uploads and downloads. Files already uploaded remain available for 24 hours, including time the relay is off. With the PC powered off this local setup cannot accept a new upload. For independent access both devices need a separately running, reachable private HTTPS relay.

## Manual startup

Run these commands from the package folder in PowerShell. Skip the adb command for a PC-only test with a second browser. No administrator rights or Windows Security exclusions are required.

```powershell
.\PerchSetup.exe --local
& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" -d reverse --no-rebind tcp:47831 tcp:47831
node .\relay\local.mjs --dir "$env:LOCALAPPDATA\Perch\Accountless\local"
```

After Ctrl+C, remove a manually created USB forward with `& "$env:LOCALAPPDATA\Android\Sdk\platform-tools\adb.exe" -d reverse --remove tcp:47831`. Use `.\PerchSetup.exe --check` in another terminal while the relay runs to verify PC enrollment.

## Connection and pickup

The phone shows a countdown while pairing. Cancel pairing on the phone to release a pending invitation on the laptop. If the relay disconnects, the open inbox retries while the page is visible. A short interruption can retry a chunk twice using its original encrypted bytes. A longer outage can still require sending the file again.

If the last reply goes missing, check **Sent** before resending. Perch leaves a completed file available for pickup even if the sender missed that reply. If a filename fails verification, only that file is blocked. Remove its inbox copy and ask for a resend.

## Limits and trust

Each file can be up to 250 MiB. The inbox holds 500 MiB or 128 files, with a daily limit of 1 GiB or 500 uploads. Reservations count toward daily usage. Select several files in Windows, drag them into Transfer, or use **Send all** on the shelf. The phone supports selecting, adding, dropping and pasting files. Review the selection before sending. Completed files stay in the inbox if a later file fails. Browsers with a save picker write verified chunks directly. Other browsers assemble a download in memory, so very large files may need more free memory.

The QR invitation is single-use and expires after two minutes. A second two-minute window allows comparison. The phone stores non-exportable Web Crypto keys in IndexedDB. Windows protects device state with DPAPI under %LOCALAPPDATA%\Perch\Accountless. Keep this folder private and use a trusted computer and browser. The PC relay has the same Windows user privileges as the widget.

Clients encrypt filenames and chunks with AES-GCM before upload. The service sees file sizes, timestamps, device identifiers and traffic. A server able to replace the phone page could access data in the browser. Only use a trusted host. Keep QR screenshots, request headers and bodies out of logs. Encrypted records expire logically at 24 hours. Physical cleanup runs when the service is active.

## Separate private hosting

The ESM worker in relay/accountless/server/index.js contains the phone page and API. For a separate private HTTPS origin use a dedicated private R2 bucket bound as BUCKET and configure an hourly scheduled trigger. Restrict network access to the paired devices' trusted network or VPN. Keep public routes, preview URLs and request logging disabled. The in-memory request limiter is per instance. Use host-side rate limits as well.

Run `.\PerchSetup.exe https://your-private-host` with the actual bare origin. Configure PERCH_BOOTSTRAP_HASH on that worker with the printed digest and run `.\PerchSetup.exe --check`. Leave optional PERCH_RECOVERY_HASH unset unless you have a secure recovery process. Never reuse another deployment’s bucket. Start the widget and pair again on this origin. Running the local script switches back to the independent local profile. This package does not deploy a hosted service.

To rebuild from the source workspace, run `.\build.ps1 -Test`. The worker source is in relay. Its build writes accountless/server/index.js.
