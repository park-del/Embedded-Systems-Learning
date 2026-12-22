$ErrorActionPreference = "Stop"

$RuleName = "STM32 MQTT Broker 1883"
$Existing = Get-NetFirewallRule -DisplayName $RuleName -ErrorAction SilentlyContinue

if ($Existing) {
    Set-NetFirewallRule -DisplayName $RuleName -Enabled True -Direction Inbound -Action Allow -Profile Any
    Write-Host "[firewall] updated existing rule: $RuleName"
} else {
    New-NetFirewallRule `
        -DisplayName $RuleName `
        -Direction Inbound `
        -Action Allow `
        -Protocol TCP `
        -LocalPort 1883 `
        -Profile Any | Out-Null
    Write-Host "[firewall] added rule: $RuleName"
}

Get-NetFirewallRule -DisplayName $RuleName | Format-List DisplayName,Enabled,Direction,Action,Profile
