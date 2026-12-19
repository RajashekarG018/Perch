param([switch]$Test, [string]$Compiler = 'clang++.exe')
$ErrorActionPreference = 'Stop'
Push-Location $PSScriptRoot
try {
    $cc = (Get-Command $Compiler -CommandType Application -ErrorAction Stop).Source
    New-Item -ItemType Directory -Force build | Out-Null
    $out = 'release/Perch-accountless'
    New-Item -ItemType Directory -Force $out | Out-Null
    Copy-Item -LiteralPath 'THIRD-PARTY-NOTICES.txt','LICENSE' -Destination $out
    $flags = @('-std=c++20','-DUNICODE','-D_UNICODE','-DNOMINMAX','-D_WIN32_WINNT=0x0A00','-Os','-static')
    function Invoke-Compiler {
        & $cc @flags @args
        if ($LASTEXITCODE) { throw 'Perch build failed.' }
    }
    $common = @('-lwinhttp','-lbcrypt','-lcrypt32')
    Invoke-Compiler -c clients/transfer.cpp -o build/transfer.o
    $flags += '-s'
    Invoke-Compiler -municode -mwindows desktop/shell.cpp desktop/app.cpp desktop/shelf.cpp desktop/note.cpp vendor/qr/qrcodegen.cpp build/transfer.o @common -lole32 -lshell32 -lcomdlg32 -luuid -lgdiplus -lcomctl32 -ldwmapi -lpsapi -lgdi32 -ladvapi32 -lwinmm -o "$out/Perch.exe"
    Invoke-Compiler -municode desktop/setup.cpp build/transfer.o @common -o "$out/PerchSetup.exe"
    Push-Location relay
    try {
        node scripts/build.mjs
        if ($LASTEXITCODE) { throw 'Worker build failed.' }
        node scripts/validate-artifact.mjs
        if ($LASTEXITCODE) { throw 'Worker validation failed.' }
    } finally { Pop-Location }
    New-Item -ItemType Directory -Force "$out/relay/accountless/server" | Out-Null
    Copy-Item -LiteralPath relay/local.mjs,relay/android.mjs -Destination "$out/relay"
    '{"private":true,"type":"module"}' | Set-Content -LiteralPath "$out/relay/package.json" -Encoding ascii
    Copy-Item -LiteralPath relay/accountless/server/index.js -Destination "$out/relay/accountless/server"
    Copy-Item -LiteralPath relay/README.md,relay/start-local.ps1,'relay/Start Android.cmd' -Destination $out
    if ($Test) {
        Invoke-Compiler tests/appearance.cpp desktop/shelf.cpp desktop/note.cpp vendor/qr/qrcodegen.cpp build/transfer.o @common -lole32 -lshell32 -lcomdlg32 -luuid -lgdiplus -lgdi32 -o build/appearance.exe
        & ./build/appearance.exe
        if ($LASTEXITCODE) { throw 'Appearance checks failed.' }
        Invoke-Compiler tests/note.cpp desktop/note.cpp -o build/note-test.exe
        & ./build/note-test.exe
        if ($LASTEXITCODE) { throw 'Note tests failed.' }
        Invoke-Compiler -DPERCH_LOOPBACK_TEST tests/interop.cpp clients/transfer.cpp @common -o build/interop.exe
        node tests/interop.mjs
        if ($LASTEXITCODE) { throw 'Native interoperability test failed.' }
        Push-Location relay
        try {
            node --test
            if ($LASTEXITCODE) { throw 'Relay tests failed.' }
        } finally { Pop-Location }
    }
} finally { Pop-Location }
