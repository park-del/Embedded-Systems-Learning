param([int]$Port = 8000)
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Python = & (Join-Path $PSScriptRoot "ensure_python.ps1")
& $Python (Join-Path $Root "pc_gateway\backend\seed_delivery.py")
if ($LASTEXITCODE -ne 0) { throw "Delivery firmware initialization failed." }
Set-Location (Join-Path $Root "pc_gateway\backend")
$env:GW_HTTP_BASE_URL = "http://127.0.0.1:$Port"
& $Python -m uvicorn app.main:app --host 127.0.0.1 --port $Port --reload
exit $LASTEXITCODE
