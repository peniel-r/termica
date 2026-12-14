<#
.SYNOPSIS
    termica user verification in one run: sandbox, self tests, end-to-end
    verifier, and a filled-in checklist.

.DESCRIPTION
    1. Builds termica when -Build is given or no build exists.
    2. Creates the sandbox (New-TermicaSandbox.ps1): an isolated copy of the
       build with its own config folder and demo files.
    3. Runs the built-in self tests (termica --selftest) of the sandbox copy.
    4. Runs the end-to-end verifier (tools\verify-v0.4.ps1) against the
       sandbox copy. It opens its own termica windows, drives them through
       the automation IPC and closes only the windows it started. Expect a
       few minutes and some Windows notifications; do not type into the test
       windows while it runs.
    5. Writes <sandbox>\results\CHECKLIST.md: every feature with its tier
       (core or additional), how to enable it, the automated checks ticked
       from this run, and the manual steps to do yourself.

    Exit code: the number of failed automated checks (0 = all passed).

.PARAMETER Exe
    termica.exe to verify. Default: zig-out\bin\termica.exe.

.PARAMETER Build
    Run `zig build` first.

.PARAMETER Sandbox
    Sandbox folder. Default: %LOCALAPPDATA%\termica-uv-sandbox. Replaced on
    each run (only a folder the sandbox script created).

.PARAMETER Profile
    Sandbox profile for the manual part: 'all' (default; additional features
    on) or 'core' (defaults only). The automated verifier sets up its own
    configuration either way.

.PARAMETER Only
    Run only these verifier sections, for example -Only IP-204,IP-205.

.PARAMETER Perf
    Also run the ~30 minute throughput budget.

.PARAMETER SkipAutomated
    Only create the sandbox and a blank checklist.

.PARAMETER Template
    Only regenerate the blank checklist at tools\user-verification\CHECKLIST.md
    (after editing features.json or the verifier) and exit.

.EXAMPLE
    pwsh -File tools\user-verification\Invoke-UserVerification.ps1
.EXAMPLE
    pwsh -File tools\user-verification\Invoke-UserVerification.ps1 -Build -Profile core
#>
[CmdletBinding()]
param(
    [string]   $Exe = (Join-Path $PSScriptRoot '..\..\zig-out\bin\termica.exe'),
    [switch]   $Build,
    [string]   $Sandbox = (Join-Path $env:LOCALAPPDATA 'termica-uv-sandbox'),
    [ValidateSet('all', 'core')] [Alias('Profile')]
    [string]   $ConfigProfile = 'all',
    [string[]] $Only = @(),
    [switch]   $Perf,
    [switch]   $SkipAutomated,
    [switch]   $Template,
    [string]   $Review = ''
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3
Import-Module (Join-Path $PSScriptRoot 'UserVerification.psm1') -Force
# pwsh -File passes -Only IP-1,IP-2 as one string.
$Only = @($Only | ForEach-Object { $_ -split ',' } | ForEach-Object Trim | Where-Object { $_ })
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$Verifier = Join-Path $Repo 'tools\verify-v0.4.ps1'
$manifest = Read-UvFeatures
$cases = Get-UvVerifierCases $Verifier

function Write-Utf8([string] $File, [string] $Text) {
    [IO.File]::WriteAllText($File, $Text, [Text.UTF8Encoding]::new($false))
}

if ($Review) {
    $items = Get-UvReview $Review
    $md = [System.Collections.Generic.List[string]]::new()
    $md.Add("# Review of $Review"); $md.Add('')
    $md.Add('| ID | Feature | Status | Open steps | Failed checks | Notes |'); $md.Add('| --- | --- | --- | --- | --- | --- |')
    foreach ($i in $items) {
        $md.Add("| $($i.Id) | $($i.Title) | $($i.Status) | $($i.Open.Count) | $($i.Failed.Count) | $($i.Notes.Replace('|', '\|')) |")
        $c = switch ($i.Status) { 'accepted' { 'Green' } 'not accepted' { 'Red' } default { 'Yellow' } }
        Write-Host ("{0,-7} {1,-28} {2}" -f $i.Id, $i.Status, $i.Title) -ForegroundColor $c
        foreach ($o in $i.Open) { Write-Host "        open: $o" -ForegroundColor DarkYellow }
        foreach ($o in $i.Failed) { Write-Host "        failed: $o" -ForegroundColor Red }
        if ($i.Notes) { Write-Host "        note: $($i.Notes)" -ForegroundColor DarkGray }
    }
    $md.Add('')
    foreach ($i in $items | Where-Object { $_.Open.Count -or $_.Failed.Count }) {
        $md.Add("## $($i.Id) — $($i.Title)"); $md.Add('')
        foreach ($o in $i.Open) { $md.Add("- [ ] open step $o") }
        foreach ($o in $i.Failed) { $md.Add("- [ ] failed check: $o") }
        $md.Add('')
    }
    $out = Join-Path (Split-Path $Review) 'REVIEW.md'
    Write-Utf8 $out ($md -join "`n")
    Write-Host "Review written: $out"
    exit @($items | Where-Object { $_.Status -ne 'accepted' }).Count
}

if ($Template) {
    $out = Join-Path $PSScriptRoot 'CHECKLIST.md'
    Write-Utf8 $out (New-UvChecklist -Manifest $manifest -Cases $cases)
    Write-Host "Blank checklist written: $out"
    exit 0
}

# ------------------------------------------------------------------ build --

if ($Build -or -not (Test-Path $Exe)) {
    Write-Host '== Building termica (zig build)' -ForegroundColor Cyan
    Push-Location $Repo
    try { zig build; if ($LASTEXITCODE) { throw "zig build failed ($LASTEXITCODE)" } } finally { Pop-Location }
}

# ---------------------------------------------------------------- sandbox --

Write-Host '== Creating the sandbox' -ForegroundColor Cyan
& (Join-Path $PSScriptRoot 'New-TermicaSandbox.ps1') -Exe $Exe -Path $Sandbox -ConfigProfile $ConfigProfile -Force
$Sandbox = [IO.Path]::GetFullPath($Sandbox)
$SandboxExe = Join-Path $Sandbox 'bin\termica.exe'
$ResultsDir = Join-Path $Sandbox 'results'
$null = New-Item -ItemType Directory -Force $ResultsDir
$version = (Get-Content -Raw (Join-Path $Sandbox 'bin\VERSION') -ErrorAction SilentlyContinue)
$info = [ordered]@{
    Version = if ($version) { $version.Trim() } else { $manifest.release }
    Exe     = $Exe
    Sandbox = $Sandbox
    Profile = "$ConfigProfile (Start-Termica.cmd)"
    Date    = (Get-Date).ToString('yyyy-MM-dd HH:mm')
}
$checklist = Join-Path $ResultsDir 'CHECKLIST.md'
$docsBase = 'file:///' + $Repo.Replace('\', '/')

if ($SkipAutomated) {
    Write-Utf8 $checklist (New-UvChecklist -Manifest $manifest -Cases $cases -Info $info -DocsBase $docsBase)
    Write-Host "Checklist (automated part not run): $checklist" -ForegroundColor Yellow
    exit 0
}

# ------------------------------------------------------------- self tests --

Write-Host '== Built-in self tests (termica --selftest)' -ForegroundColor Cyan
$stOut = Join-Path $ResultsDir 'selftest.txt'
$stErr = Join-Path $ResultsDir 'selftest-stderr.txt'
$st = Start-Process -FilePath $SandboxExe -ArgumentList '--selftest' -Wait -PassThru -NoNewWindow `
    -WorkingDirectory $Repo -RedirectStandardOutput $stOut -RedirectStandardError $stErr
$lines = Get-Content -Encoding utf8 $stOut
$self = @{
    Pass = @($lines | Where-Object { $_ -like 'PASS*' }).Count
    Fail = @($lines | Where-Object { $_ -like 'FAIL*' }).Count + $(if ($st.ExitCode) { 1 } else { 0 })
}
$color = if ($self.Fail) { 'Red' } else { 'Green' }
Write-Host "  $($self.Pass) passed, $($self.Fail) failed (exit $($st.ExitCode)); log: $stOut" -ForegroundColor $color

# --------------------------------------------------------------- verifier --

Write-Host '== End-to-end verifier (tools\verify-v0.4.ps1)' -ForegroundColor Cyan
$e2e = Join-Path $ResultsDir 'e2e'
function Quote([string] $s) { "'" + $s.Replace("'", "''") + "'" }
$command = "& $(Quote $Verifier) -Exe $(Quote $SandboxExe) -OutDir $(Quote $e2e)"
if ($Only.Count) { $command += ' -Only ' + (($Only | ForEach-Object { Quote $_ }) -join ',') }
if ($Perf) { $command += ' -Perf' }
$command += '; exit $LASTEXITCODE'
& pwsh -NoProfile -Command $command
$vExit = $LASTEXITCODE
$resultsJson = Join-Path $e2e 'results.json'
$results = @()
if (Test-Path $resultsJson) { $results = @(Get-Content -Raw -Encoding utf8 $resultsJson | ConvertFrom-Json) }
else { Write-Host "  The verifier wrote no results.json (exit $vExit)." -ForegroundColor Red }
$info['Report'] = Join-Path $e2e 'report.html'

# -------------------------------------------------------------- checklist --

Write-Utf8 $checklist (New-UvChecklist -Manifest $manifest -Cases $cases -Results $results `
        -SelfTest $self -Info $info -DocsBase $docsBase)
$failed = @($results | Where-Object { $_.Ok -eq $false }).Count + $self.Fail
if (-not $results.Count) { $failed = [Math]::Max($failed, 1) }
$passed = @($results | Where-Object { $_.Ok -eq $true }).Count

Write-Host ''
Write-Host '== Summary' -ForegroundColor Cyan
foreach ($f in $manifest.features) {
    $section = Get-UvProp $f 'verifier'
    $tier = if ($f.tier -eq 'core') { 'core      ' } else { 'additional' }
    $state = 'self tests only'
    if ($section) {
        $rows = @($results | Where-Object { $_.Section -eq $section -and $null -ne $_.Ok })
        $bad = @($rows | Where-Object { -not $_.Ok }).Count
        $state = if (-not $rows.Count) { 'not run' } elseif ($bad) { "FAIL $bad of $($rows.Count)" } else { "pass $($rows.Count)/$($rows.Count)" }
    }
    $c = if ($state -like 'FAIL*') { 'Red' } elseif ($state -like 'pass*') { 'Green' } else { 'DarkGray' }
    Write-Host ("  {0,-7} {1}  {2,-40} {3}" -f $f.id, $tier, $f.title, $state) -ForegroundColor $c
}
Write-Host ''
$color = if ($failed) { 'Red' } else { 'Green' }
Write-Host "Automated: $passed verifier checks passed, $failed failed (self tests: $($self.Pass) passed, $($self.Fail) failed)." -ForegroundColor $color
Write-Host "Checklist: $checklist"
Write-Host "Report:    $($info.Report)"
Write-Host "Manual:    & '$(Join-Path $Sandbox 'Start-Termica.cmd')'  then follow the checklist's manual steps."
exit $failed
