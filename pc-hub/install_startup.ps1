param([switch]$Remove)
$ErrorActionPreference = 'Stop'
$lnk = Join-Path ([Environment]::GetFolderPath('Startup')) 'KT3 Hub.lnk'
$exe = Join-Path $PSScriptRoot 'target\release\kt3hub.exe'
if ($Remove) {
    Remove-Item $lnk -Force -ErrorAction SilentlyContinue
    Write-Host "Removed Startup shortcut: $lnk"
    exit 0
}
if (-not (Test-Path $exe)) { throw "Missing $exe - build with cargo build --release first" }
$ws = New-Object -ComObject WScript.Shell
$sc = $ws.CreateShortcut($lnk)
$sc.TargetPath = 'powershell.exe'
$sc.Arguments = "-NoProfile -WindowStyle Hidden -Command `"Start-Process -FilePath '$exe' -WindowStyle Hidden`""
$sc.WorkingDirectory = $PSScriptRoot
$sc.WindowStyle = 7
$sc.Save()
Write-Host "Installed Windows Startup shortcut: $lnk -> $exe"
