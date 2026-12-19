# Perch

Perch is a compact Windows desktop widget for sending files between a laptop and a phone. It also has a five-file shelf, quick notes and a focus timer. The phone opens a browser page and pairs with a QR code. No account is required.

**250 MiB per file · 500 MiB shared inbox · 24-hour pickup**

The included relay runs on the laptop and listens only on loopback. Android connects through USB port forwarding. After an upload completes, the other device can collect it later, even after the widget or relay restarts. Both devices need a connection to the relay when transferring. If the laptop is off, local pickup waits until it is on again.

## Build on Windows

Use PowerShell 7, Node.js 24 or newer, and an x64 [LLVM-MinGW](https://github.com/mstorsjo/llvm-mingw/releases) toolchain with C++20 support. Use the MinGW build of Clang. The QR and JSON libraries are vendored. No npm install is required.

```powershell
git clone https://github.com/RajashekarG018/Perch.git
Set-Location Perch
.\build.ps1 -Test -Compiler 'C:\llvm-mingw\bin\clang++.exe'
```

Replace the compiler path with your installation, or omit `-Compiler` if LLVM-MinGW's `clang++.exe` is on PATH. The Windows package is written to `release\Perch-accountless`.

## Send your first file

1. Install Android SDK Platform Tools. Connect your Android phone with a data cable. Authorize USB debugging only on a computer you trust.
2. Exit any older Perch widget. In the built package double-click **Start Android.cmd**. Keep the console open and the phone connected.
3. Open **Transfer → Create invitation** in Perch. Scan the QR code with the phone and open it in a regular browser tab. Approve only if all six digits match on both devices.
4. Drop files into **Transfer**, select multiple files in the picker, or choose **Send all** on the shelf. Check the selection and press **Send**. From the phone you can choose, drop or paste files, remove individual selections and send the batch.
5. Bookmark the clean phone page after pairing. For later pickups use the same browser. Press **Ctrl+C** in the console to stop the session. Disconnect the cable and disable USB debugging when finished.

For a PC-only test, run `.\start-local.ps1` from the package folder, open `Perch.exe`, and open the invitation in a separate local browser. See [relay setup and limitations](relay/README.md) for manual startup and private HTTPS hosting.

## Privacy and limits

- The QR contains a one-use invitation and an encryption secret. Keep the QR private. Each side confirms the pairing. **Unpair and clear** on Windows removes the queue for both devices.
- File contents and names are encrypted with AES-GCM in the clients. Transfers use 1 MiB chunks. The relay can see sizes, timing and device identifiers. A compromised host can change the phone page, so use a trusted host.
- The phone uses IndexedDB and Web Crypto. Windows uses DPAPI for device state. Do not share browser profiles or the Perch application data directory.
- The inbox accepts up to 128 files. Daily upload reservations are capped at 1 GiB and 500 files. Large downloads stream to disk where the browser offers a save picker. Other browsers may use memory for the entire file.
- Short outages trigger bounded retries. If the final acknowledgement is missing, check **Sent** before sending again. A longer interruption may require restarting the file.

## Development

| Directory | Purpose |
| --- | --- |
| `desktop/` | Windows widget, shelf and device setup |
| `clients/` | Native and browser transfer clients |
| `phone/` | Mobile browser interface |
| `backend/` | Pairing API and encrypted queue |
| `relay/` | SQLite adapter, worker build, launcher and relay tests |
| `tests/` | Windows rendering, notes, interoperability and package checks |

Run the following optional checks from the repository root after building with `-Test`. Stop the local relay before the package check so port 47831 is free.

```powershell
node tests/package.mjs
node tests/interop.mjs --large
```

The large test sends a generated 250 MiB file in each direction, restarts the relay and verifies both SHA-256 digests. It needs temporary disk space. The automated browser client tests use a storage simulation. For an interactive test, run `node tests/preview.mjs` and use the disposable loopback link it prints.

## License

[MIT](LICENSE). See [third-party notices](THIRD-PARTY-NOTICES.txt) for the QR and JSON libraries.
