# Run in PowerShell **as Administrator**:
#   powershell -ExecutionPolicy Bypass -File .\setup-windows.ps1 -Distro Ubuntu
param([string]$Distro = "Ubuntu")
$ErrorActionPreference = "Stop"

# 1. Plugged in: never sleep or hibernate, closing the lid does nothing
powercfg /change standby-timeout-ac 0
powercfg /change hibernate-timeout-ac 0
powercfg /change monitor-timeout-ac 1
powercfg /setacvalueindex SCHEME_CURRENT SUB_BUTTONS LIDACTION 0
powercfg /setactive SCHEME_CURRENT

# 2. Stop WSL shutting the distro down when no terminal is open
$cfg = "$env:USERPROFILE\.wslconfig"
if (Test-Path $cfg) {
    Write-Warning "$cfg already exists. Add the lines from deploy\windows\wslconfig to it yourself."
} else {
    Copy-Item "$PSScriptRoot\wslconfig" $cfg
}

# 3. Start WSL at boot and keep one process alive inside it
$action = New-ScheduledTaskAction -Execute "wsl.exe" -Argument "-d $Distro --exec sleep infinity"
$triggers = @((New-ScheduledTaskTrigger -AtStartup), (New-ScheduledTaskTrigger -AtLogOn))
$settings = New-ScheduledTaskSettingsSet -ExecutionTimeLimit ([TimeSpan]::Zero) -RestartCount 10 `
    -RestartInterval (New-TimeSpan -Minutes 1) -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries `
    -StartWhenAvailable -MultipleInstances IgnoreNew
$cred = Get-Credential -UserName "$env:USERDOMAIN\$env:USERNAME" `
    -Message "Windows password (for a Microsoft account, the account password, not the PIN)"
Register-ScheduledTask -TaskName "inferno-wsl-keepalive" -Action $action -Trigger $triggers -Settings $settings `
    -User $cred.UserName -Password $cred.GetNetworkCredential().Password -Force | Out-Null
Start-ScheduledTask -TaskName "inferno-wsl-keepalive"
Write-Host "Done. Run 'wsl --shutdown', then 'Start-ScheduledTask inferno-wsl-keepalive'."
