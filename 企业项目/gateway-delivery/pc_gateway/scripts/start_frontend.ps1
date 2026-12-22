param([int]$Port = 5173, [int]$BackendPort = 8000)
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$FrontendDir = Join-Path $Root "pc_gateway\frontend"
$Node = Get-Command node.exe -ErrorAction SilentlyContinue
if (-not $Node) { throw "Node.js is missing. Run scripts\install_customer_prerequisites.ps1 first." }
$ViteEntry = Join-Path $FrontendDir "node_modules\vite\bin\vite.js"
Set-Location $FrontendDir
if (-not (Test-Path -LiteralPath $ViteEntry)) {
    $Pnpm = Get-Command pnpm.cmd -ErrorAction SilentlyContinue
    if (-not $Pnpm) { throw "pnpm is missing. Run scripts\install_customer_prerequisites.ps1 first." }
    & $Pnpm.Source install --frozen-lockfile
    if ($LASTEXITCODE -ne 0) { throw "Frontend dependency installation failed." }
}
$env:GW_BACKEND_PORT = [string]$BackendPort
& $Node.Source $ViteEntry --host 127.0.0.1 --port $Port --strictPort
exit $LASTEXITCODE
