$ErrorActionPreference = "Stop"
$Root = Resolve-Path (Join-Path $PSScriptRoot "..\..")
$Python = & (Join-Path $PSScriptRoot "ensure_python.ps1")
Set-Location $Root
& $Python .\pc_gateway\tools\mock_device.py --host 127.0.0.1 --port 1883 --device-id F407_1
