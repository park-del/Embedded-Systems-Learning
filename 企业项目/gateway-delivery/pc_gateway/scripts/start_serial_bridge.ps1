$ErrorActionPreference = "Stop"
$Root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
$Python = & (Join-Path $PSScriptRoot "ensure_python.ps1")

Write-Host "[serial-bridge] python: $Python"

function Test-PythonModule {
    param(
        [string]$ModuleName
    )

    & $Python -c "import importlib.util, sys; sys.exit(0 if importlib.util.find_spec('$ModuleName') else 1)" 2>$null
    return ($LASTEXITCODE -eq 0)
}

if (-not (Test-PythonModule "serial")) {
    Write-Host "[serial-bridge] pyserial is missing, installing dependencies from $Requirements ..."
    & $Python -m pip install -r $Requirements
    if ($LASTEXITCODE -ne 0) {
        Write-Error "[serial-bridge] dependency installation failed. Please check Python/pip environment."
        exit 1
    }
}

if (-not (Test-PythonModule "serial")) {
    Write-Error "[serial-bridge] pyserial is still unavailable after installation."
    exit 1
}

$BackendUrl = "http://127.0.0.1:8000/api/health"
$BackendReady = $false
try {
    Invoke-RestMethod $BackendUrl -TimeoutSec 1 | Out-Null
    $BackendReady = $true
} catch {
    $BackendReady = $false
}

if (-not $BackendReady) {
    Write-Host "[serial-bridge] FastAPI backend is not running, starting it now..."
    Start-Process powershell -ArgumentList "-NoExit", "-ExecutionPolicy", "Bypass", "-File", (Join-Path $Root "pc_gateway\scripts\start_backend.ps1")
    $Deadline = (Get-Date).AddSeconds(20)
    while ((Get-Date) -lt $Deadline) {
        try {
            Invoke-RestMethod $BackendUrl -TimeoutSec 1 | Out-Null
            $BackendReady = $true
            break
        } catch {
            Start-Sleep -Milliseconds 500
        }
    }
}

if (-not $BackendReady) {
    Write-Warning "[serial-bridge] Backend still not ready. Serial monitor will keep running, but webpage will not update until http://127.0.0.1:8000 is available."
}

& $Python (Join-Path $Root "pc_gateway\tools\serial_bridge.py") --port COM17 --baudrate 115200 --backend http://127.0.0.1:8000 --device-id F407_1 --wifi-ssid YOUR_WIFI_SSID
