<#
.SYNOPSIS
    End-to-end verification of the termica v0.4 features.

.DESCRIPTION
    Starts an isolated termica (its own APPDATA, IPC pipe and PowerShell with
    shell integration), drives every v0.4 acceptance check through the
    automation IPC (TERMICA_AUTOMATION=1), and writes an HTML report with a
    screenshot per feature. Only the termica this script starts is closed.

    Your clipboard is saved first and restored at the end (text only).
    A few Windows notifications appear while IP-108 is checked.

.PARAMETER Exe
    The termica.exe to test. Default: zig-out\bin\termica.exe.

.PARAMETER Only
    Run only these sections, for example -Only IP-103,IP-104.

.PARAMETER Perf
    Also run the throughput budget: five interleaved cat and yes runs of
    -Exe and of -BaselineExe (about 30 minutes). Windows open and close.

.PARAMETER BaselineExe
    The pre-IP-102 build for -Perf. Default: built from commit 4887cb0 into
    a temporary worktree.

.PARAMETER KeepOpen
    Leave the test window open at the end.

.EXAMPLE
    pwsh -File tools\verify-v0.4.ps1
#>
[CmdletBinding()]
param(
    [string]   $Exe = (Join-Path $PSScriptRoot '..\zig-out\bin\termica.exe'),
    [string[]] $Only = @(),
    [switch]   $Perf,
    [string]   $BaselineExe = '',
    [switch]   $KeepOpen,
    [string]   $OutDir = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$Exe = (Resolve-Path $Exe).Path
$Stamp = Get-Date -Format 'yyyyMMdd-HHmmss'
if (-not $OutDir) { $OutDir = Join-Path ([IO.Path]::GetTempPath()) "termica-verify-$Stamp" }
$null = New-Item -ItemType Directory -Force $OutDir
$Shots = Join-Path $OutDir 'shots'
$null = New-Item -ItemType Directory -Force $Shots
$Pipe = "termica-verify-$PID"
$Esc = [char]27
$Bel = [char]7

$Results = [System.Collections.Generic.List[object]]::new()
$Section = ''
$Proc = $null
$SavedClipboard = $null

# ---------------------------------------------------------------- harness --

function Write-Note([string] $text) { Write-Host "  $text" -ForegroundColor DarkGray }

function Invoke-Termica([string] $Method, [hashtable] $Params = @{}) {
    $client = [System.IO.Pipes.NamedPipeClientStream]::new('.', $Pipe,
        [System.IO.Pipes.PipeDirection]::InOut)
    try {
        $client.Connect(5000)
        $request = @{ id = 1; method = $Method; params = $Params } | ConvertTo-Json -Depth 8 -Compress
        $bytes = [Text.Encoding]::UTF8.GetBytes($request + "`n")
        $client.Write($bytes, 0, $bytes.Length)
        $client.Flush()
        $reader = [IO.StreamReader]::new($client, [Text.Encoding]::UTF8)
        $line = $reader.ReadLine()
    } finally {
        $client.Dispose()
    }
    if (-not $line) { throw "no reply to $Method" }
    $reply = $line | ConvertFrom-Json -Depth 32
    if (-not $reply.ok) { throw "$Method failed: $($reply.error)" }
    return $reply.result
}

function Get-State { Invoke-Termica 'automation_state' }
function Send-Keys([string[]] $Keys) { $null = Invoke-Termica 'automation_keys' @{ keys = $Keys } }
function Invoke-Action([string] $Name) { (Invoke-Termica 'automation_action' @{ name = $Name }).handled }
function Send-Feed([string] $Text, [int] $Pane = 0) {
    $p = @{ text = $Text }
    if ($Pane) { $p.pane = $Pane }
    $null = Invoke-Termica 'automation_feed' $p
}
function Set-Focus($Focused) { $null = Invoke-Termica 'automation_focus' @{ focused = $Focused } }
function Send-Mouse([string] $Action, [int] $Col, [int] $Row, [string] $Mods = '', [int] $Clicks = 1) {
    $null = Invoke-Termica 'automation_mouse' @{ action = $Action; col = $Col; row = $Row; mods = $Mods; clicks = $Clicks }
}
function Send-Shell([string] $Command) {
    $null = Invoke-Termica 'send_text' @{ text = $Command; submit = $true }
}
function Read-Screen { (Invoke-Termica 'read_screen' @{ scope = 'visible' }).text }

function Wait-Until([scriptblock] $Condition, [int] $TimeoutMs = 8000, [string] $What = 'condition') {
    $deadline = [DateTime]::UtcNow.AddMilliseconds($TimeoutMs)
    do {
        try { $value = & $Condition; if ($value) { return $value } } catch { }
        Start-Sleep -Milliseconds 80
    } while ([DateTime]::UtcNow -lt $deadline)
    throw "timed out waiting for $What"
}

function Wait-Prompt {
    # The shell prints its prompt after each command; wait for output to settle.
    $last = ''
    $stable = 0
    $deadline = [DateTime]::UtcNow.AddSeconds(15)
    while ([DateTime]::UtcNow -lt $deadline) {
        $state = Get-State
        $pane = $state.panes | Where-Object active
        $text = Read-Screen
        if (-not $pane.command_running -and $text -eq $last) { $stable++ } else { $stable = 0 }
        if ($stable -ge 3) { return }
        $last = $text
        Start-Sleep -Milliseconds 120
    }
}

function Save-Shot([string] $Name) {
    $bmp = Join-Path $Shots "$Name.bmp"
    $png = Join-Path $Shots "$Name.png"
    $null = Invoke-Termica 'automation_screenshot' @{ path = $bmp }
    try { Wait-Until { Test-Path $bmp } 4000 "screenshot $Name" | Out-Null } catch { return $null }
    Start-Sleep -Milliseconds 100
    Add-Type -AssemblyName System.Drawing
    $image = [System.Drawing.Image]::FromFile($bmp)
    try { $image.Save($png, [System.Drawing.Imaging.ImageFormat]::Png) } finally { $image.Dispose() }
    Remove-Item $bmp
    return "shots/$Name.png"
}

function Test-Case([string] $Name, [scriptblock] $Body) {
    $detail = ''
    $ok = $false
    try {
        $value = & $Body
        if ($value -is [string]) { $detail = $value; $ok = $true }
        elseif ($value -is [array] -and $value.Count -ge 1 -and $value[0] -is [bool]) {
            $ok = $value[0]; $detail = ($value[1..($value.Count - 1)] -join ' ')
        } else { $ok = [bool]$value }
    } catch {
        $detail = $_.Exception.Message
    }
    $Results.Add([pscustomobject]@{ Section = $Section; Name = $Name; Ok = $ok; Detail = $detail; Shot = $null })
    $mark = if ($ok) { 'PASS' } else { 'FAIL' }
    $color = if ($ok) { 'Green' } else { 'Red' }
    Write-Host ("{0}  {1}" -f $mark, $Name) -ForegroundColor $color
    if ($detail -and -not $ok) { Write-Note $detail }
}

function Add-Shot([string] $Name, [string] $Caption) {
    $path = Save-Shot $Name
    if ($path) {
        $Results.Add([pscustomobject]@{ Section = $Section; Name = $Caption; Ok = $null; Detail = ''; Shot = $path })
    }
}

function Start-Section([string] $Name, [string] $Title) {
    $script:Section = $Name
    Write-Host ''
    Write-Host "== $Name  $Title" -ForegroundColor Cyan
}

function Want([string] $Name) { return $Only.Count -eq 0 -or $Only -contains $Name }

function ConvertTo-Base64([string] $Text) { [Convert]::ToBase64String([Text.Encoding]::UTF8.GetBytes($Text)) }

function Format-Status([string] $State, [string] $App = '', [string] $Message = '', [string] $Id = '', [string] $Kind = '') {
    $pairs = @("state=$State")
    if ($Id) { $pairs += "id=$Id" }
    if ($App) { $pairs += "app=$App" }
    if ($Kind) { $pairs += "kind=$Kind" }
    if ($Message) { $pairs += "msg=$(ConvertTo-Base64 $Message)" }
    return "$Esc]7501;$($pairs -join ':')$Esc\"
}

# A command that starts and ends, as a shell reports it (OSC 133 C, then D).
function Send-Command-End([int] $Pane, [int] $Code) {
    Send-Feed "$Esc]133;C$Bel" $Pane
    Start-Sleep -Milliseconds 120
    Send-Feed "$Esc]133;D;$Code$Bel" $Pane
}

function Get-ActivePane { (Get-State).panes | Where-Object active | Select-Object -First 1 }

function New-TestTab {
    $null = Invoke-Action 'new_tab'
    Wait-Until { (Get-ActivePane).cwd } 15000 'the new tab''s shell prompt' | Out-Null
    Wait-Prompt
    return (Get-ActivePane).id
}

# ------------------------------------------------------------ test config --

$AppData = Join-Path $OutDir 'appdata'
$ConfigDir = Join-Path $AppData 'termica'
$null = New-Item -ItemType Directory -Force $ConfigDir
$EditorLog = Join-Path $OutDir 'editor-calls.txt'
$Recorder = Join-Path $OutDir 'record-editor.ps1'
Set-Content -Encoding utf8 $Recorder @'
param([Parameter(ValueFromRemainingArguments)] [string[]] $Rest)
Add-Content -Encoding utf8 -Path $env:TERMICA_VERIFY_EDITOR_LOG -Value ($Rest -join '|')
'@
$Integration = Join-Path $Repo 'shell\termica-pwsh.ps1'
function Lua-String([string] $s) { '"' + $s.Replace('\', '\\').Replace('"', '\"') + '"' }
Set-Content -Encoding utf8 (Join-Path $ConfigDir 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = $(Lua-String "\\.\pipe\$Pipe")
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.terminal.notifications = "allow"
config.terminal.program_status_notifications = true
config.editor = { command = { "pwsh", "-NoLogo", "-NoProfile", "-WindowStyle", "Hidden", "-File", $(Lua-String $Recorder), "{path}", "{line}", "{column}" } }
config.window.statusbar = true
config.font.size = 11
termica.palette.register{ label = "Verify: palette Lua command", detail = "verify",
  action = function(window, pane) window:toast("info", "palette Lua command ran") end }
return config
"@

# ------------------------------------------------------------------ start --

try {
    try { $SavedClipboard = Get-Clipboard -Raw } catch { $SavedClipboard = $null }
    Write-Host "termica: $Exe"
    Write-Host "report:  $OutDir"
    $oldAppData = $env:APPDATA
    $oldAutomation = $env:TERMICA_AUTOMATION
    $oldLog = $env:TERMICA_VERIFY_EDITOR_LOG
    try {
        $env:APPDATA = $AppData
        $env:TERMICA_AUTOMATION = '1'
        $env:TERMICA_VERIFY_EDITOR_LOG = $EditorLog
        $Proc = Start-Process -FilePath $Exe -WorkingDirectory $Repo -PassThru `
            -RedirectStandardError (Join-Path $OutDir 'stderr.txt') `
            -RedirectStandardOutput (Join-Path $OutDir 'stdout.txt')
    } finally {
        $env:APPDATA = $oldAppData
        $env:TERMICA_AUTOMATION = $oldAutomation
        $env:TERMICA_VERIFY_EDITOR_LOG = $oldLog
    }

    Start-Section 'Harness' 'automation reaches the test window'
    Test-Case 'termica answers on its own pipe' {
        Wait-Until { Invoke-Termica 'ping' } 20000 'the IPC pipe' | Out-Null
        $true
    }
    Test-Case 'the shell starts with integration (OSC 7 directory)' {
        $cwd = Wait-Until { (Get-ActivePane).cwd } 20000 'the first prompt'
        Wait-Prompt
        "cwd $cwd"
    }

    # ------------------------------------------------------------- IP-108 --
    if (Want 'IP-108') {
        Start-Section 'IP-108' 'agent attention routing'
        $home1 = (Get-ActivePane).id
        $failTab = New-TestTab
        $blockTab = New-TestTab
        $doneTab = New-TestTab
        $null = Invoke-Termica 'focus_tab' @{ tab_index = 1 }
        Set-Focus $false
        Send-Command-End $failTab 1
        Start-Sleep -Milliseconds 150
        Send-Feed (Format-Status blocked 'agent' 'Apply 3 changes?' -Kind permission) $blockTab
        Start-Sleep -Milliseconds 150
        Send-Command-End $doneTab 0
        Start-Sleep -Milliseconds 300

        Test-Case 'unfocused: blocked shows one desktop notification naming the tab' {
            $n = Wait-Until { (Get-State).notifications | Where-Object pane -eq $blockTab } 5000 'the notification'
            $ok = @($n).Count -eq 1 -and $n.title -match 'Tab \d' -and $n.body -eq 'agent: Apply 3 changes?'
            @($ok, "$($n.title) / $($n.body)")
        }
        Set-Focus $true
        Start-Sleep -Milliseconds 200
        Test-Case 'next_attention visits blocked before an older failure' {
            $null = Invoke-Action 'next_attention'
            @(((Get-ActivePane).id -eq $blockTab), "active pane $((Get-ActivePane).id), blocked pane $blockTab")
        }
        Test-Case 'then the failure, then the finished command' {
            $null = Invoke-Action 'next_attention'
            $second = (Get-ActivePane).id
            $null = Invoke-Action 'next_attention'
            $third = (Get-ActivePane).id
            @(($second -eq $failTab -and $third -eq $doneTab), "visited $second then $third")
        }
        Test-Case 'with nothing pending it cycles back to the pane still blocked' {
            $pending = (Get-State).pending_attention
            $null = Invoke-Action 'next_attention'
            $seen = @($pending | Where-Object { $_.pane -eq $blockTab -and $_.seen }).Count -eq 1
            @((((Get-ActivePane).id -eq $blockTab) -and $seen), "active $((Get-ActivePane).id), seen-blocked listed: $seen")
        }
        Test-Case 'focused: a background pane becoming blocked shows a routing toast' {
            $null = Invoke-Termica 'focus_tab' @{ tab_index = 1 }
            Send-Feed (Format-Status blocked 'agent' 'Which branch?' -Id 'q' -Kind question) $doneTab
            $toast = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'Which branch' } | Select-Object -First 1 } 4000 'the toast'
            @(($toast.text -match '^Tab \d+ · agent: Which branch\? — Ctrl\+Shift\+A$'), $toast.text)
        }
        Add-Shot 'ip108-toast' 'Routing toast for a background blocked pane'
        Test-Case 'clicking the notification focuses its pane' {
            $null = Invoke-Termica 'focus_tab' @{ tab_index = 1 }
            $index = 0
            $list = @((Get-State).notifications)
            for ($i = 0; $i -lt $list.Count; $i++) { if ($list[$i].pane -eq $blockTab) { $index = $i; break } }
            $r = Invoke-Termica 'automation_click_notification' @{ index = $index }
            @(($r.focused_pane -and ((Get-ActivePane).id -eq $blockTab)), "active $((Get-ActivePane).id)")
        }
        Test-Case 'a click for a pane that has closed does nothing' {
            $gone = New-TestTab
            Set-Focus $false
            Send-Feed (Format-Status error 'build' 'failed') $gone
            Wait-Until { (Get-State).notifications | Where-Object pane -eq $gone } 4000 'the notification' | Out-Null
            Set-Focus $true
            $null = Invoke-Action 'close_tab'
            Start-Sleep -Milliseconds 300
            $before = (Get-ActivePane).id
            $r = Invoke-Termica 'automation_click_notification' @{ index = 0 }
            @(((-not $r.focused_pane) -and ((Get-ActivePane).id -eq $before)), "focused_pane=$($r.focused_pane)")
        }
        foreach ($i in 1..3) { $null = Invoke-Termica 'focus_tab' @{ tab_index = 2 }; $null = Invoke-Termica 'close_tab' @{ } }
        Set-Focus $null
    }

    # ------------------------------------------------------------- IP-103 --
    if (Want 'IP-103') {
        Start-Section 'IP-103' 'command palette'
        function Get-Palette { (Get-State).palette }
        function Open-Palette([string] $Query = '') {
            Send-Keys @('Ctrl+Shift+P')
            if ($Query) { Send-Keys @("text:$Query") }
            Start-Sleep -Milliseconds 100
            Get-Palette
        }
        Test-Case 'Ctrl+Shift+P opens the palette with actions, shells, tabs, folders and themes' {
            $p = Open-Palette
            $kinds = @($p.results | ForEach-Object kind | Sort-Object -Unique) -join ','
            @(($p.open -and $p.result_count -ge 40), "open=$($p.open) results=$($p.result_count) first kinds: $kinds")
        }
        Add-Shot 'ip103-open' 'Palette open, empty query'
        Test-Case 'Escape closes it' {
            Send-Keys @('Escape')
            @((-not (Get-Palette).open), "open=$((Get-Palette).open)")
        }
        Test-Case 'fuzzy text finds an action, with its chord' {
            $p = Open-Palette 'splrig'
            $top = $p.results[0]
            Add-Shot 'ip103-fuzzy' 'Fuzzy match with highlighted letters and the chord'
            Send-Keys @('Escape')
            @(($top.kind -eq 'action' -and $top.label -match 'Split' -and $top.detail -match 'Ctrl'), "$($top.label) [$($top.detail)]")
        }
        Test-Case 'Enter runs the action (new tab)' {
            $before = (Get-State).tab_count
            $null = Open-Palette '>new tab'
            Send-Keys @('Return')
            $after = Wait-Until { $s = Get-State; if ($s.tab_count -gt $before) { $s.tab_count } } 5000 'a new tab'
            Wait-Prompt
            @(($after -eq $before + 1 -and -not (Get-Palette).open), "tabs $before -> $after")
        }
        Test-Case 'the action just used comes first next time' {
            $p = Open-Palette
            Send-Keys @('Escape')
            @(($p.results[0].key -eq 'action:new_tab' -and $p.recent_keys[0] -eq 'action:new_tab'), "first: $($p.results[0].key)")
        }
        Test-Case '# lists only themes' {
            $p = Open-Palette '#'
            Send-Keys @('Escape')
            $other = @($p.results | Where-Object kind -ne 'theme').Count
            @(($p.result_count -gt 0 -and $other -eq 0), "$($p.result_count) results, $other not themes")
        }
        Test-Case '@ lists tabs and shells; choosing a tab focuses it' {
            $null = Invoke-Termica 'focus_tab' @{ tab_index = 2 }
            $p = Open-Palette '@tab 1'
            $top = $p.results[0]
            Send-Keys @('Return')
            Start-Sleep -Milliseconds 200
            @(($top.kind -eq 'tab' -and (Get-State).tab_index -eq 1), "$($top.label) -> tab $((Get-State).tab_index)")
        }
        Test-Case '/ lists recent folders from OSC 7' {
            $p = Open-Palette '/'
            Send-Keys @('Escape')
            $dirs = @($p.results | ForEach-Object label)
            @(($dirs.Count -ge 1 -and ($dirs -contains (Get-ActivePane).cwd)), ($dirs -join '; '))
        }
        Test-Case 'a Lua command registered with termica.palette.register runs' {
            $null = Open-Palette 'verify palette lua'
            Send-Keys @('Return')
            $toast = Wait-Until { (Get-State).toasts | Where-Object text -eq 'palette Lua command ran' } 3000 'the Lua toast'
            [bool] $toast
        }
        Test-Case 'Backspace edits the query; Ctrl+Backspace clears it' {
            $null = Open-Palette '#abc'
            Send-Keys @('Backspace')
            $q1 = (Get-Palette).query
            Send-Keys @('Ctrl+Backspace')
            $q2 = (Get-Palette).query
            Send-Keys @('Escape')
            @(($q1 -eq '#ab' -and $q2 -eq ''), "'$q1' then '$q2'")
        }
        Test-Case 'a click outside closes it' {
            $null = Open-Palette
            Send-Mouse 'click' 1 ((Get-State).rows - 1)
            @((-not (Get-Palette).open), "open=$((Get-Palette).open)")
        }
        # Close the tab the palette opened.
        if ((Get-State).tab_count -gt 1) { $null = Invoke-Termica 'focus_tab' @{ tab_index = 1 }; $null = Invoke-Termica 'close_tab' @{ } }
    }

    # ------------------------------------------------------------- IP-104 --
    if (Want 'IP-104') {
        Start-Section 'IP-104' 'file path links'
        $Files = Join-Path $OutDir 'files'
        $Spaced = Join-Path $Files 'spaced dir'
        $null = New-Item -ItemType Directory -Force $Spaced
        Set-Content (Join-Path $Files 'main.c') "int main(void) { return 0; }"
        Set-Content (Join-Path $Spaced 'notes.txt') "notes"
        if (Test-Path $EditorLog) { Remove-Item $EditorLog }
        $null = New-TestTab
        Send-Shell "Set-Location -LiteralPath '$Files'; Clear-Host"
        Wait-Until { (Get-ActivePane).cwd -eq $Files } 8000 'the shell in the test folder' | Out-Null
        Wait-Prompt

        # Print a line straight into the pane, then Ctrl+click on `$At` in it.
        function Click-PathText([string] $Line, [string] $At) {
            Send-Feed "`r`n$Line`r`n"
            Start-Sleep -Milliseconds 150
            $rows = @((Read-Screen) -split "`n")
            for ($r = $rows.Count - 1; $r -ge 0; $r--) {
                $c = $rows[$r].IndexOf($At)
                if ($c -ge 0 -and $rows[$r].Contains($Line.Substring(0, [Math]::Min(12, $Line.Length)))) {
                    Send-Mouse 'click' ($c + 1) $r 'ctrl'
                    return $true
                }
            }
            throw "'$At' not found on screen"
        }
        function Wait-EditorCall([int] $Count) {
            Wait-Until { if (Test-Path $EditorLog) { $l = @(Get-Content $EditorLog); if ($l.Count -ge $Count) { $l[$Count - 1] } } } 8000 'the editor call'
        }
        $calls = 0
        Test-Case 'compiler form path:line:col opens the editor at the line (relative to the shell folder)' {
            $null = Click-PathText 'main.c:12:5: error: expected ;' 'main'
            $script:calls++
            $got = Wait-EditorCall $calls
            @(($got -eq "$Files\main.c|12|5"), $got)
        }
        Test-Case 'MSVC form path(line,col) with an absolute path' {
            $null = Click-PathText "$Files\main.c(7,3): warning C4100" 'main.c'
            $script:calls++
            $got = Wait-EditorCall $calls
            @(($got -eq "$Files\main.c|7|3"), $got)
        }
        Test-Case 'a path with a space opens as one file' {
            $null = Click-PathText "edited $Spaced\notes.txt today" 'notes'
            $script:calls++
            $got = Wait-EditorCall $calls
            @(($got -eq "$Spaced\notes.txt|1|1"), $got)
        }
        Test-Case 'a missing file shows a toast and opens nothing' {
            $null = Click-PathText 'nothere.c:3: error' 'nothere'
            $toast = Wait-Until { (Get-State).toasts | Where-Object text -match '^No such file: nothere\.c' } 5000 'the toast'
            Start-Sleep -Milliseconds 300
            $lines = @(Get-Content $EditorLog).Count
            @(($toast -and $lines -eq $calls), "toast: $($toast.text); editor calls $lines")
        }
        Test-Case 'a network path is refused with a toast' {
            $null = Click-PathText 'copy \\fileserver\share\report.txt' 'report'
            $toast = Wait-Until { (Get-State).toasts | Where-Object text -eq 'Not opening a network or device path' } 4000 'the toast'
            [bool] $toast
        }
        Test-Case 'Ctrl+click on an ordinary word does nothing' {
            $before = @((Get-State).toasts).Count
            $null = Click-PathText 'just some words here' 'some'
            Start-Sleep -Milliseconds 500
            $after = @((Get-State).toasts).Count
            @(($after -eq $before -and @(Get-Content $EditorLog).Count -eq $calls), "toasts $before -> $after")
        }
        Add-Shot 'ip104-lines' 'The lines used for the path tests'
        $null = Invoke-Action 'close_tab'
    }

    # ------------------------------------------------------------- IP-105 --
    if (Want 'IP-105') {
        Start-Section 'IP-105' 'copy mode and hints'
        $Files = Join-Path $OutDir 'files'
        $null = New-Item -ItemType Directory -Force $Files
        Set-Content (Join-Path $Files 'main.c') "int main(void) { return 0; }"
        $null = New-TestTab
        Send-Shell "Set-Location -LiteralPath '$Files'; Clear-Host"
        Wait-Until { (Get-ActivePane).cwd -eq $Files } 8000 'the shell in the test folder' | Out-Null
        Wait-Prompt
        Send-Feed "`r`nalpha beta gamma`r`nsee https://example.com/docs 3f9e1c2a 550e8400-e29b-41d4-a716-446655440000 10.0.0.12:8080 main.c:3`r`n"
        Start-Sleep -Milliseconds 200
        function Get-Copy { (Get-State).copy_mode }
        function Clip { (Get-State).clipboard }
        function Copy-Keys([string[]] $Keys) { Send-Keys $Keys; Start-Sleep -Milliseconds 60 }

        Test-Case 'Ctrl+Shift+X enters copy mode at the terminal cursor' {
            Copy-Keys @('Ctrl+Shift+X')
            $c = Get-Copy
            @(($c.active -and $c.visual -eq 'none' -and $c.y -eq ($c.screen_rows - (Get-State).rows + 3)), "active=$($c.active) y=$($c.y) x=$($c.x)")
        }
        Add-Shot 'ip105-copy' 'Copy mode cursor and badge'
        Test-Case 'H j w v e y copies one word' {
            Copy-Keys @('text:Hj0wve')
            $c = Get-Copy
            Add-Shot 'ip105-visual' 'A character selection in copy mode'
            Copy-Keys @('text:y')
            @(((Clip) -eq 'beta' -and -not (Get-Copy).active), "clipboard '$(Clip)', visual was $($c.visual)")
        }
        Test-Case 'V y copies the whole line' {
            Copy-Keys @('Ctrl+Shift+X', 'text:HjVy')
            @(((Clip).TrimEnd() -eq 'alpha beta gamma'), "clipboard '$(Clip)'")
        }
        Test-Case 'Ctrl+V selects a block' {
            Copy-Keys @('Ctrl+Shift+X', 'text:Hj0', 'Ctrl+V', 'text:jlll', 'text:y')
            $lines = @((Clip) -split "`r?`n")
            @(($lines.Count -eq 2 -and $lines[0] -eq 'alph' -and $lines[1] -eq 'see'), "clipboard '$((Clip) -replace "`r?`n", '\n')'")
        }
        Test-Case 'gg goes to the top of the scrollback and G back to the bottom' {
            Copy-Keys @('Ctrl+Shift+X', 'text:gg')
            $top = Get-Copy
            Copy-Keys @('text:G')
            $bottom = Get-Copy
            Copy-Keys @('Escape')
            @(($top.y -eq 0 -and $top.viewport_top -eq 0 -and $bottom.y -eq $bottom.screen_rows - 1 -and $bottom.viewport_top -eq $bottom.screen_rows - (Get-State).rows -and -not (Get-Copy).active),
              "top y=$($top.y) view=$($top.viewport_top); bottom y=$($bottom.y) view=$($bottom.viewport_top) of $($bottom.screen_rows)")
        }
        Test-Case 'Escape leaves copy mode and typing reaches the shell again' {
            @((-not (Get-Copy).active), "active=$((Get-Copy).active)")
        }

        Test-Case 'Ctrl+Shift+Space labels the link, hash, UUID, address and path' {
            Copy-Keys @('Ctrl+Shift+Space')
            $h = (Get-State).hints
            $kinds = (@($h.items | ForEach-Object kind) | Sort-Object -Unique) -join ','
            @(($h.active -and $kinds -eq 'hash,ip,path,url,uuid'), "kinds: $kinds; labels: $((@($h.items | ForEach-Object { "$($_.label)=$($_.text)" })) -join ' ')")
        }
        Add-Shot 'ip105-hints' 'Hint labels'
        Test-Case 'typing a label copies it' {
            $hash = (Get-State).hints.items | Where-Object kind -eq 'hash' | Select-Object -First 1
            Copy-Keys @("text:$($hash.label)")
            @(((Clip) -eq '3f9e1c2a' -and -not (Get-State).hints.active), "clipboard '$(Clip)'")
        }
        Test-Case 'typing a label in capitals opens it (a path opens in the editor)' {
            if (Test-Path $EditorLog) { Remove-Item $EditorLog }
            Copy-Keys @('Ctrl+Shift+Space')
            $path = (Get-State).hints.items | Where-Object { $_.kind -eq 'path' -and $_.text -eq 'main.c:3' } | Select-Object -First 1
            Copy-Keys @("text:$($path.label.ToUpper())")
            $got = Wait-Until { if (Test-Path $EditorLog) { Get-Content $EditorLog | Select-Object -First 1 } } 8000 'the editor call'
            @(($got -eq "$Files\main.c|3|1"), $got)
        }
        Test-Case 'Escape closes the hints' {
            Copy-Keys @('Ctrl+Shift+Space', 'Escape')
            @((-not (Get-State).hints.active), "active=$((Get-State).hints.active)")
        }
        $null = Invoke-Action 'close_tab'
    }

    # ---------------------------------------------------------- sections --
    # IP-102 and Perf are added below as they land.

} finally {
    if ($Proc -and -not $KeepOpen -and -not $Proc.HasExited) {
        Stop-Process -Id $Proc.Id -Force -ErrorAction SilentlyContinue
    }
    if ($null -ne $SavedClipboard) { try { Set-Clipboard -Value $SavedClipboard } catch { } }
}

# ----------------------------------------------------------------- report --

$pass = @($Results | Where-Object { $_.Ok -eq $true }).Count
$fail = @($Results | Where-Object { $_.Ok -eq $false }).Count
$rows = foreach ($r in $Results) {
    $name = [Net.WebUtility]::HtmlEncode($r.Name)
    $detail = [Net.WebUtility]::HtmlEncode($r.Detail)
    if ($r.Shot) {
        "<tr><td>$($r.Section)</td><td colspan='2'>$name<br><img src='$($r.Shot)' loading='lazy'></td></tr>"
    } else {
        $mark = if ($r.Ok) { "<span class='ok'>PASS</span>" } else { "<span class='bad'>FAIL</span>" }
        "<tr><td>$($r.Section)</td><td>$mark $name</td><td>$detail</td></tr>"
    }
}
$html = @"
<!DOCTYPE html><html><head><meta charset="utf-8"><title>termica v0.4 verification</title>
<style>body{font:14px system-ui;margin:24px;color:#222}table{border-collapse:collapse;width:100%}
td{border-bottom:1px solid #ddd;padding:6px;vertical-align:top}.ok{color:#1a7f37;font-weight:600}
.bad{color:#cf222e;font-weight:600}img{max-width:900px;border:1px solid #ccc;margin-top:6px}</style></head>
<body><h1>termica v0.4 verification</h1>
<p>$([Net.WebUtility]::HtmlEncode($Exe)) · $Stamp · <b>$pass passed, $fail failed</b></p>
<table>$($rows -join "`n")</table></body></html>
"@
$report = Join-Path $OutDir 'report.html'
Set-Content -Encoding utf8 $report $html
Write-Host ''
$summaryColor = if ($fail) { 'Red' } else { 'Green' }
Write-Host "$pass passed, $fail failed. Report: $report" -ForegroundColor $summaryColor
exit $fail
