param(
    [string]$Uv4Path = "",
    [string]$ProjectPath = "CubeMX\MDK-ARM\ExplorerF407V2.uvprojx",
    [string]$Target = "ExplorerF407V2",
    [string]$LogDir = "build\keil",
    [switch]$Rebuild
)
$ErrorActionPreference = "Stop"
$Root = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
if (-not $Uv4Path) {
    $Command = Get-Command UV4.exe -ErrorAction SilentlyContinue
    if ($Command) { $Uv4Path = $Command.Source }
    foreach ($candidate in @("C:\Keil_v5\UV4\UV4.exe", "D:\keil5\UV4\UV4.exe", "C:\Keil\UV4\UV4.exe")) {
        if (-not $Uv4Path -and (Test-Path -LiteralPath $candidate)) { $Uv4Path = $candidate }
    }
}
if (-not $Uv4Path -or -not (Test-Path -LiteralPath $Uv4Path)) { throw "Keil UV4.exe not found. Pass -Uv4Path with your Keil installation path." }
$Project = Join-Path $Root $ProjectPath
if (-not (Test-Path -LiteralPath $Project)) { throw "Project not found: $Project" }
$Logs = Join-Path $Root $LogDir
New-Item -ItemType Directory -Force -Path $Logs | Out-Null
$Log = Join-Path $Logs ("{0}-{1}.log" -f $Target,(Get-Date -Format 'yyyyMMdd-HHmmss'))
$Action = if ($Rebuild) { '-r' } else { '-b' }
$arguments = @($Action, ('"{0}"' -f $Project), '-t', ('"{0}"' -f $Target), '-o', ('"{0}"' -f $Log))
$Process = Start-Process -FilePath $Uv4Path -ArgumentList $arguments -Wait -PassThru -WindowStyle Hidden
if (Test-Path -LiteralPath $Log) { Get-Content -LiteralPath $Log }
Write-Host "[build] Log: $Log"
if ($Process.ExitCode -ge 2) { throw "Keil build failed with exit code $($Process.ExitCode)." }
if (-not (Test-Path -LiteralPath $Log)) { throw "Keil did not produce a build log." }
