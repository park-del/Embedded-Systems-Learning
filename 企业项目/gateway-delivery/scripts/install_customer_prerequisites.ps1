#Requires -Version 5.1
<#
.SYNOPSIS
  Install or verify the four Windows command-line prerequisites for the PC gateway.
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\install_customer_prerequisites.ps1
.EXAMPLE
  powershell -NoProfile -ExecutionPolicy Bypass -File .\scripts\install_customer_prerequisites.ps1 -CheckOnly
.NOTES
  Installs tools only. It does not start Mosquitto, modify the broker config,
  install project dependencies, change firewall rules, or touch device firmware.
#>
[CmdletBinding()]
param([switch]$CheckOnly)

$ErrorActionPreference = 'Stop'
$script:Failures = [System.Collections.Generic.List[string]]::new()

function Add-UserPathEntry {
    param([Parameter(Mandatory)][string]$Directory)
    if (-not (Test-Path -LiteralPath $Directory -PathType Container)) { return }
    $normalized = [System.IO.Path]::GetFullPath($Directory).TrimEnd('\')
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    $parts = @($userPath -split ';' | Where-Object { $_ })
    if (-not ($parts | Where-Object { $_.TrimEnd('\') -ieq $normalized })) {
        [Environment]::SetEnvironmentVariable('Path', (($parts + $normalized) -join ';'), 'User')
        Write-Host "Added to user PATH: $normalized"
    }
    if (-not (@($env:Path -split ';') | Where-Object { $_.TrimEnd('\') -ieq $normalized })) {
        $env:Path = "$normalized;$env:Path"
    }
}

function Update-SessionPath {
    $machinePath = [Environment]::GetEnvironmentVariable('Path', 'Machine')
    $userPath = [Environment]::GetEnvironmentVariable('Path', 'User')
    foreach ($part in @(($machinePath + ';' + $userPath) -split ';')) {
        if (-not $part) { continue }
        $expanded = [Environment]::ExpandEnvironmentVariables($part).TrimEnd('\')
        if ((Test-Path -LiteralPath $expanded -PathType Container) -and
            -not (@($env:Path -split ';') | Where-Object { $_.TrimEnd('\') -ieq $expanded })) {
            $env:Path += ";$expanded"
        }
    }
}

function Get-ToolVersion {
    param([string]$Name, [string[]]$Arguments = @('--version'))
    $command = Get-Command $Name -ErrorAction SilentlyContinue
    if (-not $command) { return $null }
    try {
        $output = (& $command.Source @Arguments 2>&1 | Out-String).Trim()
        if ($LASTEXITCODE -ne 0 -or -not $output) { return $null }
        return ($output -split "`r?`n" | Select-Object -First 1)
    } catch { return $null }
}

function Get-MosquittoCommand {
    $command = Get-Command 'mosquitto.exe' -ErrorAction SilentlyContinue
    if ($command) { return $command.Source }
    foreach ($root in @(${env:ProgramFiles}, ${env:ProgramFiles(x86)}, ${env:LOCALAPPDATA})) {
        if (-not $root) { continue }
        $candidate = Join-Path $root 'mosquitto\mosquitto.exe'
        if (Test-Path -LiteralPath $candidate -PathType Leaf) { return $candidate }
    }
    return $null
}

function Test-Mosquitto {
    $executable = Get-MosquittoCommand
    if (-not $executable) { return $false }
    try {
        $result = (& $executable -h 2>&1 | Out-String)
        return ($result -match 'mosquitto version')
    } catch { return $false }
}

function Install-WingetPackage {
    param([Parameter(Mandatory)][string]$PackageId)
    Write-Host "Installing $PackageId ..."
    & winget.exe install --id $PackageId --exact --source winget --accept-source-agreements --accept-package-agreements --no-upgrade
    if ($LASTEXITCODE -ne 0) { throw "winget failed for $PackageId (exit=$LASTEXITCODE)" }
    Update-SessionPath
}

function Run-Step {
    param([string]$Label, [scriptblock]$Action)
    try { & $Action }
    catch {
        $script:Failures.Add("${Label}: $($_.Exception.Message)")
        Write-Warning "${Label}: $($_.Exception.Message)"
    }
}

Update-SessionPath
if (-not $CheckOnly -and -not (Get-Command winget.exe -ErrorAction SilentlyContinue)) {
    throw 'winget is unavailable. Install/update App Installer first; see docs/CUSTOMER_WINDOWS_PREREQUISITES.md.'
}

Run-Step 'Python' {
    $version = Get-ToolVersion 'python.exe'
    $needsInstall = (-not $version) -or ($version -notmatch '^Python 3\.(\d+)\.')
    if (-not $needsInstall) { $needsInstall = [int]$Matches[1] -lt 10 }
    if ($needsInstall -and -not $CheckOnly) {
        Install-WingetPackage 'Python.Python.3.13'
        $version = Get-ToolVersion 'python.exe'
    }
    if ($version -notmatch '^Python 3\.(\d+)\.') { throw 'python --version is unavailable or is a Windows Store alias.' }
    if ([int]$Matches[1] -lt 10) { throw "Python version too old: $version (need 3.10+)." }
    Write-Host "PASS python: $version"
}

Run-Step 'Node.js LTS' {
    $version = Get-ToolVersion 'node.exe'
    $needsInstall = (-not $version) -or ($version -notmatch '^v(\d+)\.')
    if (-not $needsInstall) { $needsInstall = [int]$Matches[1] -lt 20 }
    if ($needsInstall -and -not $CheckOnly) {
        Install-WingetPackage 'OpenJS.NodeJS.LTS'
        $version = Get-ToolVersion 'node.exe'
    }
    if ($version -notmatch '^v(\d+)\.') { throw 'node --version is unavailable.' }
    if ([int]$Matches[1] -lt 20) { throw "Node.js version too old: $version (need 20+)." }
    Write-Host "PASS node: $version (existing installations are not channel-verified)"
}

Run-Step 'pnpm' {
    $version = Get-ToolVersion 'pnpm'
    if (-not $version -and -not $CheckOnly) {
        $npm = Get-Command 'npm.cmd' -ErrorAction SilentlyContinue
        if (-not $npm) { throw 'npm.cmd is unavailable; fix Node.js before installing pnpm.' }
        Write-Host 'Installing pnpm 10 through npm ...'
        & $npm.Source install --global 'pnpm@10'
        if ($LASTEXITCODE -ne 0) { throw "npm install pnpm failed (exit=$LASTEXITCODE)" }
        $prefix = (& $npm.Source prefix --global | Out-String).Trim()
        if ($LASTEXITCODE -eq 0 -and $prefix) { Add-UserPathEntry $prefix }
        Update-SessionPath
        $version = Get-ToolVersion 'pnpm'
    }
    if ($version -notmatch '^\d+\.\d+\.\d+') {
        throw 'pnpm --version failed. Check PATH or PowerShell execution policy; pnpm.cmd may still work.'
    }
    Write-Host "PASS pnpm: $version"
}

Run-Step 'Mosquitto' {
    if (-not (Test-Mosquitto) -and -not $CheckOnly) {
        Install-WingetPackage 'EclipseFoundation.Mosquitto'
    }
    $mosquittoExecutable = Get-MosquittoCommand
    if (-not $mosquittoExecutable -or -not (Test-Mosquitto)) {
        throw 'mosquitto.exe is not found or cannot run.'
    }
    $directory = Split-Path -Parent $mosquittoExecutable
    if (-not $CheckOnly) { Add-UserPathEntry $directory }
    $resolved = Get-Command 'mosquitto.exe' -ErrorAction SilentlyContinue
    if (-not $resolved) { throw "mosquitto is installed at $mosquittoExecutable but is not on PATH." }
    Write-Host "PASS mosquitto: $($resolved.Source)"
}

Write-Host ''
if ($script:Failures.Count -gt 0) {
    Write-Warning ('Prerequisite check failed: ' + ($script:Failures -join ' | '))
    Write-Host 'See docs/CUSTOMER_WINDOWS_PREREQUISITES.md and reopen PowerShell after installers finish.'
    exit 1
}
Write-Host 'All four commands are callable in this PowerShell session.'
Write-Host 'Open a new PowerShell window and run with -CheckOnly to verify persistent PATH.'
