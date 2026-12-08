# Codex CLI `notify` hook for Termica (Windows / PowerShell)
# Codex passes a single JSON argument describing the completed event.
param([Parameter(Position = 0)] [string]$Payload)

$helper = Join-Path $PSScriptRoot "..\lib\termica-agent.ps1"
. $helper

$eventType = "agent-turn-complete"
$summary = "Turn finished"
if ($Payload) {
    try {
        $obj = $Payload | ConvertFrom-Json
        if ($obj.type) { $eventType = [string]$obj.type }
        if ($obj.'last-assistant-message') {
            $msg = [string]$obj.'last-assistant-message'
            if ($msg.Length -gt 80) { $msg = $msg.Substring(0, 77) + "..." }
            $summary = $msg
        }
    } catch { }
}

if ($eventType -eq "agent-turn-complete") {
    Set-TermicaAgentState -Agent "codex" -State "done"
    Send-TermicaNotification -Title "Codex CLI" -Body $summary -Level "info"
} else {
    Set-TermicaAgentState -Agent "codex" -State "waiting" -Task $eventType
    Send-TermicaNotification -Title "Codex CLI" -Body $eventType -Level "warning"
}
