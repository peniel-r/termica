<#
.SYNOPSIS
    Show termica's program status display (OSC 7501, IP-101).

.DESCRIPTION
    Sends program status reports the way a build tool or coding agent would:
    working with progress, blocked waiting for permission, a child record,
    done, and error. Run it in a termica pane, then switch to another tab or
    window during the pauses to see the tab dot, the progress bar, the status
    bar text and (with the window unfocused) the desktop notification.

    Working and blocked reports go away at the next shell prompt; done and
    error stay until you look at the pane or start another command.

.PARAMETER Pause
    Seconds to wait at each step. Default 4.

.PARAMETER Clear
    Remove every record at the end instead of leaving done and error.

.EXAMPLE
    pwsh -File tools/program-status-demo.ps1
    pwsh -File tools/program-status-demo.ps1 -Pause 8 -Clear
#>
[CmdletBinding()]
param(
    [ValidateRange(1, 60)]
    [int] $Pause = 4,
    [switch] $Clear
)

$ErrorActionPreference = 'Stop'
$esc = [char]27
$bel = [char]7

function ConvertTo-Base64([string] $text) {
    [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($text))
}

# Writes one report. Title and message are base64 on the wire.
function Send-Status([string] $State, [string] $Id, [string] $App, [string] $Kind,
                     [int] $Progress = -1, [string] $Title, [string] $Message) {
    $pairs = @("state=$State")
    if ($Id) { $pairs += "id=$Id" }
    if ($App) { $pairs += "app=$App" }
    if ($Kind) { $pairs += "kind=$Kind" }
    if ($Progress -ge 0) { $pairs += "progress=$Progress" }
    if ($Title) { $pairs += "title=$(ConvertTo-Base64 $Title)" }
    if ($Message) { $pairs += "msg=$(ConvertTo-Base64 $Message)" }
    [Console]::Write("$esc]7501;$($pairs -join ':')$bel")
}

function Write-Step([string] $text) {
    Write-Host $text -ForegroundColor Cyan
}

Write-Step "1/5 working: the tab's progress bar fills and the status bar shows the demo icon and 'Compiling'"
foreach ($percent in 0, 20, 40, 60, 80) {
    Send-Status -State working -App demo -Title 'Build' -Progress $percent -Message "Compiling ($percent%)"
    Start-Sleep -Seconds ([Math]::Max(1, [int]($Pause / 2)))
}

Write-Step "2/5 blocked: the long message scrolls; switch tabs to see the amber dot (unfocus the window for a notification)"
Send-Status -State blocked -App demo -Kind permission -Progress 80 -Message 'Apply 3 changes to the staging database and restart the API servers?'
Start-Sleep -Seconds ($Pause * 2)

Write-Step "3/5 a child record: 'deploy/eu' inherits the app 'demo' from its parent"
Send-Status -State working -App demo -Message 'Deploying'
Send-Status -State working -Id 'deploy' -App demo -Title 'Deploy'
Send-Status -State working -Id 'deploy/eu' -Progress 50 -Message 'Pushing image to eu'
Start-Sleep -Seconds $Pause
Send-Status -State clear -Id 'deploy'

Write-Step "4/5 done: a green dot on the tab if you are elsewhere"
Send-Status -State done -App demo -Message 'Build finished'
Start-Sleep -Seconds $Pause

Write-Step "5/5 error: a red dot; with the window unfocused, a notification"
Send-Status -State error -Id 'tests' -App demo -Message '2 tests failed'
Start-Sleep -Seconds $Pause

if ($Clear) {
    Send-Status -State clear
    Write-Step 'Cleared every record.'
} else {
    Write-Step 'Done. The done and error records stay until you look at this pane or run another command.'
}
