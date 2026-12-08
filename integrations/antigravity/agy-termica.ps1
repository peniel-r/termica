# Wrapper for Antigravity-CLI (`agy`) that updates Termica tab state & progress.
# Usage: pwsh -NoProfile -File integrations/antigravity/agy-termica.ps1 [agy args...]

$helper = Join-Path $PSScriptRoot "..\lib\termica-agent.ps1"
. $helper

Set-TermicaAgentState -Agent "antigravity" -State "thinking"
try {
    & agy @args
    $code = $LASTEXITCODE
    if ($code -eq 0) {
        Set-TermicaAgentState -Agent "antigravity" -State "done"
        Send-TermicaNotification -Title "Antigravity-CLI" -Body "Session completed" -Level "info"
    } else {
        Set-TermicaAgentState -Agent "antigravity" -State "error" -Task "exit $code"
        Send-TermicaNotification -Title "Antigravity-CLI" -Body "Exited with code $code" -Level "error"
    }
    exit $code
} finally {
    Set-TermicaProgress -State "none"
}
