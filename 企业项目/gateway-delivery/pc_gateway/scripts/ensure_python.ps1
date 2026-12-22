param([switch]$SkipDependencies)
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$Python = Join-Path $Root "pc_gateway\.venv\Scripts\python.exe"
if (-not (Test-Path -LiteralPath $Python)) {
    $Base = Get-Command python.exe -ErrorAction SilentlyContinue
    if ($Base) { & $Base.Source -m venv (Join-Path $Root "pc_gateway\.venv") }
    else {
        $Launcher = Get-Command py.exe -ErrorAction SilentlyContinue
        if (-not $Launcher) { throw "Python is missing. Run scripts\install_customer_prerequisites.ps1 first." }
        & $Launcher.Source -3 -m venv (Join-Path $Root "pc_gateway\.venv")
    }
    if ($LASTEXITCODE -ne 0 -or -not (Test-Path -LiteralPath $Python)) { throw "Could not create project Python environment." }
}
if (-not $SkipDependencies) {
    & $Python -c "import fastapi, uvicorn, paho.mqtt.client, multipart, serial" 2>$null
    if ($LASTEXITCODE -ne 0) {
        Write-Host "[setup] Installing backend dependencies into project .venv ..."
        & $Python -m pip install -r (Join-Path $Root "pc_gateway\backend\requirements.txt")
        if ($LASTEXITCODE -ne 0) { throw "Backend dependencies could not be installed. Check network/pip and retry." }
    }
}
Write-Output $Python
