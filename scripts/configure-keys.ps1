# Run from the Inferno project folder in PowerShell 7+.
$ErrorActionPreference = "Stop"
if (-not (Test-Path ".env")) { Copy-Item ".env.example" ".env" }

function Set-EnvValue([string]$Name, [string]$Value) {
    $lines = if (Test-Path ".env") { @(Get-Content ".env") } else { @() }
    $prefix = "$Name="
    $out = [System.Collections.Generic.List[string]]::new()
    $found = $false
    foreach ($line in $lines) {
        if ($line.StartsWith($prefix)) {
            if (-not $found) { $out.Add("$prefix$Value"); $found = $true }
        } else { $out.Add($line) }
    }
    if (-not $found) { $out.Add("$prefix$Value") }
    [System.IO.File]::WriteAllLines((Join-Path (Get-Location) ".env"), $out)
}

function Read-SecretText([string]$Prompt) {
    $secure = Read-Host $Prompt -AsSecureString
    $ptr = [Runtime.InteropServices.Marshal]::SecureStringToBSTR($secure)
    try { return [Runtime.InteropServices.Marshal]::PtrToStringBSTR($ptr) }
    finally { [Runtime.InteropServices.Marshal]::ZeroFreeBSTR($ptr) }
}

$openrouter = Read-SecretText "OpenRouter API key (required)"
if ([string]::IsNullOrWhiteSpace($openrouter)) { throw "OpenRouter key cannot be empty." }
Set-EnvValue "OPENROUTER_API_KEY" $openrouter
$openrouter = $null

$tavily = Read-SecretText "Tavily API key (optional; blank keeps current)"
if (-not [string]::IsNullOrWhiteSpace($tavily)) { Set-EnvValue "TAVILY_API_KEY" $tavily }
$tavily = $null

$paid = Read-Host "Enable paid OpenRouter models (can incur charges)? Type YES"
if ($paid -ceq "YES") {
    Set-EnvValue "ALLOW_PAID_MODELS" "true"
    $fast = Read-Host "Fast OpenRouter model ID [openrouter/free]"
    $deep = Read-Host "Deep OpenRouter model ID [openrouter/free]"
    if ($fast) { Set-EnvValue "LLM_MODEL_FAST" $fast }
    if ($deep) { Set-EnvValue "LLM_MODEL_DEEP" $deep }
} else {
    Set-EnvValue "ALLOW_PAID_MODELS" "false"
    Set-EnvValue "LLM_MODEL_FAST" "openrouter/free"
    Set-EnvValue "LLM_MODEL_DEEP" "openrouter/free"
}
Write-Host "Keys saved to .env. Do not commit or share this file."
Write-Host "If Inferno runs in WSL, run inside WSL: sudo systemctl restart hp-context-server hp-context-device"
