# termica-agent.ps1 - Portable Termica signaling helper for PowerShell / LLM hooks.
#
# Can be dot-sourced OR invoked directly:
#   pwsh -NoProfile -File integrations/lib/termica-agent.ps1 state claude thinking "edit main.c"
#   pwsh -NoProfile -File integrations/lib/termica-agent.ps1 notify "Claude" "Approval needed" warning
#   pwsh -NoProfile -File integrations/lib/termica-agent.ps1 clear
#   pwsh -NoProfile -File integrations/lib/termica-agent.ps1 approve claude pre [timeout_s]
#
# `approve <harness> <pre|post|post-failure> [timeout_s]` (IP-306) passes the
# harness's hook payload on stdin to `termica ctl hook`, which asks the user in
# Termica's approval queue and prints the decision in the harness's format.
# Harnesses: claude, codex, copilot, antigravity. When Termica is not
# running, approvals are off or nobody answers in time, it prints nothing
# and the harness's own permission flow applies. It never prints an allow
# the user or a project rule did not give.

param(
    [Parameter(Position = 0)] [string]$Action,
    [Parameter(Position = 1)] [string]$Arg1,
    [Parameter(Position = 2)] [string]$Arg2,
    [Parameter(Position = 3)] [string]$Arg3,
    [Parameter(Position = 4)] [string]$Arg4
)

function Set-TermicaUserVar {
    param([string]$Name, [string]$Value = "")
    if ($env:TERMICA_IPC_SOCKET -and (Get-Command termica -ErrorAction SilentlyContinue)) {
        & termica ctl set-var $Name $Value *> $null
        if ($LASTEXITCODE -eq 0) { return }
    }
    $b64 = [Convert]::ToBase64String([System.Text.Encoding]::UTF8.GetBytes($Value))
    $esc = [char]0x1b
    $bel = [char]0x07
    [Console]::Write("${esc}]1337;SetUserVar=${Name}=${b64}${bel}")
}

function Set-TermicaProgress {
    param([string]$State = "none", [int]$Percent = -1)
    if ($env:TERMICA_IPC_SOCKET -and (Get-Command termica -ErrorAction SilentlyContinue)) {
        if ($Percent -ge 0) {
            & termica ctl progress $State $Percent *> $null
        } else {
            & termica ctl progress $State *> $null
        }
        if ($LASTEXITCODE -eq 0) { return }
    }
    $code = switch ($State) {
        "normal"        { 1 }
        "set"           { 1 }
        "error"         { 2 }
        "indeterminate" { 3 }
        "paused"        { 4 }
        default         { 0 }
    }
    $esc = [char]0x1b
    $bel = [char]0x07
    if ($Percent -ge 0) {
        [Console]::Write("${esc}]9;4;${code};${Percent}${bel}")
    } else {
        [Console]::Write("${esc}]9;4;${code}${bel}")
    }
}

function Send-TermicaNotification {
    param([string]$Title = "Termica", [string]$Body = "", [string]$Level = "info")
    if ($env:TERMICA_IPC_SOCKET -and (Get-Command termica -ErrorAction SilentlyContinue)) {
        & termica ctl notify --title $Title --level $Level --desktop $Body *> $null
        if ($LASTEXITCODE -eq 0) { return }
    }
    $esc = [char]0x1b
    $bel = [char]0x07
    [Console]::Write("${esc}]777;notify;${Title};${Body}${bel}")
}

function Set-TermicaAgentState {
    param(
        [string]$Agent,
        [string]$State,
        [string]$Task = "",
        [string]$Model = ""
    )
    Set-TermicaUserVar "AGENT_NAME" $Agent
    Set-TermicaUserVar "AGENT_STATE" $State
    if ($Task)  { Set-TermicaUserVar "AGENT_TASK" $Task }
    if ($Model) { Set-TermicaUserVar "AGENT_MODEL" $Model }
    switch ($State) {
        { $_ -in "thinking", "running", "tool" } { Set-TermicaProgress "indeterminate" }
        { $_ -in "waiting", "approval" }         { Set-TermicaProgress "paused" 100 }
        "error"                                  { Set-TermicaProgress "error" 100 }
        default                                  { Set-TermicaProgress "none" }
    }
}

function Invoke-TermicaApprovalHook {
    param([string]$Harness, [string]$Phase = "pre", [string]$Timeout = "")
    $payload = [Console]::In.ReadToEnd()
    if (-not (Get-Command termica -ErrorAction SilentlyContinue)) { return }
    $OutputEncoding = [System.Text.UTF8Encoding]::new($false)
    [Console]::OutputEncoding = [System.Text.UTF8Encoding]::new($false)
    $cmdArgs = @("ctl", "hook", $Harness, $Phase)
    if ($Timeout) { $cmdArgs += @("--timeout", $Timeout) }
    try {
        $out = $payload | & termica @cmdArgs 2>$null
        if ($out) { [Console]::Out.Write(($out -join "`n") + "`n") }
    } catch {
        # Any failure leaves the harness's own permission flow in place.
    }
}

if ($Action) {
    switch ($Action) {
        "approve"  { Invoke-TermicaApprovalHook -Harness $Arg1 -Phase $(if ($Arg2) { $Arg2 } else { "pre" }) -Timeout $Arg3; exit 0 }
        "state"    { Set-TermicaAgentState -Agent $Arg1 -State $Arg2 -Task $Arg3 -Model $Arg4 }
        "notify"   { Send-TermicaNotification -Title $Arg1 -Body $Arg2 -Level $(if ($Arg3) { $Arg3 } else { "info" }) }
        "progress" { Set-TermicaProgress -State $Arg1 -Percent $(if ($Arg2) { [int]$Arg2 } else { -1 }) }
        "clear"    {
            Set-TermicaUserVar "AGENT_STATE" ""
            Set-TermicaUserVar "AGENT_TASK" ""
            Set-TermicaProgress "none"
        }
    }
}
