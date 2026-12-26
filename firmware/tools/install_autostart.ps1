# Registers CYD Desk USB auto-connect in Windows Startup so plugging in the board connects automatically.
param([switch]$Remove)
$ErrorActionPreference = "Stop"
$StartupDir = [Environment]::GetFolderPath("Startup")
$LinkPath = Join-Path $StartupDir "CYD-Desk-USB.lnk"
if ($Remove) {
    if (Test-Path $LinkPath) { Remove-Item $LinkPath -Force; Write-Host "Removed $LinkPath" }
    else { Write-Host "Not installed." }
    exit 0
}
$ScriptPath = Join-Path $PSScriptRoot "start_cyd_desk.ps1"
$Wsh = New-Object -ComObject WScript.Shell
$Sc = $Wsh.CreateShortcut($LinkPath)
$Sc.TargetPath = "powershell.exe"
$Sc.Arguments = "-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File `"$ScriptPath`""
$Sc.WorkingDirectory = $PSScriptRoot
$Sc.Description = "CYD Desk USB-Serial auto-connect bridge"
$Sc.Save()
Write-Host "Installed auto-start shortcut: $LinkPath"
Write-Host "Uninstall anytime with: .\install_autostart.ps1 -Remove"
