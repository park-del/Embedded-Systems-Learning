param(
    [switch]$NoBrowser
)

$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..\..")).Path
$GatewayRoot = Join-Path $Root "pc_gateway"
$LogDir = Join-Path $GatewayRoot "logs"
$BackendPort = 0
$FrontendPort = 0

New-Item -ItemType Directory -Force -Path $LogDir | Out-Null

function Test-TcpPort {
    param([int]$Port)

    return [bool]([System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners() | Where-Object { $_.Port -eq $Port } | Select-Object -First 1)
}

function Test-HttpUrl {
    param([string]$Url)

    try {
        $response = Invoke-WebRequest $Url -UseBasicParsing -TimeoutSec 2
        return ($response.StatusCode -ge 200 -and $response.StatusCode -lt 500)
    } catch {
        return $false
    }
}

function Test-CorrectBackend {
    param([int]$Port)

    try {
        $health = Invoke-RestMethod "http://127.0.0.1:$Port/api/health" -TimeoutSec 2
        $reportedRoot = [System.IO.Path]::GetFullPath([string]$health.project_root).TrimEnd('\')
        return [string]::Equals($reportedRoot, $Root.TrimEnd('\'),
            [System.StringComparison]::OrdinalIgnoreCase)
    } catch {
        return $false
    }
}

function Test-CorrectFrontend {
    param([int]$Port)

    try {
        $marker = Invoke-RestMethod "http://127.0.0.1:$Port/gateway-project.json" -TimeoutSec 2
        $health = Invoke-RestMethod "http://127.0.0.1:$Port/api/health" -TimeoutSec 2
        $reportedRoot = [System.IO.Path]::GetFullPath([string]$health.project_root).TrimEnd('\')
        return (([string]$marker.project -eq "G_RTOS") -and
            [string]::Equals($reportedRoot, $Root.TrimEnd('\'),
                [System.StringComparison]::OrdinalIgnoreCase))
    } catch {
        return $false
    }
}

function Start-GatewayComponent {
    param(
        [string]$Name,
        [string]$ScriptPath,
        [string[]]$ScriptArguments = @()
    )

    $stdout = Join-Path $LogDir "$Name.log"
    $stderr = Join-Path $LogDir "$Name.error.log"
    Write-Host "[Gateway] Starting $Name ..."
    $arguments = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $ScriptPath) + $ScriptArguments
    Start-Process powershell.exe `
        -WindowStyle Hidden `
        -ArgumentList (($arguments | ForEach-Object { '"{0}"' -f $_ }) -join " ") `
        -RedirectStandardOutput $stdout `
        -RedirectStandardError $stderr | Out-Null
}

function Wait-ForCondition {
    param(
        [scriptblock]$Condition,
        [int]$TimeoutSeconds,
        [string]$Name
    )

    $deadline = (Get-Date).AddSeconds($TimeoutSeconds)
    do {
        if (& $Condition) {
            Write-Host "[Gateway] $Name ready."
            return $true
        }
        Start-Sleep -Milliseconds 500
    } while ((Get-Date) -lt $deadline)

    Write-Host "[Gateway] ERROR: $Name failed to become ready within $TimeoutSeconds seconds." -ForegroundColor Red
    return $false
}

Write-Host "=============================================="
Write-Host " STM32F407 Industrial Gateway - Local Console"
Write-Host "=============================================="
Write-Host "[Gateway] Project: $Root"
Write-Host "[Gateway] Logs:    $LogDir"

if (Test-TcpPort 1883) {
    $lan = @([System.Net.NetworkInformation.IPGlobalProperties]::GetIPGlobalProperties().GetActiveTcpListeners() | Where-Object { $_.Port -eq 1883 -and $_.AddressFamily -eq [System.Net.Sockets.AddressFamily]::InterNetwork -and -not [System.Net.IPAddress]::IsLoopback($_.Address) })
    if ($lan.Count -eq 0) { throw "MQTT only listens on localhost/IPv6. Start Mosquitto with listener 1883 0.0.0.0 and allow TCP 1883 in the firewall." }
    Write-Host "[Gateway] MQTT LAN listener is available on 1883."
} else {
    Start-GatewayComponent "mqtt" (Join-Path $GatewayRoot "scripts\start_mqtt_broker.ps1")
    if (-not (Wait-ForCondition { Test-TcpPort 1883 } 180 "MQTT broker")) {
        Write-Host "[Gateway] Check: $LogDir\mqtt.error.log"
        exit 1
    }
}

foreach ($port in 8000..8009) {
    if (Test-CorrectBackend $port) {
        $BackendPort = $port
        break
    }
}
if ($BackendPort -ne 0) {
    Write-Host "[Gateway] Correct FastAPI backend already running on $BackendPort."
} else {
    foreach ($port in 8000..8009) {
        if (-not (Test-TcpPort $port)) {
            $BackendPort = $port
            break
        }
    }
    if ($BackendPort -eq 0) {
        Write-Host "[Gateway] ERROR: no free backend port in 8000..8009." -ForegroundColor Red
        exit 1
    }
    Start-GatewayComponent "backend" (Join-Path $GatewayRoot "scripts\start_backend.ps1") `
        @("-Port", [string]$BackendPort)
    if (-not (Wait-ForCondition { Test-CorrectBackend $BackendPort } 180 "FastAPI backend")) {
        Write-Host "[Gateway] Check: $LogDir\backend.error.log"
        exit 1
    }
}
$BackendHealthUrl = "http://127.0.0.1:$BackendPort/api/health"

foreach ($port in 5173..5182) {
    if (Test-CorrectFrontend $port) {
        $FrontendPort = $port
        break
    }
}
if ($FrontendPort -ne 0) {
    Write-Host "[Gateway] Correct Vue frontend already running on $FrontendPort."
} else {
    foreach ($port in 5173..5182) {
        if (-not (Test-TcpPort $port)) {
            $FrontendPort = $port
            break
        }
    }
    if ($FrontendPort -eq 0) {
        Write-Host "[Gateway] ERROR: no free frontend port in 5173..5182." -ForegroundColor Red
        exit 1
    }
    Start-GatewayComponent "frontend" (Join-Path $GatewayRoot "scripts\start_frontend.ps1") `
        @("-Port", [string]$FrontendPort, "-BackendPort", [string]$BackendPort)
    if (-not (Wait-ForCondition { Test-CorrectFrontend $FrontendPort } 240 "Vue frontend")) {
        Write-Host "[Gateway] Check: $LogDir\frontend.error.log"
        exit 1
    }
}
$FrontendUrl = "http://127.0.0.1:$FrontendPort/"

Write-Host "[Gateway] All required services are ready." -ForegroundColor Green
Write-Host "[Gateway] Dashboard: $FrontendUrl"
Write-Host "[Gateway] API:       http://127.0.0.1:$BackendPort/docs"

if (-not $NoBrowser) {
    Start-Process $FrontendUrl
}

