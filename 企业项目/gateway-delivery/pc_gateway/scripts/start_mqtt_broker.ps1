$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$listeners = @([System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners() |
    Where-Object { $_.Port -eq 1883 })
if ($listeners.Count -gt 0) {
    $lan = @($listeners | Where-Object { $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork -and
        -not [System.Net.IPAddress]::IsLoopback($_.Address) })
    if ($lan.Count -eq 0) { throw "Port 1883 only has a loopback/IPv6 listener. Configure Mosquitto listener 1883 0.0.0.0; do not keep a localhost-only broker." }
    Write-Host "[mqtt] LAN listener is already available on 1883."
    exit 0
}
$Mosquitto = Get-Command mosquitto.exe -ErrorAction SilentlyContinue
$BrokerExe = if ($Mosquitto) { $Mosquitto.Source } else { $null }
if (-not $BrokerExe) {
    foreach ($candidate in @("$env:ProgramFiles\mosquitto\mosquitto.exe", "${env:ProgramFiles(x86)}\mosquitto\mosquitto.exe")) {
        if (Test-Path -LiteralPath $candidate) { $BrokerExe = $candidate; break }
    }
}
New-Item -ItemType Directory -Force -Path (Join-Path $Root "pc_gateway\data\mosquitto") | Out-Null
Set-Location $Root
if ($BrokerExe) {
    Write-Host "[mqtt] Starting Mosquitto with project LAN configuration."
    & $BrokerExe -c (Join-Path $Root "pc_gateway\mosquitto\mosquitto.conf")
    exit $LASTEXITCODE
}
if ($env:GW_LOCAL_PYTHON -and (Test-Path -LiteralPath $env:GW_LOCAL_PYTHON -PathType Leaf)) {
    $Python = $env:GW_LOCAL_PYTHON
} else {
    $Python = & (Join-Path $PSScriptRoot "ensure_python.ps1") -SkipDependencies
}
& $Python -c "import importlib.util, sys; sys.exit(importlib.util.find_spec('amqtt') is None)"
if ($LASTEXITCODE -ne 0) {
    Write-Host "[mqtt] Mosquitto not found; installing project-local amqtt fallback ..."
    & $Python -m pip install amqtt
    if ($LASTEXITCODE -ne 0) { throw "MQTT broker dependency installation failed." }
}
$Amqtt = Join-Path (Split-Path -Parent $Python) "amqtt.exe"
& $Amqtt -c (Join-Path $Root "pc_gateway\mqtt_broker.yml")
exit $LASTEXITCODE
