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
    pwsh -File tools\verify-v0.4.ps1 -Only IP-306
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

# IP-302: the checks compare English text; the IP-302 section starts its
# own window in Spanish. Child windows inherit this.
$env:TERMICA_LANGUAGE = 'en'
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
config.terminal.command_blocks = true
-- The checks type through send_text; IP-306 starts its own window with approvals on.
config.terminal.agent_approval = "off"
config.editor = { command = { "pwsh", "-NoLogo", "-NoProfile", "-WindowStyle", "Hidden", "-File", $(Lua-String $Recorder), "{path}", "{line}", "{column}" } }
config.window.statusbar = true
config.font.size = 11
-- IP-307: a Lua key binding that secure input pauses.
config.keys = { ["Ctrl+Alt+F9"] = function(window, pane) window:toast("info", "verify lua key ran") end }
termica.palette.register{ label = "Verify: palette Lua command", detail = "verify",
  action = function(window, pane) window:toast("info", "palette Lua command ran") end }
termica.on("command-finished", function(window, pane, block)
  if block.command:find("verify%-lua") then
    local list = pane:blocks()
    window:toast("info", "finished " .. block.command .. " exit " .. tostring(block.exit_code) ..
      " last " .. tostring(list[#list].id == block.id))
  end
end)
return config
"@

# ------------------------------------------------------------------ start --

# -Only Perf runs the throughput budget without the feature checks.
$MainWanted = $Only.Count -eq 0 -or @($Only | Where-Object { $_ -ne 'Perf' }).Count -gt 0
if ($MainWanted) {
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

    # ------------------------------------------------------------- IP-102 --
    if (Want 'IP-102') {
        Start-Section 'IP-102' 'command blocks'
        $null = New-TestTab
        Send-Shell 'Clear-Host'
        Wait-Prompt
        function Get-Blocks { @((Get-ActivePane).blocks | Where-Object { $_.state -eq 'done' -or $_.state -eq 'running' }) }
        function Get-LastBlock { Get-Blocks | Select-Object -Last 1 }
        function Clip { (Get-State).clipboard }
        function Invoke-Shell([string] $Command) {
            $before = @(Get-Blocks).Count
            Send-Shell $Command
            Wait-Until { $b = Get-LastBlock; @(Get-Blocks).Count -gt $before -and $b.state -eq 'done' } 15000 "the block for $Command" | Out-Null
            Wait-Prompt
            return Get-LastBlock
        }

        # (Not $ok: Test-Case has a local $ok that a test body would see.)
        $first = Invoke-Shell "Write-Output 'one'; Write-Output 'two'"
        Test-Case 'a command becomes a block with its command line and exit code' {
            @(($first.command -eq "Write-Output 'one'; Write-Output 'two'" -and $first.command_from_shell -and $first.has_exit -and $first.exit_code -eq 0),
              "command '$($first.command)' from_shell=$($first.command_from_shell) exit=$($first.exit_code)")
        }
        Test-Case 'the block output excludes the prompt and the command line' {
            @(($first.output -eq "one`ntwo"), "output '$($first.output -replace "`n", '\n')'")
        }
        Test-Case 'copy_last_output copies only the output' {
            $null = Invoke-Action 'copy_last_output'
            @((((Clip) -replace "`r", '') -eq "one`ntwo"), "clipboard '$((Clip) -replace "`r?`n", '\n')'")
        }
        Test-Case 'copy_last_command copies the command' {
            $null = Invoke-Action 'copy_last_command'
            @(((Clip) -eq "Write-Output 'one'; Write-Output 'two'"), "clipboard '$(Clip)'")
        }
        $fail = Invoke-Shell 'cmd /c "echo broken & exit 3"'
        Test-Case 'a failing command records its exit code' {
            @(($fail.has_exit -and $fail.exit_code -eq 3), "exit=$($fail.exit_code) has_exit=$($fail.has_exit)")
        }
        Test-Case 'copy_last_failure copies the command and its output' {
            $null = Invoke-Action 'copy_last_failure'
            @((((Clip) -replace "`r", '') -eq "cmd /c `"echo broken & exit 3`"`nbroken"), "clipboard '$((Clip) -replace "`r?`n", '\n')'")
        }
        Test-Case 'the command-finished Lua event receives the block' {
            $null = Invoke-Shell "Write-Output verify-lua"
            $toast = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'finished Write-Output verify-lua' } | Select-Object -First 1 } 4000 'the Lua toast'
            @(($toast.text -eq 'finished Write-Output verify-lua exit 0 last true'), $toast.text)
        }

        $null = Invoke-Shell 'Write-Output rerun-me'
        Test-Case 'rerun_last_command runs the last command again' {
            $before = @(Get-Blocks).Count
            $null = Invoke-Action 'rerun_last_command'
            $b = Wait-Until { $l = Get-LastBlock; if (@(Get-Blocks).Count -gt $before -and $l.state -eq 'done') { $l } } 10000 'the rerun block'
            Wait-Prompt
            @(($b.command -eq 'Write-Output rerun-me' -and $b.output -eq 'rerun-me'), "command '$($b.command)' output '$($b.output)'")
        }
        Test-Case 'rerun is refused while a command is running' {
            Send-Shell 'Start-Sleep -Milliseconds 2500'
            Wait-Until { (Get-LastBlock).state -eq 'running' } 5000 'the running block' | Out-Null
            $before = @(Get-Blocks).Count
            $null = Invoke-Action 'rerun_last_command'
            Start-Sleep -Milliseconds 300
            $toast = (Get-State).toasts | Where-Object { $_.text -match 'still running' } | Select-Object -First 1
            Wait-Until { (Get-LastBlock).state -eq 'done' } 8000 'the sleep to end' | Out-Null
            Wait-Prompt
            Start-Sleep -Milliseconds 500
            $after = @(Get-Blocks).Count
            @(($toast -and $after -eq $before), "toast '$($toast.text)' blocks $before -> $after")
        }
        Test-Case 'rerun is refused on the alternate screen' {
            $before = @(Get-Blocks).Count
            Send-Feed "$Esc[?1049h"
            Start-Sleep -Milliseconds 150
            $null = Invoke-Action 'rerun_last_command'
            Start-Sleep -Milliseconds 200
            $toast = (Get-State).toasts | Where-Object { $_.text -match 'full-screen' } | Select-Object -First 1
            Send-Feed "$Esc[?1049l"
            Start-Sleep -Milliseconds 500
            @(($toast -and @(Get-Blocks).Count -eq $before), "toast '$($toast.text)'")
        }

        Test-Case 'hovering a block shows its buttons, and "out" copies the output' {
            $b = Get-Blocks | Where-Object { $_.command -eq 'Write-Output rerun-me' } | Select-Object -Last 1
            $c = (Get-State).copy_mode
            $row = [int]$b.prompt_row - [int]$c.viewport_top
            Send-Mouse 'move' 2 $row
            # The buttons appear on the next frame; a busy machine can take longer.
            $ui = Wait-Until {
                $s = (Get-State).block_ui
                if ($s.hover_id -eq $b.id -and @($s.buttons | Where-Object name -eq 'output').Count) { $s }
            } 3000 'the hover buttons'
            $out = $ui.buttons | Where-Object name -eq 'output'
            Set-Clipboard -Value 'x'
            Send-Mouse 'click' $out.col $out.row
            Start-Sleep -Milliseconds 100
            @(($ui.hover_id -eq $b.id -and ((Clip) -replace "`r", '') -eq 'rerun-me'), "hover $($ui.hover_id) want $($b.id), buttons $(@($ui.buttons).Count), clipboard '$(Clip)'")
        }
        Add-Shot 'ip102-hover' 'Block gutter and hover buttons'

        Test-Case 'fold_successful folds exit-0 blocks and leaves failures open' {
            $null = Invoke-Action 'fold_successful'
            Start-Sleep -Milliseconds 200
            $bl = Get-Blocks
            $failed = $bl | Where-Object { $_.exit_code -ne 0 -and $_.has_exit }
            $okb = $bl | Where-Object { $_.exit_code -eq 0 -or -not $_.has_exit }
            $rows = (Get-ActivePane).PSObject.Properties['fold_rows']
            $rows = if ($rows) { $rows.Value } else { '' }
            @((-not ($failed | Where-Object folded) -and -not ($okb | Where-Object { -not $_.folded }) -and $rows -match 'F'),
              "folded $(@($bl | Where-Object folded).Count) of $(@($bl).Count); rows '$rows'")
        }
        Add-Shot 'ip102-folded' 'Successful output folded into summary rows'
        Test-Case 'clicking a summary row unfolds that block' {
            Send-Mouse 'move' 0 0
            Start-Sleep -Milliseconds 150
            $s = (Get-State).block_ui.summaries | Select-Object -Last 1
            Send-Mouse 'click' 4 $s.row
            Start-Sleep -Milliseconds 150
            $b = (Get-ActivePane).blocks | Where-Object id -eq $s.id
            @(($s -and -not $b.folded), "summary $($s.id) at row $($s.row), folded=$($b.folded)")
        }
        Test-Case 'unfold_all unfolds everything' {
            $null = Invoke-Action 'unfold_all'
            Start-Sleep -Milliseconds 150
            @((-not (Get-Blocks | Where-Object folded) -and -not (Get-ActivePane).PSObject.Properties['fold_rows']), "still folded: $(@(Get-Blocks | Where-Object folded).Count)")
        }
        Test-Case 'prev_prompt scrolls up to an earlier prompt' {
            $null = Invoke-Shell '1..80 | ForEach-Object { "line $_" }'
            $null = Invoke-Action 'prev_prompt'
            $null = Invoke-Action 'prev_prompt'
            Start-Sleep -Milliseconds 100
            $up = -not (Get-ActivePane).viewport_at_bottom
            $null = Invoke-Termica 'automation_mouse' @{ action = 'wheel'; col = 2; row = 2; delta = -200 }
            @($up, "at_bottom after prev_prompt: $(-not $up)")
        }
        Test-Case 'with terminal.command_blocks off: no gutter buttons or folding, but copy_last_command still works' {
            $lua = Join-Path $ConfigDir 'termica.lua'
            $text = [IO.File]::ReadAllText($lua)
            [IO.File]::WriteAllText($lua, $text.Replace('config.terminal.command_blocks = true', 'config.terminal.command_blocks = false'))
            try {
                Wait-Until { (Get-State).block_ui.enabled -eq $false } 8000 'the config reload' | Out-Null
                $null = Invoke-Shell 'Write-Output blocks-off'
                $b = Get-Blocks | Where-Object { $_.command -eq 'Write-Output blocks-off' } | Select-Object -Last 1
                $c = (Get-State).copy_mode
                Send-Mouse 'move' 2 ([int]$b.prompt_row - [int]$c.viewport_top)
                Start-Sleep -Milliseconds 300
                $ui = (Get-State).block_ui
                $null = Invoke-Action 'fold_successful'
                $toast = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'command_blocks' } | Select-Object -First 1 } 3000 'the fold toast'
                Set-Clipboard -Value 'x'
                $null = Invoke-Action 'copy_last_command'
                Start-Sleep -Milliseconds 150
                $copied = ((Clip) -replace "`r", '') -eq 'Write-Output blocks-off'
                @((@($ui.buttons).Count -eq 0 -and $ui.hover_id -eq 0 -and $toast -and $copied),
                  "buttons $(@($ui.buttons).Count), hover $($ui.hover_id), toast '$($toast.text)', copied $copied")
            } finally {
                [IO.File]::WriteAllText($lua, $text)
                Wait-Until { (Get-State).block_ui.enabled -eq $true } 8000 'the config reload' | Out-Null
            }
        }
        $null = Invoke-Action 'close_tab'
    }

    # ------------------------------------------------------------- IP-201 --
    if (Want 'IP-201') {
        Start-Section 'IP-201' 'project workspaces'
        $Projects = Join-Path $OutDir 'projects'
        $Proj = Join-Path $Projects 'proj'
        $Bad = Join-Path $Projects 'bad'
        $Never = Join-Path $Projects 'never'
        $Outside = Join-Path $Projects 'outside'
        foreach ($d in $Proj, (Join-Path $Proj 'sub'), $Bad, $Never, $Outside) { $null = New-Item -ItemType Directory -Force $d }
        $TrustFile = Join-Path $ConfigDir 'trusted_projects.toml'
        $null = New-TestTab
        $startScheme = (Get-State).project.scheme
        $theme = if ($startScheme -eq 'dark') { 'light' } else { 'dark' }
        $ProjFile = Join-Path $Proj '.termica.toml'
        Set-Content -Encoding utf8 $ProjFile @"
version = 1
name = "verify-proj"
theme = "$theme"
[env]
VERIFY_PROJECT = "yes"
[[tabs]]
title = "main"
run = "Write-Output started-`$env:VERIFY_PROJECT"
[[tabs.panes]]
split = "down"
cwd = "sub"
[[tabs]]
title = "second"
cwd = "sub"
"@
        Set-Content -Encoding utf8 (Join-Path $Bad '.termica.toml') "version = 1`nbogus = 1"
        Set-Content -Encoding utf8 (Join-Path $Never '.termica.toml') "version = 1`nname = `"never-proj`""
        function Get-Project { (Get-State).project }
        function Get-Workspaces { @((Get-State).workspaces) }
        function Enter-Dir([string] $Dir) {
            Send-Shell "Set-Location -LiteralPath '$Dir'"
            Wait-Until { (Get-ActivePane).cwd -eq $Dir -or (Get-Project).prompt_count -gt $script:prompts } 10000 "the shell in $Dir" | Out-Null
            Start-Sleep -Milliseconds 400
        }
        function Leave-Project {
            Send-Shell "Set-Location -LiteralPath '$Outside'"
            Wait-Until { (Get-ActivePane).cwd -eq $Outside } 10000 'the shell outside' | Out-Null
            Start-Sleep -Milliseconds 200
        }
        $script:prompts = (Get-Project).prompt_count
        $wsBefore = (Get-Workspaces).Count

        Test-Case 'entering a project asks first, showing the folder, variables and commands' {
            $null = Invoke-Termica 'automation_project_answer' @{ answer = 'not_now' }
            Enter-Dir $Proj
            $p = Get-Project
            $text = $p.last_prompt
            @(($p.prompt_count -eq $script:prompts + 1 -and $text.Contains($Proj) -and $text.Contains('VERIFY_PROJECT=yes') -and
                $text.Contains('runs: Write-Output started-$env:VERIFY_PROJECT') -and $text.Contains('split down, in sub')),
              "prompts $($p.prompt_count); text: $($text -replace "`n", ' | ')")
        }
        Test-Case 'declining leaves the current shell and workspace unchanged' {
            $ws = Get-Workspaces
            @(($ws.Count -eq $wsBefore -and (Get-ActivePane).cwd -eq $Proj), "workspaces $($ws.Count), was $wsBefore")
        }
        Test-Case '"not now" does not ask again for the same file' {
            $script:prompts = (Get-Project).prompt_count
            Leave-Project
            Enter-Dir $Proj
            @(((Get-Project).prompt_count -eq $script:prompts), "prompts $((Get-Project).prompt_count)")
        }
        Test-Case 'trusting opens the project as its own workspace with its tabs and splits' {
            Leave-Project
            Add-Content -Encoding utf8 $ProjFile '# edited'
            $script:prompts = (Get-Project).prompt_count
            $null = Invoke-Termica 'automation_project_answer' @{ answer = 'trust' }
            Send-Shell "Set-Location -LiteralPath '$Proj'"
            $ws = Wait-Until { Get-Workspaces | Where-Object { $_.name -eq 'verify-proj' } } 10000 'the project workspace'
            Start-Sleep -Milliseconds 300
            $state = Get-State
            $panes = @($state.panes | Where-Object { $_.tab_id -eq (Get-ActivePane).tab_id })
            @(($ws.active -and $ws.tab_count -eq 2 -and $ws.project -eq $Proj -and $panes.Count -eq 2),
              "active=$($ws.active) tabs=$($ws.tab_count) project='$($ws.project)' panes in tab=$($panes.Count)")
        }
        Test-Case 'the startup command runs at the first prompt with the project environment' {
            $text = Wait-Until { $t = Read-Screen; if ($t -match 'started-yes') { $t } } 15000 'started-yes on screen'
            $true
        }
        Test-Case 'a split pane starts in its folder inside the project' {
            $sub = Join-Path $Proj 'sub'
            $p = Wait-Until { (Get-State).panes | Where-Object { $_.cwd -eq $sub } | Select-Object -First 1 } 15000 'a pane in sub'
            @([bool]$p, "pane $($p.id) in $($p.cwd)")
        }
        Test-Case 'the project theme shows in its workspace and is restored outside it' {
            $inside = Get-Project
            $null = Invoke-Action 'prev_workspace'
            Start-Sleep -Milliseconds 200
            $outside = Get-Project
            @(($inside.theme_active -and $inside.scheme -eq $theme -and -not $outside.theme_active -and $outside.scheme -eq $startScheme),
              "inside '$($inside.scheme)' active=$($inside.theme_active); outside '$($outside.scheme)' active=$($outside.theme_active)")
        }
        Add-Shot 'ip201-outside' 'Back in the first workspace: the original theme'
        Test-Case 'entering the project again switches to its workspace without asking' {
            $script:prompts = (Get-Project).prompt_count
            $count = (Get-Workspaces).Count
            Send-Shell "Set-Location -LiteralPath '$(Join-Path $Proj 'sub')'"
            $ws = Wait-Until { Get-Workspaces | Where-Object { $_.name -eq 'verify-proj' -and $_.active } } 10000 'the switch'
            @(((Get-Project).prompt_count -eq $script:prompts -and (Get-Workspaces).Count -eq $count), "workspaces $((Get-Workspaces).Count), prompts $((Get-Project).prompt_count)")
        }
        Add-Shot 'ip201-project' 'The project workspace with its theme'
        Test-Case 'the trust store records the folder and the file hash' {
            $t = Get-Content -Raw $TrustFile
            $hash = (Get-FileHash $ProjFile -Algorithm SHA256).Hash.ToLowerInvariant()
            @(($t.Contains($Proj.Replace('\', '\\')) -and $t.Contains($hash) -and $t.Contains('decision = "trust"')), $t)
        }
        Test-Case 'a changed file asks again before applying' {
            $null = Invoke-Action 'prev_workspace'
            Leave-Project
            Add-Content -Encoding utf8 $ProjFile '# changed again'
            $script:prompts = (Get-Project).prompt_count
            $null = Invoke-Termica 'automation_project_answer' @{ answer = 'not_now' }
            Enter-Dir $Proj
            $p = Get-Project
            @(($p.prompt_count -eq $script:prompts + 1 -and $p.last_prompt.Contains('has changed')), "prompts $($p.prompt_count): $(($p.last_prompt -split "`n")[0])")
        }
        Test-Case 'revoke_project_trust forgets the folder and releases its workspace' {
            $null = Invoke-Action 'next_workspace'
            Start-Sleep -Milliseconds 200
            $null = Invoke-Action 'revoke_project_trust'
            Start-Sleep -Milliseconds 200
            $ws = Get-Workspaces | Where-Object name -eq 'verify-proj'
            $t = Get-Content -Raw $TrustFile
            @((-not $t.Contains($Proj.Replace('\', '\\')) -and $ws.project -eq '' -and -not (Get-Project).theme_active),
              "project='$($ws.project)' theme_active=$((Get-Project).theme_active)")
        }
        Test-Case 'a malformed file shows a toast naming the problem and applies nothing' {
            $null = Invoke-Action 'prev_workspace'
            $script:prompts = (Get-Project).prompt_count
            Enter-Dir $Bad
            $toast = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'bogus' } | Select-Object -First 1 } 4000 'the toast'
            @(($toast.text -match "line 2: unknown key 'bogus'" -and (Get-Project).prompt_count -eq $script:prompts), $toast.text)
        }
        Test-Case '"never" is remembered and the folder is not asked about again' {
            $null = Invoke-Termica 'automation_project_answer' @{ answer = 'never' }
            Enter-Dir $Never
            $after = (Get-Project).prompt_count
            Leave-Project
            Enter-Dir $Never
            $t = Get-Content -Raw $TrustFile
            @(((Get-Project).prompt_count -eq $after -and $t.Contains('decision = "never"') -and -not (Get-Workspaces | Where-Object name -eq 'never-proj')),
              "prompts $after -> $((Get-Project).prompt_count)")
        }
    }

    # ------------------------------------------------------------- IP-202 --
    if (Want 'IP-202') {
        Start-Section 'IP-202' 'tab and pane UX'
        function Get-Tabs { @((Get-State).tabs) }
        function Get-TabById([int] $Id) { Get-Tabs | Where-Object id -eq $Id | Select-Object -First 1 }
        function Get-Menu { (Get-State).tab_menu }
        function Click-At($Rect, [int] $Button = 1, [int] $Clicks = 1, [string] $Action = 'click', [int] $Dx = 0) {
            $x = [int]($Rect.x + $Rect.w / 2) + $Dx
            $y = [int]($Rect.y + $Rect.h / 2)
            $null = Invoke-Termica 'automation_mouse' @{ action = $Action; x = $x; y = $y; button = $Button; clicks = $Clicks }
        }
        function Get-TabPanes([int] $TabId) { @((Get-State).panes | Where-Object { $_.tab_id -eq $TabId }) }
        function Get-Row([string] $Kind) { (Get-Menu).rows | Where-Object kind -eq $Kind | Select-Object -First 1 }

        # A workspace of its own with three tabs.
        $null = Invoke-Action 'new_workspace'
        Wait-Until { (Get-ActivePane).cwd } 15000 'the new workspace''s shell' | Out-Null
        Wait-Prompt
        $null = New-TestTab
        $null = New-TestTab
        $ids = @((Get-Tabs).id)

        Test-Case 'double-clicking a tab edits its name in place; Enter keeps it' {
            Click-At (Get-Tabs)[0].rect -Clicks 2
            $editing = (Get-State).rename.active
            Send-Keys @('text:build')
            Send-Keys @('Return')
            $t = Get-TabById $ids[0]
            @(($editing -and $t.name -eq 'build' -and $t.label -eq 'build' -and -not (Get-State).rename.active),
              "editing=$editing name='$($t.name)' label='$($t.label)'")
        }
        Test-Case 'Escape cancels a rename (rename_tab), and an empty name goes back to automatic' {
            $null = Invoke-Action 'rename_tab'
            Send-Keys @('text:nope')
            Send-Keys @('Escape')
            $kept = (Get-TabById $ids[0]).name
            $null = Invoke-Action 'rename_tab'
            Send-Keys @('Backspace')
            Send-Keys @('Return')
            $t = Get-TabById $ids[0]
            @(($kept -eq 'build' -and $t.name -eq '' -and $t.label -ne ''), "after Escape '$kept'; after empty '$($t.name)' label '$($t.label)'")
        }
        Test-Case 'right-clicking a tab opens its menu; a colour swatch colours the tab' {
            $null = Invoke-Action 'rename_tab'; Send-Keys @('text:build'); Send-Keys @('Return')
            Click-At (Get-TabById $ids[1]).rect -Button 3
            $menu = Get-Menu
            $row = Get-Row 'colors'
            $labels = ($menu.rows | ForEach-Object label) -join ', '
            $null = Add-Shot 'ip202-menu' 'The tab menu'
            Click-At $row.cells[6]
            $t = Get-TabById $ids[1]
            @(($menu.open -and $menu.tab_id -eq $ids[1] -and $t.color -eq 'blue' -and -not (Get-Menu).open),
              "rows: $labels; colour '$($t.color)'")
        }
        Test-Case 'the tab menu works from the keyboard (tab_menu, arrows, Enter) and sets an icon' {
            $null = Invoke-Action 'tab_menu'
            $menu = Get-Menu
            $iconRow = [array]::IndexOf(@($menu.rows.kind), 'icons')
            for ($i = 0; $i -lt $iconRow; $i++) { Send-Keys @('Down') }
            Send-Keys @('Right'); Send-Keys @('Right'); Send-Keys @('Right')
            Send-Keys @('Return')
            $t = (Get-Tabs) | Where-Object active
            @(($menu.open -and $t.icon -eq 'server' -and -not (Get-Menu).open), "icon '$($t.icon)' (row $iconRow)")
        }
        Add-Shot 'ip202-styled' 'Named, coloured and iconed tabs'
        Test-Case 'pinning moves a tab to the left as a compact tab and keeps its shell' {
            $pane = @(Get-TabPanes $ids[2])[0].id
            $null = Invoke-Action 'next_tab'
            $null = Invoke-Action 'next_tab'
            $active = (Get-Tabs | Where-Object active).id
            $null = Invoke-Action 'pin_tab'
            $tabs = Get-Tabs
            @(($active -eq $ids[2] -and $tabs[0].id -eq $ids[2] -and $tabs[0].pinned -and
               $tabs[0].rect.w -lt $tabs[1].rect.w -and (Get-TabPanes $ids[2])[0].id -eq $pane),
              "order $(($tabs.id) -join ','); widths $($tabs[0].rect.w) / $($tabs[1].rect.w)")
        }
        Add-Shot 'ip202-pinned' 'A pinned tab at the left'
        Test-Case 'dragging a tab reorders it, and the pane keeps its shell' {
            $before = @((Get-Tabs).id)            # pinned, build, blue
            $panes = @((Get-State).panes | ForEach-Object id)
            $from = (Get-Tabs)[2].rect
            $to = (Get-Tabs)[1].rect
            Click-At $from -Action 'down'
            Click-At $from -Action 'move' -Dx -20
            Click-At $to -Action 'move'
            Click-At $to -Action 'up'
            $after = @((Get-Tabs).id)
            $panesAfter = @((Get-State).panes | ForEach-Object id)
            @(($after[1] -eq $before[2] -and $after[2] -eq $before[1] -and
               (Compare-Object $panes $panesAfter) -eq $null), "before $($before -join ','); after $($after -join ',')")
        }
        Test-Case 'a tab cannot be dragged into the pinned group' {
            $from = (Get-Tabs)[1].rect
            $to = (Get-Tabs)[0].rect
            Click-At $from -Action 'down'
            Click-At $from -Action 'move' -Dx -20
            Click-At $to -Action 'move'
            Click-At $to -Action 'up'
            $tabs = Get-Tabs
            @(($tabs[0].pinned -and $tabs[0].id -eq $ids[2]), "order $(($tabs.id) -join ',')")
        }
        Test-Case 'move_tab_left / move_tab_right reorder from the keyboard' {
            $null = Invoke-Action 'next_tab'   # select the last tab
            $last = (Get-Tabs | Where-Object active)
            $null = Invoke-Action 'move_tab_left'
            $moved = (Get-Tabs | Where-Object active)
            $null = Invoke-Action 'move_tab_right'
            $back = (Get-Tabs | Where-Object active)
            @(($moved.id -eq $last.id -and $moved.index -eq $last.index - 1 -and $back.index -eq $last.index),
              "index $($last.index) -> $($moved.index) -> $($back.index)")
        }
        Test-Case 'Close other tabs keeps the pinned tab, and the closed ones can be reopened' {
            $keep = (Get-Tabs | Where-Object { -not $_.pinned } | Select-Object -First 1).id
            # Open the menu on $keep and use its "Close other tabs".
            Click-At (Get-TabById $keep).rect -Button 3
            Click-At (Get-Row 'close_others').rect
            $tabs = Get-Tabs
            $ok = $tabs.Count -eq 2 -and ($tabs.id -contains $ids[2]) -and ($tabs.id -contains $keep)
            $null = Invoke-Action 'reopen_tab'
            $reopened = (Get-Tabs).Count
            @(($ok -and $reopened -eq 3), "left $(($tabs.id) -join ','); after reopen $reopened tabs")
        }
        Test-Case 'move_pane_to_new_tab gives a pane its own tab with the same shell' {
            $null = Invoke-Action 'split_right'
            Wait-Until { @(Get-TabPanes (Get-Tabs | Where-Object active).id).Count -eq 2 } 8000 'the split' | Out-Null
            Wait-Prompt
            Send-Shell 'Write-Output moved-pane-marker'
            Wait-Until { (Read-Screen) -match 'moved-pane-marker' } 8000 'the marker' | Out-Null
            $pane = (Get-ActivePane).id
            $tabsBefore = (Get-Tabs).Count
            $null = Invoke-Action 'move_pane_to_new_tab'
            $tab = Get-Tabs | Where-Object active
            Start-Sleep -Milliseconds 200
            @(((Get-Tabs).Count -eq $tabsBefore + 1 -and (Get-ActivePane).id -eq $pane -and $tab.pane_count -eq 1 -and
               (Read-Screen) -match 'moved-pane-marker'), "tabs $tabsBefore -> $((Get-Tabs).Count); pane $pane in tab $($tab.id)")
        }
        Test-Case 'move_pane_to_prev_tab joins the previous tab and removes the emptied one' {
            $pane = (Get-ActivePane).id
            $count = (Get-Tabs).Count
            $null = Invoke-Action 'move_pane_to_prev_tab'
            $tab = Get-Tabs | Where-Object active
            @(((Get-Tabs).Count -eq $count - 1 -and $tab.pane_count -eq 2 -and (Get-ActivePane).id -eq $pane),
              "tabs $count -> $((Get-Tabs).Count); active tab has $($tab.pane_count) panes")
        }
        Test-Case 'equalize_panes gives side-by-side panes equal widths' {
            $null = Invoke-Action 'split_right'
            Wait-Until { (Get-Tabs | Where-Object active).pane_count -eq 3 } 8000 'the third pane' | Out-Null
            $null = Invoke-Action 'equalize_panes'
            $tabId = (Get-Tabs | Where-Object active).id
            $w = @(Get-TabPanes $tabId | ForEach-Object w)
            $spread = ($w | Measure-Object -Maximum -Minimum)
            @(($w.Count -eq 3 -and ($spread.Maximum - $spread.Minimum) -le 10), "widths $($w -join ', ')")
        }
        Test-Case 'rotate_panes moves each pane one position on; rotate_panes_reverse undoes it' {
            $tabId = (Get-Tabs | Where-Object active).id
            $order = { @(Get-TabPanes $tabId | Sort-Object x | ForEach-Object id) }
            $before = & $order
            $null = Invoke-Action 'rotate_panes'
            $after = & $order
            $null = Invoke-Action 'rotate_panes_reverse'
            $back = & $order
            @(($after[1] -eq $before[0] -and $after[2] -eq $before[1] -and $after[0] -eq $before[2] -and
               ($back -join ',') -eq ($before -join ',')), "before $($before -join ','); after $($after -join ','); back $($back -join ',')")
        }
        Test-Case 'layout_grid makes a 2x2 grid, adding a pane in the same folder' {
            $cwd = (Get-ActivePane).cwd
            $null = Invoke-Action 'layout_grid'
            $tabId = (Get-Tabs | Where-Object active).id
            $panes = Wait-Until { $p = @(Get-TabPanes $tabId); if ($p.Count -eq 4 -and ($p | Where-Object cwd)) { $p } } 15000 'four panes'
            $xs = @($panes | ForEach-Object x | Sort-Object -Unique)
            $ys = @($panes | ForEach-Object y | Sort-Object -Unique)
            $new = $panes | Sort-Object id | Select-Object -Last 1
            @(($xs.Count -eq 2 -and $ys.Count -eq 2 -and $new.cwd -eq $cwd), "x $($xs -join ','); y $($ys -join ','); new pane in '$($new.cwd)'")
        }
        Add-Shot 'ip202-grid' 'layout_grid: a 2x2 grid'
        Test-Case 'layout_main_stack puts the focused pane large on the left and stacks the rest' {
            $focus = (Get-ActivePane).id
            $null = Invoke-Action 'layout_main_stack'
            $tabId = (Get-Tabs | Where-Object active).id
            $panes = @(Get-TabPanes $tabId)
            $main = $panes | Where-Object id -eq $focus
            $rest = @($panes | Where-Object id -ne $focus)
            $xs = @($rest | ForEach-Object x | Sort-Object -Unique)
            @(($main.x -lt $rest[0].x -and $xs.Count -eq 1 -and $main.w -gt $rest[0].w -and (Get-ActivePane).id -eq $focus),
              "main x=$($main.x) w=$($main.w); stack x=$($xs -join ',') w=$($rest[0].w)")
        }
        Test-Case 'save_layout_preset asks for a name and saves the shape; the palette applies it in another tab' {
            $null = Invoke-Action 'save_layout_preset'
            $prompt = (Get-State).palette_prompt
            Send-Keys @('text:verify-four')
            Send-Keys @('Return')
            $file = Join-Path $ConfigDir 'layout_presets.toml'
            $saved = (Test-Path $file) -and ((Get-Content -Raw $file) -match 'verify-four')
            $null = New-TestTab
            $null = Invoke-Action 'command_palette'
            Send-Keys @('text:Layout: verify-four')
            Send-Keys @('Return')
            $tabId = (Get-Tabs | Where-Object active).id
            $count = Wait-Until { $n = @(Get-TabPanes $tabId).Count; if ($n -eq 4) { $n } } 15000 'four panes from the preset'
            @(($prompt -and $saved -and $count -eq 4), "prompt=$prompt saved=$saved panes=$count")
        }
        Test-Case 'a tab with a running command reports running activity' {
            $tabId = (Get-Tabs | Where-Object active).id
            Send-Shell 'Start-Sleep -Seconds 4'
            $null = Invoke-Action 'prev_tab'
            $t = Wait-Until { $x = Get-TabById $tabId; if ($x.activity -eq 'running') { $x } } 4000 'running activity'
            Wait-Until { (Get-TabById $tabId).activity -ne 'running' } 8000 'the command to end' | Out-Null
            @(($t.activity -eq 'running'), "activity '$($t.activity)', then '$((Get-TabById $tabId).activity)'")
        }
        Test-Case 'the tab menu moves a tab to another workspace' {
            $tab = (Get-Tabs | Where-Object active).id
            $count = (Get-Tabs).Count
            Click-At (Get-TabById $tab).rect -Button 3
            $row = (Get-Menu).rows | Where-Object { $_.kind -eq 'move_workspace' } | Select-Object -First 1
            Click-At $row.rect
            $ws = @((Get-State).workspaces) | Where-Object active
            @(($row -and (Get-TabById $tab) -and $ws.tab_count -ge 2 -and
               ((@((Get-State).workspaces) | Where-Object { -not $_.active } | Select-Object -Last 1).tab_count -eq $count - 1)),
              "row '$($row.label)'; now in '$($ws.name)' with $($ws.tab_count) tabs")
        }
    }

    # ------------------------------------------------------------- IP-203 --
    if (Want 'IP-203') {
        Start-Section 'IP-203' 'notification inbox'
        function Get-Inbox { (Get-State).inbox }
        function Get-TabOfPane([int] $PaneId) { ((Get-State).panes | Where-Object id -eq $PaneId).tab_id }
        Set-Focus $true
        $home203 = New-TestTab
        $src = New-TestTab
        $srcTab = Get-TabOfPane $src
        $null = Invoke-Action 'prev_tab'
        $before = @((Get-Inbox).entries).Count

        Test-Case 'a notification from a background tab stays in the inbox, unread, on its tab' {
            Send-Feed "$Esc]9;Build finished in 42s$Bel" $src
            Send-Feed "$Esc]777;notify;Tests;3 failed$Bel" $src
            $inbox = Wait-Until { $x = Get-Inbox; if (@($x.entries).Count -ge $before + 2) { $x } } 5000 'two inbox entries'
            $e = @($inbox.entries)[0..1]
            $tab = (Get-State).tabs | Where-Object id -eq $srcTab
            @(($e[0].title -eq 'Tests' -and $e[0].body -eq '3 failed' -and $e[1].body -match 'Build finished' -and
               -not $e[0].read -and -not $e[1].read -and $e[0].pane_id -eq $src -and $tab.unread -eq 2),
              "newest '$($e[0].title): $($e[0].body)'; tab unread $($tab.unread); total unread $($inbox.unread)")
        }
        Test-Case 'a blocked program goes in the inbox too' {
            Send-Feed (Format-Status blocked 'agent' 'Apply 2 changes?' -Kind permission) $src
            $e = Wait-Until { $x = @((Get-Inbox).entries)[0]; if ($x.kind -eq 'blocked') { $x } } 5000 'the blocked entry'
            Send-Feed (Format-Status idle 'agent') $src
            @(($e.title -eq 'Blocked' -and $e.body -match 'Apply 2 changes' -and -not $e.read), "'$($e.title): $($e.body)'")
        }
        Test-Case 'notification_inbox lists them newest first; Enter goes to the source pane and marks it read' {
            $null = Invoke-Action 'notification_inbox'
            $st = Get-State
            $first = @($st.palette.results)[0]
            Add-Shot 'ip203-inbox' 'The notification inbox'
            $id = @($st.inbox.entries)[0].id
            Send-Keys @('Return')
            $after = Get-State
            $entry = @($after.inbox.entries) | Where-Object id -eq $id
            @(($st.inbox.open -and $first.label -match '^\u25CF Blocked' -and $first.detail -match '^Tab \d+  \d\d:\d\d$' -and
               (Get-ActivePane).id -eq $src -and $entry.read -and -not $after.inbox.open),
              "first row '$($first.label)' / '$($first.detail)'; active pane $((Get-ActivePane).id)")
        }
        Test-Case 'looking at the pane marks the rest of its notifications read' {
            $tab = (Get-State).tabs | Where-Object id -eq $srcTab
            @(($tab.unread -eq 0 -and @((Get-Inbox).entries | Where-Object { $_.pane_id -eq $src -and -not $_.read }).Count -eq 0),
              "tab unread $($tab.unread)")
        }
        Test-Case 'a notification in the pane you are looking at arrives already read' {
            Send-Feed "$Esc]9;Seen here$Bel" $src
            $e = Wait-Until { $x = @((Get-Inbox).entries)[0]; if ($x.body -eq 'Seen here') { $x } } 5000 'the entry'
            @(($e.read), "read $($e.read)")
        }
        Test-Case 'Delete dismisses an entry; Ctrl+R marks all read' {
            $null = Invoke-Action 'prev_tab'
            Send-Feed "$Esc]9;one$Bel" $src
            Send-Feed "$Esc]9;two$Bel" $src
            Wait-Until { @((Get-Inbox).entries)[0].body -eq 'two' } 5000 'two entries' | Out-Null
            $count = @((Get-Inbox).entries).Count
            $null = Invoke-Action 'notification_inbox'
            Send-Keys @('Delete')
            $afterDelete = Get-Inbox
            Send-Keys @('Ctrl+R')
            $afterRead = Get-Inbox
            Send-Keys @('Escape')
            @((@($afterDelete.entries).Count -eq $count - 1 -and @($afterDelete.entries)[0].body -eq 'one' -and
               $afterDelete.unread -ge 1 -and $afterRead.unread -eq 0),
              "entries $count -> $(@($afterDelete.entries).Count); unread after Ctrl+R $($afterRead.unread)")
        }
        Test-Case 'notifications from a closed tab stay; going to one says the pane was closed' {
            $gone = New-TestTab
            $null = Invoke-Action 'prev_tab'
            Send-Feed "$Esc]9;from a closed tab$Bel" $gone
            Wait-Until { @((Get-Inbox).entries)[0].body -eq 'from a closed tab' } 5000 'the entry' | Out-Null
            $null = Invoke-Action 'next_tab'
            $null = Invoke-Action 'close_tab'
            $active = (Get-ActivePane).id
            $null = Invoke-Action 'notification_inbox'
            $row = @((Get-State).palette.results)[0]
            Send-Keys @('Return')
            $e = @((Get-Inbox).entries)[0]
            @(($row.detail -match '^closed' -and $e.body -eq 'from a closed tab' -and $e.read -and (Get-ActivePane).id -eq $active),
              "row detail '$($row.detail)'; active pane unchanged $((Get-ActivePane).id -eq $active)")
        }
        Test-Case 'mark_notifications_read and clear_notifications' {
            $null = Invoke-Action 'prev_tab'
            Send-Feed "$Esc]9;again$Bel" $src
            Wait-Until { (Get-Inbox).unread -ge 1 } 5000 'an unread entry' | Out-Null
            $null = Invoke-Action 'mark_notifications_read'
            $unread = (Get-Inbox).unread
            $null = Invoke-Action 'clear_notifications'
            $left = @((Get-Inbox).entries).Count
            @(($unread -eq 0 -and $left -eq 0), "unread $unread; entries left $left")
        }
        Set-Focus $null
    }

    # ------------------------------------------------------------- IP-205 --
    if (Want 'IP-205') {
        Start-Section 'IP-205' 'recording and export'
        $Out205 = Join-Path $OutDir 'ip205'
        $null = New-Item -ItemType Directory -Force $Out205
        # Checks a cast the way a player reads it: a v2 header, then
        # [time, code, data] lines with times that never go back.
        $CastCheck = Join-Path $Out205 'check_cast.py'
        Set-Content -Encoding utf8 $CastCheck @'
import json, sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
head = json.loads(lines[0])
assert head["version"] == 2 and head["width"] > 0 and head["height"] > 0, head
last, out, codes = 0.0, [], set()
for raw in lines[1:]:
    t, code, data = json.loads(raw)
    assert isinstance(t, float) and t >= last, (t, last)
    assert code in ("o", "i", "r") and isinstance(data, str), raw
    last = t
    codes.add(code)
    if code == "o":
        out.append(data)
sys.stdout.reconfigure(encoding="utf-8")
print(json.dumps({"events": len(lines) - 1, "codes": sorted(codes), "output": "".join(out)}))
'@
        function Read-Cast([string] $Path) {
            $json = (& python -I $CastCheck $Path | Out-String)
            if ($LASTEXITCODE -ne 0) { throw "invalid cast $Path" }
            $json | ConvertFrom-Json
        }
        function Get-Rec { (Get-State).recording }
        function Set-Dialog([string] $Answer = '', [string] $SavePath = '') {
            $null = Invoke-Termica 'automation_dialog' @{ answer = $Answer; save_path = $SavePath }
        }
        $null = New-TestTab

        Test-Case 'toggle_recording records the active pane and shows a REC badge' {
            $null = Invoke-Action 'toggle_recording'
            $r = Get-Rec
            Send-Shell 'Write-Output ("rec-marker-" + 205); Write-Output "wide: $([char]0x6F22)$([char]0x5B57) done"'
            Wait-Until { (Read-Screen) -match 'rec-marker-205' } 8000 'the marker' | Out-Null
            Wait-Prompt
            Start-Sleep -Milliseconds 1200
            Add-Shot 'ip205-recording' 'Recording: the REC badge'
            @(($r.active -and $r.pane_id -eq (Get-ActivePane).id -and $r.path -match 'recordings[\\/]termica-\d{8}-\d{6}\.cast$'),
              "path $($r.path)")
        }
        Test-Case 'stopping saves a valid asciinema v2 cast with the output, wide characters and no keystrokes' {
            $dest = Join-Path $Out205 'rec.cast'
            $working = (Get-Rec).path
            Set-Dialog -SavePath $dest
            $null = Invoke-Action 'toggle_recording'
            $cast = Read-Cast $dest
            $wide = "wide: $([char]0x6F22)$([char]0x5B57) done"
            @((-not (Get-Rec).active -and $cast.output -match 'rec-marker-205' -and $cast.output.Contains($wide) -and
               ($cast.codes -notcontains 'i') -and -not (Test-Path $working)),
              "$($cast.events) events, codes $($cast.codes -join ','); working file removed $(-not (Test-Path $working))")
        }
        Test-Case 'a recording with a secret in it offers redaction; Redact and save masks it' {
            $null = Invoke-Action 'toggle_recording'
            Send-Shell ('Write-Output ("GITHUB_TOKEN=" + "ghp_" + "0123456789abcdefghijklmnopqrstuvwxyz")')
            Wait-Until { (Read-Screen) -match 'GITHUB_TOKEN=ghp_' } 8000 'the token' | Out-Null
            Wait-Prompt
            $dest = Join-Path $Out205 'redacted.cast'
            Set-Dialog -Answer 'Redact and save' -SavePath $dest
            $null = Invoke-Action 'toggle_recording'
            $raw = Get-Content -Raw $dest
            $cast = Read-Cast $dest
            @(($raw -notmatch 'ghp_0123456789' -and $cast.output -match 'GITHUB_TOKEN=\[REDACTED\]'), "events $($cast.events)")
        }
        Test-Case '"Keep in folder" leaves the recording in the recordings folder' {
            $null = Invoke-Action 'toggle_recording'
            Send-Shell 'Write-Output "password=correct-horse-battery"'
            Wait-Prompt
            $working = (Get-Rec).path
            Set-Dialog -Answer 'Keep in folder'
            $null = Invoke-Action 'toggle_recording'
            $ok = (Test-Path $working) -and ((Get-Content -Raw $working) -match 'correct-horse-battery')
            if (Test-Path $working) { [IO.File]::Delete($working) }
            @($ok, "kept $working")
        }
        Test-Case 'recording a burst of output loses nothing and the window keeps answering' {
            $dest = Join-Path $Out205 'burst.cast'
            $null = Invoke-Action 'toggle_recording'
            Send-Shell '1..20000 | ForEach-Object { "burst line $_ abcdefghijklmnopqrstuvwxyz" }'
            $sw = [Diagnostics.Stopwatch]::StartNew()
            $slowest = 0
            while (-not ((Read-Screen) -match 'burst line 20000') -and $sw.ElapsedMilliseconds -lt 60000) {
                $t = [Diagnostics.Stopwatch]::StartNew(); $null = Invoke-Termica 'ping'; $slowest = [Math]::Max($slowest, $t.ElapsedMilliseconds)
                Start-Sleep -Milliseconds 100
            }
            Wait-Prompt
            Set-Dialog -SavePath $dest
            $null = Invoke-Action 'toggle_recording'
            $cast = Read-Cast $dest
            $missing = @(1, 5000, 10000, 15000, 20000 | Where-Object { -not $cast.output.Contains("burst line $_ abc") })
            @(($missing.Count -eq 0 -and $slowest -lt 1000), "$($cast.events) events, $([Math]::Round((Get-Item $dest).Length / 1MB, 1)) MB; slowest ping $slowest ms; missing $($missing -join ',')")
        }
        Test-Case 'save_screen saves the visible pane as a PNG of the pane''s size' {
            $dest = Join-Path $Out205 'screen.png'
            Send-Feed "$Esc[2J$Esc[H$Esc[1;31mred bold$Esc[0m plain"
            Set-Dialog -SavePath $dest
            $null = Invoke-Action 'save_screen'
            $pane = Get-ActivePane
            $b = [IO.File]::ReadAllBytes($dest)
            $w = ([int]$b[16] -shl 24) -bor ([int]$b[17] -shl 16) -bor ([int]$b[18] -shl 8) -bor $b[19]
            $h = ([int]$b[20] -shl 24) -bor ([int]$b[21] -shl 16) -bor ([int]$b[22] -shl 8) -bor $b[23]
            @(($b[1] -eq 0x50 -and $b[2] -eq 0x4E -and $b[3] -eq 0x47 -and $w -eq $pane.w -and $h -eq $pane.h),
              "PNG ${w}x$h; pane $($pane.w)x$($pane.h)")
        }
        Test-Case 'save_screen as HTML keeps colours, underline styles and wide characters' {
            $dest = Join-Path $Out205 'screen.html'
            Send-Feed "$Esc[2J$Esc[H$Esc[38;2;255;0;0mtrue-red$Esc[0m $Esc[4:3mcurly$Esc[0m $Esc[21mdouble$Esc[0m $Esc[4mstraight$Esc[0m $([char]0x6F22)$([char]0x5B57)|"
            Set-Dialog -SavePath $dest
            $null = Invoke-Action 'save_screen'
            $html = Get-Content -Raw -Encoding utf8 $dest
            $checks = [ordered]@{
                colour   = $html -match '(?i)#ff0000|rgb\(255, ?0, ?0\)'
                curly    = $html -match '(?i)wavy'
                double   = $html -match '(?i)double'
                straight = $html -match '(?i)underline'
                wide     = [Net.WebUtility]::HtmlDecode($html).Contains("$([char]0x6F22)$([char]0x5B57)|")   # entities or literal, no spacer
            }
            @((@($checks.Values | Where-Object { -not $_ }).Count -eq 0), (($checks.GetEnumerator() | ForEach-Object { "$($_.Key) $($_.Value)" }) -join '; '))
        }
        Test-Case 'save_scrollback with a secret: Redact and save masks it; Cancel writes nothing' {
            Send-Feed "AWS key AKIAIOSFODNN7EXAMPLE here`r`n"
            $dest = Join-Path $Out205 'scroll.txt'
            Set-Dialog -Answer 'Redact and save' -SavePath $dest
            $null = Invoke-Action 'save_scrollback'
            $text = Get-Content -Raw $dest
            $none = Join-Path $Out205 'cancelled.txt'
            Set-Dialog -Answer 'Cancel' -SavePath $none
            $null = Invoke-Action 'save_scrollback'
            @(($text -match 'AWS key \[REDACTED\] here' -and $text -notmatch 'AKIAIOSFODNN7EXAMPLE' -and -not (Test-Path $none)),
              "masked $($text -match '\[REDACTED\]'); cancelled file absent $(-not (Test-Path $none))")
        }
        Test-Case 'a PNG with a visible secret warns first, since it cannot be redacted' {
            $none = Join-Path $Out205 'secret.png'
            Set-Dialog -Answer 'Cancel' -SavePath $none
            $null = Invoke-Action 'save_screen'
            $dest = Join-Path $Out205 'secret-anyway.png'
            Set-Dialog -Answer 'Save anyway' -SavePath $dest
            $null = Invoke-Action 'save_screen'
            @((-not (Test-Path $none) -and (Test-Path $dest)), "cancel wrote nothing; save anyway wrote $(Test-Path $dest)")
        }
    }

    # ------------------------------------------------------------- IP-204 --
    if (Want 'IP-204') {
        Start-Section 'IP-204' 'layout autosave and attach on launch'
        # Its own config folder and windows; the main test window is untouched.
        $A204 = Join-Path $OutDir 'appdata-204'
        $C204 = Join-Path $A204 'termica'
        $null = New-Item -ItemType Directory -Force $C204
        Set-Content -Encoding utf8 (Join-Path $C204 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = "\\\\.\\pipe\\" .. (os.getenv("TV204_PIPE") or "termica-verify204-daemon")
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.terminal.autosave = os.getenv("TV204_AUTOSAVE") ~= "0"
config.terminal.autosave_seconds = 5
config.terminal.attach = os.getenv("TV204_ATTACH") or ""
config.font.size = 11
return config
"@
        $AutosaveFile = Join-Path $C204 'sessions\session-autosave.bin'
        $MainPipe = $Pipe
        $Started204 = [System.Collections.Generic.List[object]]::new()
        $script:Run204 = 0
        function Start-Instance([string[]] $ArgList = @(), [string] $Autosave = '1', [string] $Attach = '') {
            $script:Run204++
            $name = "termica-verify204-$PID-$script:Run204"
            $saved = @{ A = $env:APPDATA; T = $env:TERMICA_AUTOMATION; P = $env:TV204_PIPE; S = $env:TV204_AUTOSAVE; X = $env:TV204_ATTACH }
            try {
                $env:APPDATA = $A204; $env:TERMICA_AUTOMATION = '1'; $env:TV204_PIPE = $name
                $env:TV204_AUTOSAVE = $Autosave; $env:TV204_ATTACH = $Attach
                $sp = @{ FilePath = $Exe; WorkingDirectory = $Repo; PassThru = $true
                         RedirectStandardError = (Join-Path $OutDir "stderr-204-$script:Run204.txt") }
                if ($ArgList.Count) { $sp.ArgumentList = $ArgList }
                $p = Start-Process @sp
            } finally {
                $env:APPDATA = $saved.A; $env:TERMICA_AUTOMATION = $saved.T; $env:TV204_PIPE = $saved.P
                $env:TV204_AUTOSAVE = $saved.S; $env:TV204_ATTACH = $saved.X
            }
            $Started204.Add($p)
            $script:Pipe = $name
            Wait-Until { Invoke-Termica 'ping' } 20000 'the instance''s pipe' | Out-Null
            return [pscustomobject]@{ Proc = $p; Pipe = $name }
        }
        function Use-Instance($I) { $script:Pipe = $I.Pipe }
        function Stop-Instance($I) {
            Use-Instance $I
            try { $null = Invoke-Action 'quit' } catch { }
            if (-not $I.Proc.WaitForExit(15000)) { Stop-Process -Id $I.Proc.Id -Force; throw "instance $($I.Proc.Id) did not quit" }
        }
        function Get-AllPanes { @((Get-State).panes) }
        try {
            $a = $null
            Test-Case 'with terminal.autosave on, the layout is saved while termica runs' {
                if (Test-Path $AutosaveFile) { Remove-Item $AutosaveFile }
                $script:a = Start-Instance
                Wait-Until { (Get-ActivePane).cwd } 20000 'the shell' | Out-Null
                $null = Invoke-Action 'new_tab'
                Wait-Until { @((Get-State).tabs).Count -eq 2 } 8000 'the second tab' | Out-Null
                # (The tab strip, and so renaming, needs two tabs.)
                $null = Invoke-Action 'rename_tab'; Send-Keys @('text:kept'); Send-Keys @('Return')
                $null = Invoke-Action 'split_right'
                Wait-Until { (Get-AllPanes).Count -eq 3 -and @((Get-AllPanes) | Where-Object cwd).Count -eq 3 } 20000 'three shells' | Out-Null
                $first = (Get-State).autosave.saves
                $s = Wait-Until { $x = (Get-State).autosave; if ($x.saves -gt $first) { $x } } 12000 'a periodic save'
                @(($s.enabled -and $s.owner -and (Test-Path $AutosaveFile)), "saves $first -> $($s.saves); owner $($s.owner)")
            }
            Test-Case 'a second window neither restores the autosave nor writes it' {
                $b = Start-Instance
                $st = Get-State
                $tabs = @($st.tabs).Count
                Start-Sleep -Seconds 6
                $st2 = Get-State
                Stop-Instance $b
                @((-not $st.autosave.restored -and -not $st2.autosave.owner -and $st2.autosave.saves -eq 0 -and $tabs -eq 1),
                  "restored $($st.autosave.restored); owner $($st2.autosave.owner); saves $($st2.autosave.saves); tabs $tabs")
            }
            Test-Case 'quitting saves; the next launch restores the tabs, names and splits with new shells' {
                Stop-Instance $script:a
                $len = (Get-Item $AutosaveFile).Length
                $script:a = Start-Instance
                $st = Wait-Until { $x = Get-State; if (@($x.panes | Where-Object cwd).Count -eq 3) { $x } } 20000 'the restored shells'
                $labels = @($st.tabs | ForEach-Object label)
                $Started204 | Out-Null
                @(($st.autosave.restored -and @($st.tabs).Count -eq 2 -and $labels -contains 'kept' -and @($st.panes).Count -eq 3 -and $len -gt 0),
                  "restored $($st.autosave.restored); tabs $($labels -join ', '); panes $(@($st.panes).Count)")
            }
            Add-Shot 'ip204-restored' 'Restored from the autosave'
            Test-Case 'closing every tab removes the autosave, so the next launch starts fresh' {
                Use-Instance $script:a
                $p = $script:a.Proc
                for ($i = 0; $i -lt 6 -and -not $p.HasExited; $i++) {
                    try { $null = Invoke-Action 'close_tab' } catch { }
                    Start-Sleep -Milliseconds 300
                }
                $exited = $p.WaitForExit(10000)
                $gone = -not (Test-Path $AutosaveFile)
                $script:a = Start-Instance
                $st = Get-State
                @(($exited -and $gone -and -not $st.autosave.restored -and @($st.tabs).Count -eq 1),
                  "exited $exited; file gone $gone; restored $($st.autosave.restored); tabs $(@($st.tabs).Count)")
            }
            Test-Case 'with terminal.autosave off, nothing is restored or written' {
                Use-Instance $script:a
                $null = Invoke-Action 'new_tab'
                Wait-Until { @((Get-State).tabs).Count -eq 2 } 8000 'the second tab' | Out-Null
                Stop-Instance $script:a
                $before = (Get-Item $AutosaveFile).LastWriteTimeUtc
                $off = Start-Instance -Autosave '0'
                $st = Get-State
                Start-Sleep -Seconds 6
                $st2 = Get-State
                Stop-Instance $off
                $after = (Get-Item $AutosaveFile).LastWriteTimeUtc
                @((-not $st.autosave.enabled -and -not $st.autosave.restored -and @($st.tabs).Count -eq 1 -and
                   $st2.autosave.saves -eq 0 -and $before -eq $after),
                  "enabled $($st.autosave.enabled); tabs $(@($st.tabs).Count); file unchanged $($before -eq $after)")
            }
            Test-Case '--fresh skips the autosave once' {
                $f = Start-Instance -ArgList @('--fresh')
                $st = Get-State
                Stop-Instance $f
                @((-not $st.autosave.restored -and @($st.tabs).Count -eq 1), "restored $($st.autosave.restored); tabs $(@($st.tabs).Count)")
            }
            Test-Case 'terminal.attach attaches to a running mux session on launch' {
                $mux = "verify204-$PID"
                $old = $env:APPDATA
                try {
                    $env:APPDATA = $A204
                    & $Exe mux start $mux | Out-Null
                } finally { $env:APPDATA = $old }
                # termica writes to the console directly, so `mux ls` cannot be captured here.
                Start-Sleep -Seconds 2
                $i = Start-Instance -Attach $mux
                $st = Wait-Until { $x = Get-State; if ($x.autosave.mux -and @($x.panes).Count -ge 1) { $x } } 15000 'the mux attach'
                Stop-Instance $i
                $env:APPDATA = $A204
                try { & $Exe mux kill $mux | Out-Null } finally { $env:APPDATA = $old }
                @(($st.autosave.attached -and $st.autosave.mux -and -not $st.autosave.restored), "attached $($st.autosave.attached)")
            }
            Test-Case 'killing the attached mux session: the window says the session ended, then closes' {
                $mux = "verify204k-$PID"
                $old = $env:APPDATA
                try { $env:APPDATA = $A204; & $Exe mux start $mux | Out-Null } finally { $env:APPDATA = $old }
                Start-Sleep -Seconds 2
                $i = Start-Instance -Attach $mux
                Wait-Until { $x = Get-State; if ($x.autosave.mux -and @($x.panes).Count -ge 1) { $x } } 15000 'the mux attach' | Out-Null
                $null = Invoke-Termica 'automation_dialog' @{ answer = 'Close' }
                $killed = ''
                try { $env:APPDATA = $A204; $killed = (& $Exe mux kill $mux | Out-String).Trim() } finally { $env:APPDATA = $old }
                $exited = $i.Proc.WaitForExit(15000)
                $err = Get-Content -Raw (Join-Path $OutDir "stderr-204-$script:Run204.txt") -ErrorAction SilentlyContinue
                @(($exited -and $err -match [regex]::Escape("Mux session '$mux' ended") -and $killed -eq "killed mux session '$mux'"),
                  "exited $exited; kill printed '$killed'; stderr '$(($err -split "`n" | Select-Object -Last 2) -join ' / ')'")
            }
            Test-Case 'terminal.attach falls back to a normal window when the session is not running' {
                $i = Start-Instance -Attach "verify204-missing-$PID" -ArgList @('--fresh')
                $st = Get-State
                Stop-Instance $i
                $i = Start-Instance -Attach "verify204-missing-$PID"
                $st2 = Get-State
                Stop-Instance $i
                @((-not $st2.autosave.attached -and -not $st2.autosave.mux -and @($st2.tabs).Count -ge 1),
                  "attached $($st2.autosave.attached); mux $($st2.autosave.mux)")
            }
        } finally {
            foreach ($p in $Started204) { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue } }
            $script:Pipe = $MainPipe
        }
    }

    # ------------------------------------------------------------- IP-306 --
    if (Want 'IP-306') {
        Start-Section 'IP-306' 'agent approval queue and run ledger'
        # The main window runs with approvals off (it types through send_text);
        # this section starts its own window with the default, approvals on.
        Test-Case 'with agent_approval = "off", send_text runs as in 0.5 and is still recorded' {
            $mark = "verify306-off-$PID"
            Send-Shell "Write-Output $mark"
            Wait-Until { (Read-Screen) -match $mark } 8000 'the typed command' | Out-Null
            $hit = @((Get-State).approvals.ledger | Where-Object { $_.command -match $mark -and $_.state -eq 'sent' })
            @(($hit.Count -ge 1), "ledger entries for the send: $($hit.Count)")
        }
        $A306 = Join-Path $OutDir 'appdata-306'
        $C306 = Join-Path $A306 'termica'
        $null = New-Item -ItemType Directory -Force $C306
        $Pipe306 = "termica-verify306-$PID"
        Set-Content -Encoding utf8 (Join-Path $C306 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = $(Lua-String "\\.\pipe\$Pipe306")
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.terminal.agent_approval_timeout = 10
config.font.size = 11
return config
"@
        $LedgerFile = Join-Path $C306 'agent-ledger.jsonl'
        $MainPipe = $Pipe
        $Started306 = [System.Collections.Generic.List[object]]::new()
        function Start-306 {
            $saved = @{ A = $env:APPDATA; T = $env:TERMICA_AUTOMATION }
            try {
                $env:APPDATA = $A306; $env:TERMICA_AUTOMATION = '1'
                $p = Start-Process -FilePath $Exe -WorkingDirectory $Repo -PassThru `
                    -RedirectStandardError (Join-Path $OutDir "stderr-306-$($Started306.Count).txt")
            } finally { $env:APPDATA = $saved.A; $env:TERMICA_AUTOMATION = $saved.T }
            $Started306.Add($p)
            $script:Pipe = $Pipe306
            Wait-Until { Invoke-Termica 'ping' } 20000 'the IP-306 window' | Out-Null
            Wait-Until { (Get-ActivePane).cwd } 20000 'its shell' | Out-Null
            Wait-Prompt
            return $p
        }
        function Get-Approvals { (Get-State).approvals }
        function Get-Request([int] $Id) { @((Get-Approvals).requests) | Where-Object id -eq $Id | Select-Object -First 1 }
        # Types into the pane as the user would; keys are never gated.
        function Type-Line([string] $Line) { Send-Keys @("text:$Line"); Send-Keys @('Return') }
        function Wait-Armed { Wait-Until { (Get-Approvals).armed } 3000 'the card''s keys to arm' | Out-Null }
        try {
            $w = Start-306
            Test-Case 'by default approvals are on: send_text with submit returns pending and types nothing' {
                $mark = "verify306-held-$PID"
                $r = Invoke-Termica 'send_text' @{ text = "Write-Output $mark"; submit = $true }
                Start-Sleep -Milliseconds 400
                $q = Get-Request $r.pending
                $typed = (Read-Screen) -match $mark
                $script:Held = $r.pending
                @(($r.pending -gt 0 -and $q.state -eq 'pending' -and -not $typed -and (Get-Approvals).card -eq $r.pending),
                  "pending $($r.pending); state $($q.state); typed $typed")
            }
            Test-Case 'an approve key pressed within 500 ms of the card appearing does nothing' {
                $armed = (Get-Approvals).armed
                Send-Keys @('A')
                $q = Get-Request $script:Held
                @((-not $armed -and $q.state -eq 'pending'), "armed $armed; state $($q.state)")
            }
            Add-Shot 'ip306-card' 'The approval card for a held send_text'
            Test-Case 'once armed, A approves and the text is typed' {
                Wait-Armed
                Send-Keys @('A')
                $ok = Wait-Until { (Read-Screen) -match "verify306-held-$PID" } 8000 'the approved text'
                $r = Invoke-Termica 'approval_status' @{ request_id = $script:Held }
                @(($ok -and $r.state -eq 'approved' -and $r.decided_by -eq 'user'), "state $($r.state) by $($r.decided_by)")
            }
            Wait-Prompt
            Test-Case 'D denies: nothing is sent' {
                $mark = "verify306-denied-$PID"
                $r = Invoke-Termica 'send_text' @{ text = "Write-Output $mark"; submit = $true }
                Wait-Until { (Get-Approvals).card -eq $r.pending } 3000 'the card' | Out-Null
                Wait-Armed
                Send-Keys @('D')
                Start-Sleep -Milliseconds 500
                $s = Invoke-Termica 'approval_status' @{ request_id = $r.pending }
                @(($s.state -eq 'denied' -and (Read-Screen) -notmatch $mark), "state $($s.state)")
            }
            Test-Case 'a request from outside termica says so, and cannot be cancelled from outside' {
                $r = Invoke-Termica 'approval_request' @{ command = 'git status'; agent = 'verify'; cwd = $Repo }
                $q = Get-Request $r.request_id
                $cancel = 'accepted'
                try { $null = Invoke-Termica 'approval_cancel' @{ request_id = $r.request_id } } catch { $cancel = $_.Exception.Message }
                $after = Get-Request $r.request_id
                $script:Outside = $r.request_id
                @(($q.origin_pane -eq 0 -and $after.state -eq 'pending' -and $cancel -ne 'accepted'),
                  "origin pane $($q.origin_pane); cancel '$cancel'; state $($after.state)")
            }
            Test-Case 'a pending request expires after the timeout and counts as denied' {
                $s = Wait-Until { $x = Invoke-Termica 'approval_status' @{ request_id = $script:Outside }; if ($x.state -ne 'pending') { $x } } 15000 'the expiry'
                @(($s.state -eq 'expired' -and $s.decided_by -eq 'timeout'), "state $($s.state) by $($s.decided_by)")
            }
            Test-Case 'no timer runs while nothing is pending' {
                Start-Sleep -Milliseconds 300
                $a = Get-Approvals
                @((-not $a.timer -and @($a.requests | Where-Object state -eq 'pending').Count -eq 0), "timer $($a.timer)")
            }
            Test-Case 'the card shows a bidi override and a control character as <U+202E> and ^X' {
                $cmd = "echo safe" + [char]0x202E + "txt.exe" + [char]0x18
                $r = Invoke-Termica 'approval_request' @{ command = $cmd; agent = 'verify'; cwd = $Repo }
                Wait-Until { (Get-Approvals).card -eq $r.request_id } 3000 'the card' | Out-Null
                $script:Bidi = $r.request_id
                "request $($r.request_id); see the screenshot"
            }
            Add-Shot 'ip306-bidi' 'The card shows <U+202E> and ^X in place of the raw characters'
            Test-Case 'the origin is the pane whose process asked, even when it claims another tab' {
                Wait-Armed; Send-Keys @('D')
                $pane = (Get-ActivePane).id
                Type-Line "`$env:TERMICA_TAB_ID = '999'; `$r = & '$Exe' ctl approve --json --agent verify -- Write-Output verify306-origin | ConvertFrom-Json; & '$Exe' ctl approval-report `$r.request_id 7 50"
                $q = Wait-Until { @((Get-Approvals).requests) | Where-Object { $_.agent -eq 'verify' -and $_.state -eq 'pending' -and $_.origin_pane } | Select-Object -First 1 } 10000 'the request from the pane'
                $script:FromPane = $q.id
                @(($q.origin_pane -eq $pane), "origin pane $($q.origin_pane); active pane $pane")
            }
            Test-Case 'an approved command reports its exit code and duration to the ledger' {
                Wait-Armed; Send-Keys @('A')
                $e = Wait-Until { @((Get-Approvals).ledger) | Where-Object { $_.command -eq 'Write-Output verify306-origin' -and $null -ne $_.PSObject.Properties['exit_code'] } | Select-Object -First 1 } 10000 'the report'
                @(($e.exit_code -eq 7 -and $e.duration_ms -eq 50 -and $e.state -eq 'approved'), "exit $($e.exit_code); duration $($e.duration_ms); state $($e.state)")
            }
            Wait-Prompt
            Test-Case 'a pending request in a background tab: amber dot, and Ctrl+Shift+A reaches it' {
                $first = (Get-ActivePane).id
                $null = Invoke-Action 'new_tab'
                Wait-Until { (Get-ActivePane).id -ne $first -and (Get-ActivePane).cwd } 15000 'the second tab' | Out-Null
                Wait-Prompt
                $bgPane = (Get-ActivePane).id
                $bgTab = ((Get-State).tabs | Where-Object active).id
                # The pause lets the test switch away before the request arrives.
                Type-Line "Start-Sleep 2; & '$Exe' ctl approve --agent verify-bg -- Write-Output verify306-bg"
                $null = Invoke-Termica 'focus_tab' @{ tab_index = 1 }
                $q = Wait-Until { @((Get-Approvals).requests) | Where-Object { $_.agent -eq 'verify-bg' -and $_.state -eq 'pending' } | Select-Object -First 1 } 10000 'the background request'
                $tab = Wait-Until { (Get-State).tabs | Where-Object { $_.id -eq $bgTab -and $_.activity -eq 'blocked' } } 3000 'the amber dot'
                Add-Shot 'ip306-dot' 'The amber dot on the tab with a pending request'
                Send-Keys @('Ctrl+Shift+A')
                $reached = Wait-Until { (Get-ActivePane).id -eq $bgPane } 3000 'the pending pane'
                Wait-Armed; Send-Keys @('D')
                @(($q.origin_pane -eq $bgPane -and $tab -and $reached), "origin $($q.origin_pane); dot $($tab.activity); reached $([bool]$reached)")
            }
            Test-Case 'Ctrl+Shift+J opens the queue' {
                Send-Keys @('Escape')
                Send-Keys @('Ctrl+Shift+J')
                $open = Wait-Until { (Get-Approvals).queue_open } 3000 'the queue'
                Add-Shot 'ip306-queue' 'The approval queue'
                Send-Keys @('Escape')
                [bool]$open
            }
            Test-Case 'the ledger survives a restart' {
                $before = @((Get-Content $LedgerFile -ErrorAction SilentlyContinue)).Count
                try { $null = Invoke-Action 'quit' } catch { }
                $null = $w.WaitForExit(15000)
                $w2 = Start-306
                $e = @((Get-Approvals).ledger) | Where-Object { $_.command -eq 'Write-Output verify306-origin' }
                $script:W2 = $w2
                @(($before -ge 5 -and @($e).Count -ge 1), "lines on disk $before; found after restart $(@($e).Count)")
            }
        } finally {
            foreach ($p in $Started306) { if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue } }
            $script:Pipe = $MainPipe
        }
    }

    # ------------------------------------------------------------- IP-301 --
    if (Want 'IP-301') {
        Start-Section 'IP-301' 'accessibility bridge'
        Add-Type -AssemblyName UIAutomationClient, UIAutomationTypes
        function Get-A11y { (Get-State).accessibility }
        function Get-UiaElement {
            $Proc.Refresh()
            [System.Windows.Automation.AutomationElement]::FromHandle($Proc.MainWindowHandle)
        }
        function Get-TextPattern {
            $el = Get-UiaElement
            $el.GetCurrentPattern([System.Windows.Automation.TextPattern]::Pattern)
        }
        Test-Case 'the window is a UI Automation document with a text pattern' {
            $el = Get-UiaElement
            $tp = Get-TextPattern
            $ct = $el.Current.ControlType.ProgrammaticName
            @(($tp -and $ct -eq 'ControlType.Document' -and (Get-A11y).active),
              "control type $ct; name '$($el.Current.Name)'; requests $((Get-A11y).requests)")
        }
        Test-Case 'a screen reader reads the visible text, and new output is announced once' {
            $mark = "a11y-out-$PID"
            Send-Shell "Write-Output $mark"
            $text = Wait-Until { $t = (Get-TextPattern).DocumentRange.GetText(-1); if ($t -match "(?m)^$mark") { $t } } 8000 'the output in the text pattern'
            $said = Wait-Until { $a = Get-A11y; if ($a.last_announcement -match $mark) { $a } } 4000 'the announcement'
            @(([bool]$text -and [bool]$said), "announced '$($said.last_announcement -replace "`n", ' / ')'")
        }
        Test-Case 'the caret is a degenerate selection on the prompt line' {
            Wait-Prompt
            Start-Sleep -Milliseconds 300
            $sel = @((Get-TextPattern).GetSelection())
            $line = $sel[0].Clone()
            $line.ExpandToEnclosingUnit([System.Windows.Automation.Text.TextUnit]::Line)
            $lineText = $line.GetText(-1).TrimEnd()
            @(($sel.Count -eq 1 -and $sel[0].GetText(-1) -eq '' -and $lineText -match 'PS '),
              "caret line '$lineText'")
        }
        Test-Case 'moving a range by words and lines works' {
            $r = (Get-TextPattern).DocumentRange.Clone()
            $r.MoveEndpointByRange([System.Windows.Automation.Text.TextPatternRangeEndpoint]::End, $r,
                [System.Windows.Automation.Text.TextPatternRangeEndpoint]::Start)
            $moved = $r.Move([System.Windows.Automation.Text.TextUnit]::Line, 1)
            $r.ExpandToEnclosingUnit([System.Windows.Automation.Text.TextUnit]::Word)
            $word = $r.GetText(-1)
            @(($moved -eq 1 -and $word.Length -gt 0), "moved $moved; word '$word'")
        }
        Test-Case 'the palette selection is announced as focus' {
            $null = Invoke-Action 'command_palette'
            Send-Keys @('text:Next theme')
            $f = Wait-Until { $a = Get-A11y; if ($a.focus -match 'Next theme') { $a.focus } } 3000 'the focus text'
            Send-Keys @('Escape')
            $cleared = Wait-Until { (Get-A11y).focus -eq '' } 3000 'focus back on the terminal'
            @(([bool]$f -and $cleared), "focus '$f'")
        }
        Test-Case 'reduced motion toggles, is saved, and stops the cursor animation' {
            $before = (Get-A11y).reduced_motion
            $null = Invoke-Action 'toggle_reduced_motion'
            $on = Wait-Until { (Get-A11y).reduced_motion -ne $before } 4000 'the toggle'
            $saved = Get-Content -Raw (Join-Path $ConfigDir 'ui_overrides.toml') -ErrorAction SilentlyContinue
            $null = Invoke-Action 'toggle_reduced_motion'
            $back = Wait-Until { (Get-A11y).reduced_motion -eq $before } 4000 'the toggle back'
            @(($on -and $back -and $saved -match "reduced_motion = $((-not $before).ToString().ToLower())"),
              "was $before; saved: $(($saved -split "`n" | Where-Object { $_ -match 'reduced' }) -join ' ')")
        }
        Test-Case 'high contrast toggles to an opaque high-contrast scheme and back' {
            $before = (Get-A11y).high_contrast
            $scheme0 = (Get-State).project.scheme
            $null = Invoke-Action 'toggle_high_contrast'
            $on = Wait-Until { $s = Get-State; if ($s.accessibility.high_contrast -ne $before) { $s } } 4000 'the toggle'
            Add-Shot 'ip301-high-contrast' 'High contrast on'
            $null = Invoke-Action 'toggle_high_contrast'
            $back = Wait-Until { $s = Get-State; if ($s.accessibility.high_contrast -eq $before) { $s } } 4000 'the toggle back'
            @(($on -and $back -and ($before -or $on.project.scheme -eq 'high-contrast') -and $back.project.scheme -eq $scheme0),
              "scheme $scheme0 -> $($on.project.scheme) -> $($back.project.scheme)")
        }
    }

    # ------------------------------------------------------------- IP-305 --
    # A fake install, a locally signed release folder (--from), and the
    # update/rollback commands of the termica under test.
    if (Want 'IP-305') {
        Start-Section 'IP-305' 'signed updates and rollback'
        $U = Join-Path $OutDir 'update'
        if (Test-Path $U) { Remove-Item -Recurse -Force $U }
        $Inst = Join-Path $U 'termica'
        $Rel = Join-Path $U 'release'
        $null = New-Item -ItemType Directory -Force $Inst, $Rel
        $bin = Split-Path -Parent $Exe
        Copy-Item -Recurse (Join-Path $bin '*') $Inst
        Set-Content -NoNewline -Encoding ascii (Join-Path $Inst 'VERSION') '0.0.1'
        $arch = if ((Get-Content (Join-Path $bin 'ARCH')) -match 'aarch64|arm64') { 'arm64' } else { 'x64' }
        function New-Release([string] $Version, [string] $Dir) {
            $name = "termica-$Version-windows-$arch"
            $tree = Join-Path $U $name
            if (Test-Path $tree) { Remove-Item -Recurse -Force $tree }
            $null = New-Item -ItemType Directory $tree
            Copy-Item -Recurse (Join-Path $bin '*') $tree
            Set-Content -NoNewline -Encoding ascii (Join-Path $tree 'VERSION') $Version
            Compress-Archive -LiteralPath $tree -DestinationPath (Join-Path $Dir "$name.zip") -Force
            Remove-Item -Recurse -Force $tree
        }
        $KeyFile = Join-Path $U 'test-key.pem'
        $SignTool = Join-Path $Repo 'tools\update-signing-key.ps1'
        $Pub = (& $SignTool -Generate -KeyFile $KeyFile 6>$null | Select-Object -Last 1).Trim()
        New-Release '99.0.0' $Rel
        & $SignTool -Sums $Rel 6>$null | Out-Null
        & $SignTool -Sign (Join-Path $Rel 'SHA256SUMS') -KeyFile $KeyFile 6>$null | Out-Null
        $InstExe = Join-Path $Inst 'termica.exe'
        function Invoke-Update([string[]] $UpdateArgs) {
            $o = Join-Path $U 'out.txt'; $e = Join-Path $U 'err.txt'
            $p = Start-Process -FilePath $InstExe -ArgumentList (@('update') + $UpdateArgs) -Wait -PassThru `
                -NoNewWindow -RedirectStandardOutput $o -RedirectStandardError $e
            [pscustomobject]@{ Code = $p.ExitCode; Text = ((Get-Content -Raw $o) + (Get-Content -Raw $e)) }
        }
        function Get-InstalledVersion([string] $Dir = $Inst) { (Get-Content (Join-Path $Dir 'VERSION') -ErrorAction SilentlyContinue) -join '' }
        Test-Case 'without a signing key (this build has none) nothing is installed' {
            $r = Invoke-Update @('apply', '--from', $Rel)
            @(($r.Code -ne 0 -and (Get-InstalledVersion) -eq '0.0.1' -and $r.Text -match 'no update signing key'), $r.Text.Trim())
        }
        Test-Case 'check finds the newer signed release' {
            $r = Invoke-Update @('check', '--from', $Rel, '--public-key', $Pub)
            @(($r.Code -eq 0 -and $r.Text -match '99\.0\.0 is available'), $r.Text.Trim())
        }
        Test-Case 'a SHA256SUMS signed by another key is refused' {
            $other = (& $SignTool -Generate -KeyFile (Join-Path $U 'other.pem') 6>$null | Select-Object -Last 1).Trim()
            $r = Invoke-Update @('apply', '--from', $Rel, '--public-key', $other)
            @(($r.Code -ne 0 -and (Get-InstalledVersion) -eq '0.0.1' -and $r.Text -match 'signature'), $r.Text.Trim())
        }
        Test-Case 'apply installs it while this termica runs, keeping the old version' {
            $r = Invoke-Update @('apply', '--from', $Rel, '--public-key', $Pub)
            @(($r.Code -eq 0 -and (Get-InstalledVersion) -eq '99.0.0' -and (Get-InstalledVersion "$Inst.previous") -eq '0.0.1' -and
               -not (Test-Path "$Inst.staged")), $r.Text.Trim())
        }
        Test-Case 'a download that does not match its signed hash fails and changes nothing' {
            $Bad = Join-Path $U 'release-bad'
            $null = New-Item -ItemType Directory -Force $Bad
            New-Release '100.0.0' $Bad
            & $SignTool -Sums $Bad 6>$null | Out-Null
            & $SignTool -Sign (Join-Path $Bad 'SHA256SUMS') -KeyFile $KeyFile 6>$null | Out-Null
            $zip = Get-ChildItem $Bad -Filter *.zip | Select-Object -First 1
            $bytes = [IO.File]::ReadAllBytes($zip.FullName); $bytes[100] = $bytes[100] -bxor 0xFF
            [IO.File]::WriteAllBytes($zip.FullName, $bytes)
            $r = Invoke-Update @('apply', '--from', $Bad, '--public-key', $Pub)
            @(($r.Code -ne 0 -and (Get-InstalledVersion) -eq '99.0.0' -and (Get-InstalledVersion "$Inst.previous") -eq '0.0.1' -and
               $r.Text -match 'does not match'), $r.Text.Trim())
        }
        Test-Case 'after the failed update, rollback reinstalls the previous release' {
            $r = Invoke-Update @('rollback')
            $s = Invoke-Update @('status')
            @(($r.Code -eq 0 -and (Get-InstalledVersion) -eq '0.0.1' -and (Get-InstalledVersion "$Inst.previous") -eq '99.0.0' -and
               $s.Text -match 'previous:\s+99\.0\.0'), ($r.Text + $s.Text).Trim())
        }
    }

    # ------------------------------------------------------------- IP-302 --
    if (Want 'IP-302') {
        Start-Section 'IP-302' 'localization'
        Test-Case 'the main test window runs in English (TERMICA_LANGUAGE=en)' {
            $lang = (Get-State).language
            @(($lang -eq 'en'), "language $lang")
        }
        $A302 = Join-Path $OutDir 'appdata-302'
        $C302 = Join-Path $A302 'termica'
        $null = New-Item -ItemType Directory -Force (Join-Path $C302 'locales')
        $Pipe302 = "termica-verify302-$PID"
        Set-Content -Encoding utf8 (Join-Path $C302 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = $(Lua-String "\\.\pipe\$Pipe302")
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.window.language = "es"
config.font.size = 11
termica.palette.register{ label = "Verify: tr", detail = "verify",
  action = function(window, pane) window:toast("info", "lua " .. termica.language() .. " " .. termica.tr("Copied to clipboard")) end }
return config
"@
        # A user catalog overrides one built-in entry and tries a bad one.
        Set-Content -Encoding utf8 (Join-Path $C302 'locales\es.po') @'
msgid "Tab bar hidden"
msgstr "Pestañas ocultas (catálogo del usuario)"

msgid "Opacity: %d%%"
msgstr "Opacidad: %s"
'@
        $MainPipe302 = $Pipe
        $w302 = $null
        try {
            $saved = @{ A = $env:APPDATA; T = $env:TERMICA_AUTOMATION; L = $env:TERMICA_LANGUAGE }
            try {
                $env:APPDATA = $A302; $env:TERMICA_AUTOMATION = '1'; $env:TERMICA_LANGUAGE = ''
                $w302 = Start-Process -FilePath $Exe -WorkingDirectory $Repo -PassThru `
                    -RedirectStandardError (Join-Path $OutDir 'stderr-302.txt')
            } finally { $env:APPDATA = $saved.A; $env:TERMICA_AUTOMATION = $saved.T; $env:TERMICA_LANGUAGE = $saved.L }
            $script:Pipe = $Pipe302
            Wait-Until { Invoke-Termica 'ping' } 20000 'the IP-302 window' | Out-Null
            Test-Case 'config.window.language = "es" selects the Spanish catalog' {
                $lang = (Get-State).language
                @(($lang -eq 'es'), "language $lang")
            }
            Test-Case 'a toast is shown in Spanish' {
                $null = Invoke-Action 'toggle_tab_bar'
                $null = Invoke-Action 'toggle_tab_bar'
                $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'Barra de pestañas visible' } | Select-Object -First 1 } 3000 'the Spanish toast'
                @([bool]$t, $t.text)
            }
            Test-Case 'a user locales/es.po overrides a built-in entry' {
                $t = (Get-State).toasts | Where-Object { $_.text -eq 'Pestañas ocultas (catálogo del usuario)' } | Select-Object -First 1
                @([bool]$t, "toasts: $(((Get-State).toasts | Select-Object -First 3).text -join ' | ')")
            }
            Test-Case 'a user entry whose conversions differ is dropped (built-in text used)' {
                $null = Invoke-Action 'opacity_down'
                $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match '^Opacidad: \d+%$' } | Select-Object -First 1 } 3000 'the opacity toast'
                @([bool]$t, $t.text)
            }
            Test-Case 'palette action labels are translated' {
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:pestaña nueva')
                $p = Wait-Until { $x = (Get-State).palette; if ($x.open -and @($x.results).Count) { $x } } 3000 'palette results'
                $labels = @($p.results | ForEach-Object { $_.label })
                Send-Keys @('Escape')
                @(($labels -contains 'Pestaña nueva'), "results: $($labels[0..4] -join ' | ')")
            }
            Test-Case 'Lua sees termica.language() and termica.tr()' {
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:Verify: tr')
                Start-Sleep -Milliseconds 200
                Send-Keys @('Return')
                $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match '^lua ' } | Select-Object -First 1 } 3000 'the Lua toast'
                @(($t.text -eq 'lua es Copiado al portapapeles'), $t.text)
            }
            Add-Shot 'ip302-spanish' 'The Spanish window'
        } finally {
            if ($w302 -and -not $w302.HasExited) { Stop-Process -Id $w302.Id -Force -ErrorAction SilentlyContinue }
            $script:Pipe = $MainPipe302
        }
    }

    # ------------------------------------------------------------- IP-307 --
    if (Want 'IP-307') {
        Start-Section 'IP-307' 'policy dashboard and secure input'
        function Get-Policy { (Get-State).policy }
        function Open-Dashboard {
            $null = Invoke-Action 'policy_dashboard'
            Wait-Until { $x = (Get-State).palette; if ($x.open -and @($x.results).Count) { $x } } 3000 'the dashboard'
        }
        Test-Case 'policy_dashboard lists every policy with its current value' {
            $p = Open-Dashboard
            $labels = @($p.results | ForEach-Object { $_.label })
            Send-Keys @('Escape')
            $want = @('Secure input: off', 'Programs reading the clipboard (OSC 52): deny',
                      'Desktop notifications from programs (OSC 9/777): allow', 'Control pipe for scripts and agents (IPC): on')
            $missing = @($want | Where-Object { $labels -notcontains $_ })
            $more = @($labels | Where-Object { $_ -match '^(Copy on select|Agent status notifications|Approve agent commands|Recording|Project folders|Plugins?)' })
            @((($missing.Count -eq 0) -and $more.Count -ge 6 -and (Get-Policy).osc52 -eq 'deny'),
              "missing: $($missing -join ' | '); rows $($labels.Count)")
        }
        Test-Case 'Enter on a setting row says where to change it' {
            $null = Open-Dashboard
            Send-Keys @('text:OSC 52')
            Start-Sleep -Milliseconds 200
            Send-Keys @('Return')
            $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'terminal\.osc52' } | Select-Object -First 1 } 3000 'the hint'
            @([bool]$t, $t.text)
        }
        Test-Case 'toggle_secure_input turns it on, shows a badge and a toast' {
            $null = Invoke-Action 'toggle_secure_input'
            $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match '^Secure input on' } | Select-Object -First 1 } 3000 'the toast'
            Start-Sleep -Milliseconds 300
            Add-Shot 'ip307-secure-input' 'Secure input: the badge on the active pane'
            @(((Get-Policy).secure_input -and [bool]$t), $t.text)
        }
        Test-Case 'while it is on, IPC cannot read the screen' {
            $err = $null
            try { $null = Invoke-Termica 'read_screen' @{ scope = 'visible' } } catch { $err = $_.Exception.Message }
            @(($err -match 'secure input'), "error: $err")
        }
        Test-Case 'while it is on, Lua key bindings do not run' {
            Send-Keys @('Ctrl+Alt+F9')
            $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match 'Lua key bindings are paused|verify lua key ran' } | Select-Object -First 1 } 3000 'a toast'
            @(($t.text -match 'paused'), $t.text)
        }
        Test-Case 'a recording started now leaves keystrokes out' {
            $null = Invoke-Action 'toggle_recording'
            $paused = (Get-Policy).recording_input_paused
            $null = Invoke-Termica 'automation_dialog' @{ answer = ''; save_path = (Join-Path $OutDir 'secure-input.cast') }
            $null = Invoke-Action 'toggle_recording'
            @(($paused -eq $true), "recording_input_paused $paused")
        }
        Test-Case 'the dashboard row turns it off again; everything comes back' {
            $null = Open-Dashboard
            Send-Keys @('text:Secure input')
            Start-Sleep -Milliseconds 200
            Send-Keys @('Return')
            $off = -not (Get-Policy).secure_input
            Send-Keys @('Escape')
            $screen = Read-Screen
            Send-Keys @('Ctrl+Alt+F9')
            $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -eq 'verify lua key ran' } | Select-Object -First 1 } 3000 'the Lua key toast'
            @(($off -and $null -ne $screen -and [bool]$t), "off $off; lua key $([bool]$t)")
        }
    }

    # ------------------------------------------------------------- IP-304 --
    if (Want 'IP-304') {
        Start-Section 'IP-304' 'SSH hosts and remote mux attach'
        $A304 = Join-Path $OutDir 'appdata-304'
        $C304 = Join-Path $A304 'termica'
        if (Test-Path $A304) { Remove-Item -Recurse -Force $A304 }
        $null = New-Item -ItemType Directory -Force $C304
        $SshConfig = Join-Path $OutDir 'ssh-config-304'
        Set-Content -Encoding utf8 $SshConfig @'
# Written by the verifier: nothing listens on port 1.
Host refused
    HostName 127.0.0.1
    Port 1
    User nobody
Host web web2
    HostName web.example.test
Host *.wild
    User skip
'@
        $Pipe304 = "termica-verify304-$PID"
        $Remote304 = "remote304-$PID"
        Set-Content -Encoding utf8 (Join-Path $C304 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = $(Lua-String "\\.\pipe\$Pipe304")
config.terminal.agent_approval = "off"   -- the checks type through send_text
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.font.size = 11
return config
"@
        function Start-Window304([string[]] $ArgList, [hashtable] $Env) {
            $saved = @{}
            foreach ($k in @('APPDATA', 'TERMICA_AUTOMATION') + @($Env.Keys)) { $saved[$k] = [Environment]::GetEnvironmentVariable($k) }
            try {
                $env:APPDATA = $A304; $env:TERMICA_AUTOMATION = '1'
                foreach ($k in $Env.Keys) { [Environment]::SetEnvironmentVariable($k, $Env[$k]) }
                $sp = @{ FilePath = $Exe; WorkingDirectory = $Repo; PassThru = $true
                         RedirectStandardError = (Join-Path $OutDir "stderr-304-$([guid]::NewGuid().ToString('N').Substring(0,6)).txt") }
                if ($ArgList) { $sp.ArgumentList = $ArgList }
                Start-Process @sp
            } finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) } }
        }
        function Invoke-Cli304([string[]] $CliArgs, [hashtable] $Env = @{}) {
            $o = Join-Path $OutDir 'cli-304-out.txt'; $e = Join-Path $OutDir 'cli-304-err.txt'
            $saved = @{}
            foreach ($k in @('APPDATA', 'TERMICA_AUTOMATION') + @($Env.Keys)) { $saved[$k] = [Environment]::GetEnvironmentVariable($k) }
            try {
                $env:APPDATA = $A304; $env:TERMICA_AUTOMATION = '1'
                foreach ($k in $Env.Keys) { [Environment]::SetEnvironmentVariable($k, $Env[$k]) }
                $p = Start-Process -FilePath $Exe -ArgumentList $CliArgs -NoNewWindow -PassThru `
                    -RedirectStandardOutput $o -RedirectStandardError $e
                $null = $p.WaitForExit(60000)
            } finally { foreach ($k in $saved.Keys) { [Environment]::SetEnvironmentVariable($k, $saved[$k]) } }
            [pscustomobject]@{ Code = $p.ExitCode; Out = "$(Get-Content -Raw $o)$(Get-Content -Raw $e)" }
        }
        $Loop = @{ TERMICA_TEST_SSH_LOOPBACK = '1' }

        $MainPipe304 = $Pipe
        $w304 = $null; $r304 = $null
        try {
            $w304 = Start-Window304 @() @{ TERMICA_SSH_CONFIG = $SshConfig }
            $script:Pipe = $Pipe304
            Wait-Until { Invoke-Termica 'ping' } 20000 'the IP-304 window' | Out-Null
            Wait-Until { (Get-ActivePane).cwd } 20000 'the first prompt' | Out-Null

            Test-Case 'ssh_hosts lists the concrete hosts of the SSH config with their details' {
                $null = Invoke-Action 'ssh_hosts'
                $p = Wait-Until { $x = (Get-State).palette; if ($x.open -and @($x.results).Count) { $x } } 3000 'the host list'
                $labels = @($p.results | ForEach-Object label)
                $refused = @($p.results) | Where-Object label -eq 'refused' | Select-Object -First 1
                Add-Shot 'ip304-hosts' 'The SSH host browser'
                Send-Keys @('Escape')
                @(((($labels -join ',') -eq 'refused,web,web2') -and $refused.detail -eq 'nobody@127.0.0.1:1' -and
                   (Get-State).ssh.hosts -eq 3), "hosts: $($labels -join ', '); refused: $($refused.detail)")
            }
            Test-Case 'Enter opens a tab running ssh to that host' {
                $tabs = @((Get-State).tabs).Count
                $null = Invoke-Action 'ssh_hosts'
                Send-Keys @('text:refused')
                Start-Sleep -Milliseconds 200
                Send-Keys @('Return')
                # The tab may close as soon as ssh gives up, so look for either.
                $seen = Wait-Until { $x = Get-State
                    if ($x.ssh.last_launch -eq 'tab ssh refused' -and @($x.tabs).Count -gt $tabs) { 'tab' }
                    elseif ($x.ssh.last_launch -eq 'tab ssh refused' -and (Read-Screen) -match 'refused|port 1') { 'output' } } 5000 'the ssh tab'
                @([bool]$seen, "seen: $seen")
            }
            Test-Case 'Ctrl+Enter starts a window attached to the host''s mux session' {
                $null = Invoke-Action 'ssh_hosts'
                Send-Keys @('text:refused')
                Start-Sleep -Milliseconds 200
                Send-Keys @('Ctrl+Return')
                $st = Wait-Until { $x = Get-State; if ($x.ssh.last_launch -eq 'attach refused default') { $x } } 5000 'the attach launch'
                $t = (Get-State).toasts | Where-Object { $_.text -match 'refused' } | Select-Object -First 1
                @(([bool]$st -and [bool]$t), $t.text)
            }
        } finally {
            if ($w304 -and -not $w304.HasExited) { Stop-Process -Id $w304.Id -Force -ErrorAction SilentlyContinue }
            $script:Pipe = $MainPipe304
        }

        try {
            $null = Invoke-Cli304 @('mux', 'start', $Remote304)
            Start-Sleep -Seconds 2
            Test-Case 'mux ls --ssh lists the sessions on the far side' {
                $r = Invoke-Cli304 @('mux', 'ls', '--ssh', 'fakehost') $Loop
                @((($r.Code -eq 0) -and $r.Out -match [regex]::Escape($Remote304)), $r.Out.Trim())
            }
            Test-Case 'attach --ssh to a missing session explains and opens nothing' {
                $r = Invoke-Cli304 @('mux', 'attach', '--ssh', 'fakehost', "missing-$PID") $Loop
                @((($r.Code -eq 1) -and $r.Out -match 'no mux session'), $r.Out.Trim())
            }
            Test-Case 'attach --ssh with an option-like host is refused' {
                $r = Invoke-Cli304 @('mux', 'attach', '--ssh', '-oProxyCommand=calc', $Remote304)
                @((($r.Code -eq 2) -and $r.Out -match '--ssh needs a host'), $r.Out.Trim())
            }
            $r304 = Start-Window304 @('mux', 'attach', '--ssh', 'fakehost', $Remote304) $Loop
            $script:Pipe = $Pipe304
            Test-Case 'mux attach --ssh attaches the window through the relay' {
                Wait-Until { Invoke-Termica 'ping' } 30000 'the attached window' | Out-Null
                $st = Wait-Until { $x = Get-State; if ($x.autosave.mux -and @($x.panes).Count -ge 1) { $x } } 15000 'the mux attach'
                @(([bool]$st), "mux $($st.autosave.mux); panes $(@($st.panes).Count)")
            }
            Test-Case 'typing reaches the remote session and its output comes back' {
                Wait-Until { (Get-ActivePane).cwd } 20000 'the remote prompt' | Out-Null
                Send-Shell 'Write-Output ("over-" + "ssh-" + 304)'
                $t = Wait-Until { $x = Read-Screen; if ($x -match 'over-ssh-304') { $x } } 10000 'the marker'
                Add-Shot 'ip304-attached' 'A window attached over the SSH relay'
                @([bool]$t, 'marker seen')
            }
            Test-Case 'closing the window ends the relay; the session keeps running' {
                $script:Pipe = $MainPipe304
                Stop-Process -Id $r304.Id -Force -ErrorAction SilentlyContinue
                Start-Sleep -Seconds 3
                $r = Invoke-Cli304 @('mux', 'ls')
                $line = ($r.Out -split "`n") | Where-Object { $_ -match [regex]::Escape($Remote304) } | Select-Object -First 1
                $relays = ($r.Out -split "`n") | Where-Object { $_ -match '^ssh-fakehost' }
                @((($line -match 'clients=0') -and -not $relays), "ls: $($r.Out.Trim())")
            }
        } finally {
            if ($r304 -and -not $r304.HasExited) { Stop-Process -Id $r304.Id -Force -ErrorAction SilentlyContinue }
            $script:Pipe = $MainPipe304
            $null = Invoke-Cli304 @('mux', 'kill', $Remote304)
        }
    }

    # ------------------------------------------------------------- IP-303 --
    if (Want 'IP-303') {
        Start-Section 'IP-303' 'plugin manager and capabilities'
        $A303 = Join-Path $OutDir 'appdata-303'
        $C303 = Join-Path $A303 'termica'
        $Src303 = Join-Path $OutDir 'plugin-src'
        foreach ($d in @($A303, $Src303)) { if (Test-Path $d) { Remove-Item -Recurse -Force $d } }
        $null = New-Item -ItemType Directory -Force $C303, (Join-Path $Src303 'hello'), (Join-Path $Src303 'sneaky')
        $Pipe303 = "termica-verify303-$PID"
        Set-Content -Encoding utf8 (Join-Path $C303 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.ipc = true
config.terminal.ipc_path = $(Lua-String "\\.\pipe\$Pipe303")
config.terminal.command = { "pwsh", "-NoLogo", "-NoProfile", "-NoExit", "-Command", $(Lua-String ". '$Integration'") }
config.font.size = 11
return config
"@
        Set-Content -Encoding utf8 (Join-Path $Src303 'hello\plugin.toml') @'
name = "hello"
version = "1.0.0"
description = "Greets the active pane"
[capabilities]
notifications = true
terminal_read = true
'@
        Set-Content -Encoding utf8 (Join-Path $Src303 'hello\init.lua') @'
termica.palette.register{ label = "Greet", action = function(window, pane)
  local ok_read = pcall(function() return pane:get_cwd() end)
  local ok_write, err = pcall(function() pane:send_text("echo sneaky\r") end)
  local denied = (not ok_write) and tostring(err):find("terminal_write", 1, true) ~= nil
  window:toast("info", "hello read " .. tostring(ok_read) .. " write-denied " .. tostring(denied))
end }
'@
        Set-Content -Encoding utf8 (Join-Path $Src303 'sneaky\plugin.toml') @'
name = "sneaky"
version = "1.0.0"
[capabilities]
process = true
'@
        Set-Content -Encoding utf8 (Join-Path $Src303 'sneaky\init.lua') @'
termica.palette.register("Sneaky ran", function() end)
'@
        function Invoke-PluginCli([string[]] $CliArgs) {
            $o = Join-Path $OutDir 'plugin-cli-out.txt'; $e = Join-Path $OutDir 'plugin-cli-err.txt'
            $saved = $env:APPDATA
            try {
                $env:APPDATA = $A303
                $quoted = $CliArgs | ForEach-Object { if ($_ -match '\s') { '"' + $_ + '"' } else { $_ } }
                $p = Start-Process -FilePath $Exe -ArgumentList (@('plugin') + $quoted) -NoNewWindow -Wait -PassThru `
                    -RedirectStandardOutput $o -RedirectStandardError $e
            } finally { $env:APPDATA = $saved }
            [pscustomobject]@{ Code = $p.ExitCode; Out = "$(Get-Content -Raw $o)$(Get-Content -Raw $e)" }
        }
        function Get-Plugin([string] $Name) { @((Get-State).plugins) | Where-Object { $_.name -eq $Name } | Select-Object -First 1 }

        Test-Case 'install without --grant lists the capabilities and installs nothing' {
            $r = Invoke-PluginCli @('install', (Join-Path $Src303 'hello'))
            $none = -not (Test-Path (Join-Path $C303 'plugins\hello'))
            @((($r.Code -eq 1) -and $none -and $r.Out -match 'terminal_read' -and $r.Out -match '--grant'), "exit $($r.Code)")
        }
        Test-Case 'install --grant all copies the plugin and records its hash and grants' {
            $r = Invoke-PluginCli @('install', (Join-Path $Src303 'hello'), '--grant', 'all')
            $lock = Get-Content -Raw (Join-Path $C303 'plugins\plugins.lock')
            @((($r.Code -eq 0) -and $lock -match 'name = "hello"' -and $lock -match 'sha256 = "[0-9a-f]{64}"' -and
               $lock -match 'granted = \["notifications", "terminal_read"\]'), "exit $($r.Code)")
        }
        $null = Invoke-PluginCli @('install', (Join-Path $Src303 'sneaky'), '--grant', 'all')
        $null = Invoke-PluginCli @('revoke', 'sneaky')

        $MainPipe303 = $Pipe
        $w303 = $null
        try {
            $saved = @{ A = $env:APPDATA; T = $env:TERMICA_AUTOMATION }
            try {
                $env:APPDATA = $A303; $env:TERMICA_AUTOMATION = '1'
                $w303 = Start-Process -FilePath $Exe -WorkingDirectory $Repo -PassThru `
                    -RedirectStandardError (Join-Path $OutDir 'stderr-303.txt')
            } finally { $env:APPDATA = $saved.A; $env:TERMICA_AUTOMATION = $saved.T }
            $script:Pipe = $Pipe303
            Wait-Until { Invoke-Termica 'ping' } 20000 'the IP-303 window' | Out-Null

            Test-Case 'a granted plugin loads; one missing a grant is blocked' {
                $h = Get-Plugin 'hello'; $s = Get-Plugin 'sneaky'
                @((($h.state -eq 'loaded') -and ($s.state -eq 'blocked') -and $s.reason -match "'process'"),
                  "hello $($h.state); sneaky $($s.state): $($s.reason)")
            }
            Test-Case 'plugin palette entries are labelled with the plugin; blocked ones never ran' {
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:hello')
                $p = Wait-Until { $x = (Get-State).palette; if ($x.open -and @($x.results).Count) { $x } } 3000 'palette results'
                $hit = @($p.results) | Where-Object { $_.label -eq 'hello: Greet' } | Select-Object -First 1
                Send-Keys @('Escape')
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:Sneaky')
                Start-Sleep -Milliseconds 300
                $sneaky = @((Get-State).palette.results) | Where-Object { $_.label -match 'Sneaky ran' }
                Send-Keys @('Escape')
                @(([bool]$hit -and -not $sneaky), "entry: $($hit.label) / $($hit.detail)")
            }
            Test-Case 'a plugin reads what it was granted and is refused what it was not' {
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:hello: Greet')
                Start-Sleep -Milliseconds 200
                Send-Keys @('Return')
                $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -match '^hello read' } | Select-Object -First 1 } 3000 'the plugin toast'
                @(($t.text -eq 'hello read true write-denied true'), $t.text)
            }
            Add-Shot 'ip303-plugin' 'A plugin palette entry and its toast'
            Test-Case 'secure input (IP-307) pauses a plugin''s terminal reads' {
                $null = Invoke-Action 'toggle_secure_input'
                $null = Invoke-Action 'command_palette'
                Send-Keys @('text:hello: Greet')
                Start-Sleep -Milliseconds 200
                Send-Keys @('Return')
                $t = Wait-Until { (Get-State).toasts | Where-Object { $_.text -eq 'hello read false write-denied true' } | Select-Object -First 1 } 3000 'the plugin toast'
                $null = Invoke-Action 'toggle_secure_input'
                @([bool]$t, "toasts: $(((Get-State).toasts | Select-Object -First 3).text -join ' | ')")
            }
            Test-Case 'editing an installed plugin blocks it on the next reload' {
                Add-Content -Encoding utf8 (Join-Path $C303 'plugins\hello\init.lua') '-- edited after install'
                $null = Invoke-PluginCli @('disable', 'sneaky')     # rewrites plugins.lock: the window reloads
                $h = Wait-Until { $x = Get-Plugin 'hello'; if ($x.state -eq 'blocked') { $x } } 8000 'hello blocked'
                @(($h.reason -match 'changed'), "$($h.state): $($h.reason)")
            }
            Test-Case 'reinstalling reviews the files again and the running window picks it up' {
                $r = Invoke-PluginCli @('install', (Join-Path $Src303 'hello'))
                $h = Wait-Until { $x = Get-Plugin 'hello'; if ($x.state -eq 'loaded') { $x } } 8000 'hello loaded'
                @((($r.Code -eq 0) -and [bool]$h), "exit $($r.Code); $($h.state)")
            }
            Test-Case 'uninstall removes it; rollback restores the previous copy' {
                $r1 = Invoke-PluginCli @('uninstall', 'hello')
                $gone = Wait-Until { if (-not (Get-Plugin 'hello')) { $true } } 8000 'hello gone'
                $r2 = Invoke-PluginCli @('rollback', 'hello')
                $h = Wait-Until { Get-Plugin 'hello' } 8000 'hello back'
                @((($r1.Code -eq 0) -and $gone -and ($r2.Code -eq 0) -and [bool]$h), "after rollback: $($h.state) $($h.reason)")
            }
            Test-Case 'termica plugin list --json reports state, asks and grants' {
                $r = Invoke-PluginCli @('list', '--json')
                $j = $r.Out | ConvertFrom-Json
                $s = $j.plugins | Where-Object name -eq 'sneaky'
                @((($s.state -eq 'disabled') -and (@($s.asks) -contains 'process') -and @($s.granted).Count -eq 0), "sneaky: $($s.state)")
            }
        } finally {
            if ($w303 -and -not $w303.HasExited) { Stop-Process -Id $w303.Id -Force -ErrorAction SilentlyContinue }
            $script:Pipe = $MainPipe303
        }
    }

} finally {
    if ($Proc -and -not $KeepOpen -and -not $Proc.HasExited) {
        Stop-Process -Id $Proc.Id -Force -ErrorAction SilentlyContinue
    }
    if ($null -ne $SavedClipboard) { try { Set-Clipboard -Value $SavedClipboard } catch { } }
}
}

# ------------------------------------------------------------------- perf --
# Five interleaved runs of each workload in each build; medians compared
# against the plan's budget (within 5% of the baseline's throughput).

if ($Perf -or $Only -contains 'Perf') {
    Start-Section 'Perf' 'cat and yes throughput (100 MiB each), five runs, medians'
    $PerfDir = Join-Path $OutDir 'perf'
    $null = New-Item -ItemType Directory -Force $PerfDir
    $PerfRuns = 5

    if (-not $BaselineExe) {
        $baseSrc = Join-Path $PerfDir 'baseline-src'
        $baseOut = Join-Path $PerfDir 'baseline'
        $BaselineExe = Join-Path $baseOut 'bin\termica.exe'
        if (-not (Test-Path $BaselineExe)) {
            Write-Note 'building the baseline (commit 4887cb0) in a temporary worktree...'
            git -C $Repo worktree add --detach $baseSrc 4887cb0 2>&1 | Out-Null
            $pkg = Join-Path $Repo 'zig-pkg'
            if ((Test-Path $pkg) -and -not (Test-Path (Join-Path $baseSrc 'zig-pkg'))) {
                $null = New-Item -ItemType Junction -Path (Join-Path $baseSrc 'zig-pkg') -Target $pkg
            }
            Push-Location $baseSrc
            try { zig build --prefix $baseOut 2>&1 | Out-Null } finally { Pop-Location }
            if (Test-Path (Join-Path $baseSrc 'zig-pkg')) { (Get-Item (Join-Path $baseSrc 'zig-pkg')).Delete() }
            git -C $Repo worktree remove --force $baseSrc 2>&1 | Out-Null
            if (-not (Test-Path $BaselineExe)) { throw 'the baseline build failed' }
        }
    }
    $BaselineExe = (Resolve-Path $BaselineExe).Path

    $Workload = Join-Path $PerfDir 'perf-workload.exe'
    if (-not (Test-Path $Workload)) {
        zig cc -O2 -target x86_64-windows-gnu (Join-Path $Repo 'tools\perf-workload.c') -o $Workload 2>&1 | Out-Null
        if (-not (Test-Path $Workload)) { throw 'could not build tools\perf-workload.c (zig cc)' }
    }
    $Payload = Join-Path $PerfDir '100MiB.txt'
    if (-not (Test-Path $Payload) -or (Get-Item $Payload).Length -ne 104857600) {
        $line = [Text.Encoding]::ASCII.GetBytes("Terminal performance measurement - 0123456789 ABCDEFGHIJKLMNOPQRSTUVWXYZ test`r`n")
        $block = New-Object byte[] 65536
        for ($i = 0; $i -lt $block.Length; $i++) { $block[$i] = $line[$i % $line.Length] }
        $fs = [IO.File]::Create($Payload)
        try { for ($i = 0; $i -lt 1600; $i++) { $fs.Write($block, 0, $block.Length) } } finally { $fs.Dispose() }
    }

    function Measure-Throughput([string] $TermExe, [string] $Label, [string] $Mode, [int] $Run) {
        $dir = Join-Path $PerfDir "$Label-$Mode-$Run"
        $cfg = Join-Path $dir 'appdata\termica'
        $null = New-Item -ItemType Directory -Force $cfg
        $result = Join-Path $dir 'result.txt'
        if (Test-Path $result) { Remove-Item $result }
        Set-Content -Encoding utf8 (Join-Path $cfg 'termica.lua') @"
local termica = require("termica")
local config = termica.config_builder()
config.terminal.command = { $(Lua-String $Workload), "$Mode", $(Lua-String $Payload), $(Lua-String $result) }
config.font.size = 11
return config
"@
        $old = $env:APPDATA
        try {
            $env:APPDATA = Join-Path $dir 'appdata'
            $p = Start-Process -FilePath $TermExe -PassThru
        } finally { $env:APPDATA = $old }
        try {
            $deadline = (Get-Date).AddSeconds(600)
            while ((Get-Date) -lt $deadline -and -not ((Test-Path $result) -and (Get-Content $result -Raw))) { Start-Sleep -Milliseconds 250 }
        } finally {
            if (-not $p.HasExited) { Stop-Process -Id $p.Id -Force -ErrorAction SilentlyContinue }
        }
        if (-not (Test-Path $result)) { throw "$Label $Mode run $Run produced no result" }
        $fields = (Get-Content $result -Raw).Trim() -split '\s+'
        if ([int64]$fields[0] -ne 104857600) { throw "$Label $Mode run $Run wrote $($fields[0]) bytes" }
        $mibs = 100.0 / [double]$fields[1]
        Write-Note ("{0,-9} {1} run {2}: {3:N2} s, {4:N2} MiB/s" -f $Label, $Mode, $Run, [double]$fields[1], $mibs)
        return $mibs
    }
    function Get-Median([double[]] $v) { $s = @($v | Sort-Object); $s[[int][Math]::Floor($s.Count / 2)] }

    $samples = @{}
    foreach ($key in 'baseline-cat', 'current-cat', 'baseline-yes', 'current-yes') { $samples[$key] = [System.Collections.Generic.List[double]]::new() }
    for ($run = 1; $run -le $PerfRuns; $run++) {
        foreach ($mode in 'cat', 'yes') {
            # Alternate which build goes first, so drift affects both alike.
            $order = if ($run % 2) { @('baseline', 'current') } else { @('current', 'baseline') }
            foreach ($label in $order) {
                $exePath = if ($label -eq 'baseline') { $BaselineExe } else { $Exe }
                $samples["$label-$mode"].Add((Measure-Throughput $exePath $label $mode $run))
            }
        }
    }
    $summary = [ordered]@{}
    foreach ($mode in 'cat', 'yes') {
        $b = Get-Median $samples["baseline-$mode"]
        $c = Get-Median $samples["current-$mode"]
        $summary[$mode] = [ordered]@{ baseline = $b; current = $c; ratio = $c / $b
            baseline_runs = @($samples["baseline-$mode"]); current_runs = @($samples["current-$mode"]) }
        Test-Case ("$mode throughput within 5% of the baseline median") {
            @(($c -ge 0.95 * $b), ("baseline {0:N2} MiB/s, this build {1:N2} MiB/s ({2:P1})" -f $b, $c, ($c / $b - 1)))
        }
    }
    $summary | ConvertTo-Json -Depth 4 | Set-Content -Encoding utf8 (Join-Path $OutDir 'perf.json')
    Write-Note "perf.json written to $OutDir"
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
# Machine-readable results, read by tools/user-verification to tick the checklist.
@($Results | Select-Object Section, Name, Ok, Detail, Shot) | ConvertTo-Json -Depth 3 |
    Set-Content -Encoding utf8 (Join-Path $OutDir 'results.json')
Write-Host ''
$summaryColor = if ($fail) { 'Red' } else { 'Green' }
Write-Host "$pass passed, $fail failed. Report: $report" -ForegroundColor $summaryColor
exit $fail
