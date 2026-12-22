param([switch]$NoBrowser)
& (Join-Path $PSScriptRoot "start_dashboard.ps1") -NoBrowser:$NoBrowser
exit $LASTEXITCODE
