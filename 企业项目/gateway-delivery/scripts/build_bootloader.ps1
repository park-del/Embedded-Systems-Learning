param([string]$Uv4Path = "", [switch]$Rebuild)
& (Join-Path $PSScriptRoot "build_keil.ps1") -Uv4Path $Uv4Path -ProjectPath "CubeMX\MDK-ARM\Bootloader.uvprojx" -Target "Bootloader" -Rebuild:$Rebuild
exit $LASTEXITCODE
