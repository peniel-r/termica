# ghe-usage-poll.ps1 - Poll GitHub Enterprise / GitHub.com Copilot usage & budget
# and write a non-sensitive JSON snapshot for Termica's `copilot_usage.lua` HUD.
#
# Examples:
#   # One-shot check against aptv.ghe.com:
#   pwsh -NoProfile -File integrations/copilot/ghe-usage-poll.ps1 -HostName aptv.ghe.com -Once
#
#   # Background loop (every 5 minutes):
#   pwsh -NoProfile -File integrations/copilot/ghe-usage-poll.ps1 -HostName aptv.ghe.com -IntervalSeconds 300
#
# Auth resolution (no secrets are ever written to disk or printed):
#   1. $env:GH_TOKEN or $env:GITHUB_TOKEN
#   2. `gh auth token --hostname <HostName>` (run: gh auth login --hostname aptv.ghe.com)
#   3. Local Copilot OAuth token in %LOCALAPPDATA%\github-copilot\apps.json or hosts.json

param(
    [string]$HostName = $(if ($env:TERMICA_GHE_HOST) { $env:TERMICA_GHE_HOST } else { "aptv.ghe.com" }),
    [int]$IntervalSeconds = 300,
    [switch]$Once,
    [string]$OutFile = $(if ($env:APPDATA) { Join-Path $env:APPDATA "termica\integrations\copilot\copilot-usage.json" } elseif ($env:XDG_CONFIG_HOME) { Join-Path $env:XDG_CONFIG_HOME "termica\integrations\copilot\copilot-usage.json" } else { Join-Path $(if ($env:USERPROFILE) { $env:USERPROFILE } else { $HOME }) ".config\termica\integrations\copilot\copilot-usage.json" }),
    [string]$TestJson = ""
)

Set-StrictMode -Version Latest
$ErrorActionPreference = "Stop"

function Resolve-CopilotToken {
    param([string]$TargetHost)

    if ($env:GH_TOKEN) { return $env:GH_TOKEN.Trim() }
    if ($env:GITHUB_TOKEN) { return $env:GITHUB_TOKEN.Trim() }

    if (Get-Command gh -ErrorAction SilentlyContinue) {
        try {
            $tok = & gh auth token --hostname $TargetHost 2>$null
            if ($LASTEXITCODE -eq 0 -and $tok) { return ($tok | Select-Object -First 1).Trim() }
        } catch { }
    }

    $candidates = @()
    if ($env:LOCALAPPDATA) {
        $candidates += Join-Path $env:LOCALAPPDATA "github-copilot\apps.json"
        $candidates += Join-Path $env:LOCALAPPDATA "github-copilot\hosts.json"
    }
    if ($HOME) {
        $candidates += Join-Path $HOME ".config\github-copilot\apps.json"
        $candidates += Join-Path $HOME ".config\github-copilot\hosts.json"
    }

    foreach ($path in $candidates) {
        if (-not (Test-Path -LiteralPath $path)) { continue }
        try {
            $json = Get-Content -LiteralPath $path -Raw | ConvertFrom-Json
            foreach ($prop in $json.PSObject.Properties) {
                if ($prop.Name -like "*$TargetHost*" -and $prop.Value.oauth_token) {
                    return [string]$prop.Value.oauth_token
                }
            }
            foreach ($prop in $json.PSObject.Properties) {
                if ($prop.Value.oauth_token) {
                    return [string]$prop.Value.oauth_token
                }
            }
        } catch { }
    }
    return $null
}

function Convert-CopilotUserToSnapshot {
    param(
        [psobject]$Data,
        [string]$TargetHost
    )

    $plan = if ($Data.PSObject.Properties["copilot_plan"] -and $Data.copilot_plan) {
        [string]$Data.copilot_plan
    } else { "enterprise" }
    $resetRaw = $null
    if ($Data.PSObject.Properties["quota_reset_date_utc"] -and $Data.quota_reset_date_utc) {
        $resetRaw = $Data.quota_reset_date_utc
    } elseif ($Data.PSObject.Properties["quota_reset_date"] -and $Data.quota_reset_date) {
        $resetRaw = $Data.quota_reset_date
    }
    $reset = if ($resetRaw -is [DateTime]) {
        $resetRaw.ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
    } elseif ($resetRaw) {
        [string]$resetRaw
    } else { "" }

    $remaining = -1
    $entitlement = 0
    $pct = -1.0
    $unlimited = $false
    $overage = 0

    $prem = $null
    if ($Data.PSObject.Properties["quota_snapshots"] -and $Data.quota_snapshots) {
        if ($Data.quota_snapshots.PSObject.Properties["premium_interactions"]) {
            $prem = $Data.quota_snapshots.premium_interactions
        } elseif ($Data.quota_snapshots.PSObject.Properties["chat"]) {
            $prem = $Data.quota_snapshots.chat
        }
    }

    if ($prem) {
        if ($prem.PSObject.Properties["unlimited"] -and [bool]$prem.unlimited) {
            $unlimited = $true
            $pct = 100.0
        }
        if ($prem.PSObject.Properties["entitlement"] -and $null -ne $prem.entitlement) {
            $entitlement = [int]$prem.entitlement
        }
        if ($prem.PSObject.Properties["remaining"] -and $null -ne $prem.remaining) {
            $remaining = [int]$prem.remaining
        }
        if ($prem.PSObject.Properties["percent_remaining"] -and $null -ne $prem.percent_remaining) {
            $pct = [math]::Round([double]$prem.percent_remaining, 1)
        } elseif ($entitlement -gt 0 -and $remaining -ge 0) {
            $pct = [math]::Round((100.0 * $remaining / $entitlement), 1)
        }
        if ($prem.PSObject.Properties["overage_count"] -and $null -ne $prem.overage_count) {
            $overage = [int]$prem.overage_count
        }
    } elseif ($Data.PSObject.Properties["limited_user_quotas"] -and $Data.limited_user_quotas) {
        if ($Data.limited_user_quotas.PSObject.Properties["chat"]) {
            $remaining = [int]$Data.limited_user_quotas.chat
        }
        if ($Data.PSObject.Properties["monthly_quotas"] -and $Data.monthly_quotas.PSObject.Properties["chat"]) {
            $entitlement = [int]$Data.monthly_quotas.chat
        }
        if ($entitlement -gt 0 -and $remaining -ge 0) {
            $pct = [math]::Round((100.0 * $remaining / $entitlement), 1)
        }
    }

    return [ordered]@{
        host              = $TargetHost
        plan              = $plan
        remaining         = $remaining
        entitlement       = $entitlement
        percent_remaining = $pct
        unlimited         = $unlimited
        overage           = $overage
        reset_date        = $reset
        updated_at        = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
        error             = ""
    }
}

function Write-SnapshotAtomic {
    param([hashtable]$Snapshot, [string]$Path)

    $dir = Split-Path -Parent $Path
    if ($dir -and -not (Test-Path -LiteralPath $dir)) {
        New-Item -ItemType Directory -Path $dir -Force | Out-Null
    }
    $tmp = "$Path.tmp.$PID"
    $json = $Snapshot | ConvertTo-Json -Compress
    [System.IO.File]::WriteAllText($tmp, $json, [System.Text.UTF8Encoding]::new($false))
    Move-Item -LiteralPath $tmp -Destination $Path -Force

    # Also mirror a compact summary into Termica IPC user vars if running inside a tab
    if ($env:TERMICA_IPC_SOCKET -and (Get-Command termica -ErrorAction SilentlyContinue)) {
        $label = if ($Snapshot.unlimited) {
            "unlimited"
        } elseif ($Snapshot.entitlement -gt 0) {
            "$($Snapshot.remaining)/$($Snapshot.entitlement) ($($Snapshot.percent_remaining)%)"
        } elseif ($Snapshot.error) {
            "err"
        } else {
            ""
        }
        if ($label) {
            & termica ctl set-var COPILOT_BUDGET $label *> $null
        }
    }
}

function Invoke-PollOnce {
    if ($TestJson) {
        $parsed = $TestJson | ConvertFrom-Json
        $snap = Convert-CopilotUserToSnapshot -Data $parsed -TargetHost $HostName
        Write-SnapshotAtomic -Snapshot $snap -Path $OutFile
        return
    }

    $token = Resolve-CopilotToken -TargetHost $HostName
    if (-not $token) {
        Write-SnapshotAtomic -Path $OutFile -Snapshot ([ordered]@{
            host              = $HostName
            plan              = ""
            remaining         = -1
            entitlement       = 0
            percent_remaining = -1
            unlimited         = $false
            overage           = 0
            reset_date        = ""
            updated_at        = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
            error             = "not authenticated (run: gh auth login --hostname $HostName)"
        })
        return
    }

    $apiBase = if ($HostName -eq "github.com") {
        "https://api.github.com"
    } else {
        "https://api.$HostName"
    }
    $uri = "$apiBase/copilot_internal/user"

    try {
        $resp = Invoke-RestMethod -Uri $uri -Method Get -TimeoutSec 15 -Headers @{
            Authorization          = "Bearer $token"
            Accept                 = "application/json"
            "X-GitHub-Api-Version" = "2022-11-28"
            "User-Agent"           = "termica-copilot-usage/1.0"
        }
        $snap = Convert-CopilotUserToSnapshot -Data $resp -TargetHost $HostName
        Write-SnapshotAtomic -Snapshot $snap -Path $OutFile
    } catch {
        Write-SnapshotAtomic -Path $OutFile -Snapshot ([ordered]@{
            host              = $HostName
            plan              = ""
            remaining         = -1
            entitlement       = 0
            percent_remaining = -1
            unlimited         = $false
            overage           = 0
            reset_date        = ""
            updated_at        = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
            error             = "API request failed ($($_.Exception.Message))"
        })
    }
}

if ($Once -or $TestJson) {
    Invoke-PollOnce
    exit 0
}

while ($true) {
    Invoke-PollOnce
    Start-Sleep -Seconds ([math]::Max(30, $IntervalSeconds))
}
