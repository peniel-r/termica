<#
.SYNOPSIS
    Show termica's agent approval card, queue and run ledger (IP-306).

.DESCRIPTION
    Sends the requests an agent harness would: a low, a review and a high
    risk command through `termica ctl approve`, a `send_text` with a line
    break (which waits for approval), and an OSC 7501 blocked:permission
    record. Nothing it asks about is ever run: each command is printed with
    the answer termica gave.

    Run it in a termica pane with terminal.agent_approval = "ask" (the
    default). Answer each card with A (approve), S (approve for this
    session), D (deny) or Esc (leave it pending). The card's keys only work
    half a second after it appears. Switch to another tab during a step to
    see the amber dot; Ctrl+Shift+A opens the queue. Open the ledger from the
    palette ("Search the agent run ledger") to see every request afterwards.

.PARAMETER Exe
    The termica to call. Default: termica on PATH.

.PARAMETER Pause
    Seconds to wait between steps. Default 3.

.PARAMETER Timeout
    Seconds each request waits for an answer. Default 60.

.EXAMPLE
    pwsh -File tools/approval-demo.ps1
    pwsh -File tools/approval-demo.ps1 -Exe .\zig-out\bin\termica.exe -Timeout 30
#>
[CmdletBinding()]
param(
    [string] $Exe = 'termica',
    [ValidateRange(1, 60)]
    [int] $Pause = 3,
    [ValidateRange(10, 3600)]
    [int] $Timeout = 60
)

$ErrorActionPreference = 'Stop'
$esc = [char]27
$bel = [char]7

if (-not $env:TERMICA_TAB_ID) {
    Write-Warning 'Run this inside a termica pane: requests are tied to the pane that sends them.'
}

function Write-Step([string] $text) { Write-Host $text -ForegroundColor Cyan }

$Outcomes = @{ 0 = 'approved'; 1 = 'denied'; 2 = 'expired or cancelled'; 3 = 'termica unavailable or approvals off' }

# Asks termica about one command and prints the answer. The command never runs.
function Request-Approval([string] $Command, [string] $Reason) {
    $json = & $Exe ctl approve --json --agent demo --reason $Reason --timeout $Timeout -- $Command
    $code = $LASTEXITCODE
    $answer = $null
    try { $answer = $json | ConvertFrom-Json } catch { }
    $by = if ($answer -and $answer.decided_by) { " by $($answer.decided_by)" } else { '' }
    Write-Host "    exit $code, $($Outcomes[$code])$by" -ForegroundColor DarkGray
    if ($code -eq 0 -and $answer -and $answer.request_id) {
        # What a hook would report after running it; the demo pretends it ran.
        & $Exe ctl approval-report $answer.request_id 0 120 | Out-Null
    }
    return $code
}

function ConvertTo-Base64([string] $text) {
    [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($text))
}

Write-Step '1/5 low risk: a read-only command. Press A on the card.'
$null = Request-Approval 'Get-ChildItem -Force' 'List the project folder'
Start-Sleep -Seconds $Pause

Write-Step '2/5 review: a chained command that writes a file. Press S to approve it for this session.'
$null = Request-Approval 'git status; git diff > changes.patch' 'Save the current diff'
Write-Step '    The same command again: approved by the session rule, no card.'
$null = Request-Approval 'git status; git diff > changes.patch' 'Save the current diff'
Start-Sleep -Seconds $Pause

Write-Step '3/5 high risk: a forced recursive delete. Press D to deny it.'
$null = Request-Approval 'Remove-Item -Recurse -Force C:\temp\demo-build' 'Clean the build folder'
Start-Sleep -Seconds $Pause

Write-Step '4/5 a send_text with a line break waits for approval. Press D: nothing is typed.'
$tab = if ($env:TERMICA_TAB_ID) { @('--tab', $env:TERMICA_TAB_ID) } else { @() }
& $Exe ctl send-text @tab --submit 'Write-Host "this line was typed by the demo"'
Write-Host "    exit $LASTEXITCODE" -ForegroundColor DarkGray
Start-Sleep -Seconds $Pause

Write-Step '5/5 an OSC 7501 blocked:permission record: the tab dot turns amber (unfocus for a notification).'
$msg = ConvertTo-Base64 'Allow the agent to push to origin?'
[Console]::Write("$esc]7501;state=blocked:app=demo:kind=permission:msg=$msg$bel")
Start-Sleep -Seconds ($Pause * 2)
[Console]::Write("$esc]7501;state=clear$bel")

Write-Step 'Done. Open the palette and run "Search the agent run ledger" to see these requests.'
