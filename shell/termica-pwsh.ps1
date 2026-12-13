# termica shell integration (PowerShell 5.1+ / 7+)
#
# Dot-source this from your PowerShell profile ($PROFILE) AFTER your prompt
# is set up (for example after `Invoke-Expression (&starship init powershell)`),
# so it can wrap the existing prompt instead of replacing it:
#
#   Invoke-Expression (&starship init powershell)
#   . (Join-Path $PSScriptRoot "termica-pwsh.ps1")
#
# It emits the OSC sequences the status bar needs: OSC 7 (working directory)
# and OSC 133 (prompt / command steps). The directory comes from $PWD, which
# PowerShell keeps current on every `cd`; the process working directory does
# NOT track $PWD, so this integration is what makes the bar follow your
# prompt. Without it the bar still renders, but the directory stays put and
# the command modules (status, duration, busy) stay hidden.

if ($env:TERMICA_SHELL_INTEGRATION -ne '1') { return }

$esc = [char]27
$bell = [char]7
$Global:__termica_ran = $false

# Capture whatever prompt is installed right now (starship, oh-my-posh, the
# default) so we can render it from inside our wrapper.
$__termica_prev = Get-Item -ErrorAction SilentlyContinue function:prompt
if ($__termica_prev) {
    $Global:__termica_prev_prompt = [scriptblock]::Create($__termica_prev.Definition)
} else {
    $Global:__termica_prev_prompt = $null
}

function global:prompt {
    # Read the result first: any statement here would overwrite $?.
    $ok = $?
    $native = $global:LASTEXITCODE
    $out = ''

    # The previous command finished: report its exit code (D;code).
    # $LASTEXITCODE keeps the last *native* exit code until another native
    # program runs, so it is only trusted when the command failed ($? false);
    # otherwise `cmd /c exit 1` followed by `echo ok` would report 1 again.
    if ($Global:__termica_ran) {
        $code = 0
        if (-not $ok) {
            $code = 1
            if ($null -ne $native -and $native -ne 0) { $code = $native }
        }
        $out += "$esc]133;D;$code$bell"
        $Global:__termica_ran = $false
    }

    # Prompt start (A), the working directory (7), then the user's prompt,
    # then input start (B).
    $out += "$esc]133;A$bell"
    $uri = 'file://' + ($PWD.Path -replace '\\', '/')
    $out += "$esc]7;$uri$bell"

    if ($Global:__termica_prev_prompt) {
        $out += (& $Global:__termica_prev_prompt)
    } else {
        $out += ('PS ' + $PWD.Path + '> ')
    }

    $out += "$esc]133;B$bell"
    $out
}

# Command submitted (output start, C): emitted before the line is accepted,
# so it lands ahead of the command's own output. It carries the command line
# (percent-encoded, cmdline_url) for command blocks: copy and rerun use it.
if (Get-Command Set-PSReadLineKeyHandler -ErrorAction SilentlyContinue) {
    Set-PSReadLineKeyHandler -Key Enter -ScriptBlock {
        $line = $null
        $cursor = $null
        [Microsoft.PowerShell.PSConsoleReadLine]::GetBufferState([ref]$line, [ref]$cursor)
        $encoded = ''
        if ($line) { $encoded = [Uri]::EscapeDataString($line) }
        # Terminals drop an OSC over about 2 KiB, and losing C loses the
        # command's start. A long command goes without its text; termica then
        # reads it from the screen.
        if ($encoded.Length -gt 1900) {
            [Console]::Write("$esc]133;C$bell")
        } else {
            [Console]::Write("$esc]133;C;cmdline_url=$encoded$bell")
        }
        $Global:__termica_ran = $true
        [Microsoft.PowerShell.PSConsoleReadLine]::AcceptLine()
    }
}
