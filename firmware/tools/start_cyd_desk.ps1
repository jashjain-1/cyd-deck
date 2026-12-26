# One-click plug-and-play launcher: starts kt3hub (if needed) + USB serial auto-bridge.
param([string]$Port = "")
$ErrorActionPreference = "Stop"
$Bridge = Join-Path $PSScriptRoot "usb_bridge.py"
$ArgsList = @("-u", $Bridge)
if ($Port) { $ArgsList += @("--port", $Port) }
python @ArgsList
