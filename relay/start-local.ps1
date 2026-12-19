param([switch]$AndroidUsb)
$ErrorActionPreference = 'Stop'
$node = (Get-Command node.exe -CommandType Application).Source
if ([int](& $node -p 'process.versions.node.split(".")[0]') -lt 24) {
    throw 'Install Node.js 24 or later for the local SQLite relay.'
}
$state = Join-Path $env:LOCALAPPDATA 'Perch\Accountless\local'
& (Join-Path $PSScriptRoot 'PerchSetup.exe') --local
if ($LASTEXITCODE) { throw 'Could not configure the local profile.' }
$forwarded = $false
try {
    if ($AndroidUsb) {
        $adb = Join-Path $env:LOCALAPPDATA 'Android\Sdk\platform-tools\adb.exe'
        if (!(Test-Path -LiteralPath $adb)) { $adb = (Get-Command adb.exe -CommandType Application).Source }
        & $adb -d reverse --no-rebind tcp:47831 tcp:47831
        if ($LASTEXITCODE) { throw 'Check the USB connection, device authorization and port 47831.' }
        $forwarded = $true
        Write-Host 'USB forwarding is active for this session. Keep the cable connected.'
    }
    Write-Host 'Open Perch.exe from this folder, then select Transfer. Use Ctrl+C here to stop the relay.'
    & $node (Join-Path $PSScriptRoot 'relay\local.mjs') --dir $state
    if ($LASTEXITCODE) { throw 'Local relay exited with an error.' }
} finally {
    if ($forwarded) { & $adb -d reverse --remove tcp:47831 }
}
