<#
.SYNOPSIS
    Creates an isolated termica sandbox for user verification.

.DESCRIPTION
    Copies a termica build into a sandbox folder with its own config folder,
    so testing never touches your own settings, sessions, trust answers or
    recordings. The sandbox holds:

      bin\              termica.exe and its DLLs
      shell\            the shell integration scripts
      locales\          termica.pot translation template (IP-302)
      tools\            program-status-demo.ps1, approval-demo.ps1
      appdata\termica\  termica.lua generated from features.json
      home\             demo files the checklist uses (paths, hints, wide
                        text, fake secrets, a demo project, a broken project,
                        a demo plugin)
      Start-Termica.cmd / Start-Termica.ps1   launchers that set APPDATA
      features.json, sandbox.json

    Profile 'all' turns on every additional (opt-in) feature marked for the
    sandbox in features.json; profile 'core' leaves them off (commented out
    in termica.lua) so only the defaults are tested.

.PARAMETER Exe
    The termica.exe to copy. Default: zig-out\bin\termica.exe.

.PARAMETER Path
    Sandbox folder. Default: %LOCALAPPDATA%\termica-uv-sandbox.

.PARAMETER Profile
    'all' (default) or 'core'.

.PARAMETER Enable
    Feature IDs to turn on even with profile core, for example -Enable IP-204.

.PARAMETER Force
    Replace an existing sandbox (only a folder this script created).

.EXAMPLE
    pwsh -File tools\user-verification\New-TermicaSandbox.ps1 -Force
    & "$env:LOCALAPPDATA\termica-uv-sandbox\Start-Termica.cmd"
#>
[CmdletBinding()]
param(
    [string]   $Exe = (Join-Path $PSScriptRoot '..\..\zig-out\bin\termica.exe'),
    [string]   $Path = (Join-Path $env:LOCALAPPDATA 'termica-uv-sandbox'),
    [ValidateSet('all', 'core')] [Alias('Profile')]
    [string]   $ConfigProfile = 'all',
    [string[]] $Enable = @(),
    [switch]   $Force
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 3
Import-Module (Join-Path $PSScriptRoot 'UserVerification.psm1') -Force
$Repo = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if (-not (Test-Path $Exe)) { throw "termica.exe not found at $Exe. Build it first (zig build) or pass -Exe." }
$Exe = (Resolve-Path $Exe).Path
$manifestPath = Join-Path $PSScriptRoot 'features.json'
$manifest = Read-UvFeatures $manifestPath

# ------------------------------------------------------------ the folder --

$Path = [IO.Path]::GetFullPath($Path)
$marker = Join-Path $Path 'sandbox.json'
if (Test-Path $Path) {
    if (-not (Test-Path $marker)) { throw "$Path exists and is not a termica sandbox; choose another -Path." }
    if (-not $Force) { throw "$Path already exists. Pass -Force to replace it." }
    $running = @(Get-Process termica -ErrorAction SilentlyContinue |
        Where-Object { $_.Path -and $_.Path.StartsWith($Path, [StringComparison]::OrdinalIgnoreCase) })
    if ($running.Count) { throw "A sandbox termica is still running (PID $($running.Id -join ', ')). Close it first." }
    [IO.Directory]::Delete($Path, $true)
}
$Bin = Join-Path $Path 'bin'
$Config = Join-Path $Path 'appdata\termica'
$HomeDir = Join-Path $Path 'home'
foreach ($d in $Bin, $Config, $HomeDir, (Join-Path $Path 'shell'), (Join-Path $Path 'locales'), (Join-Path $Path 'tools')) {
    $null = New-Item -ItemType Directory -Force $d
}

function Write-Text([string] $File, [string] $Text) {
    $null = New-Item -ItemType Directory -Force (Split-Path $File)
    [IO.File]::WriteAllText($File, $Text.Replace("`r`n", "`n"), [Text.UTF8Encoding]::new($false))
}

# ------------------------------------------------------------- the build --

Get-ChildItem (Split-Path $Exe) -File |
    Where-Object { $_.Extension -notin '.pdb', '.ps1' } |
    Copy-Item -Destination $Bin
Copy-Item (Join-Path $Repo 'shell\*') (Join-Path $Path 'shell')
Copy-Item (Join-Path $Repo 'locales\termica.pot') (Join-Path $Path 'locales')
Copy-Item (Join-Path $Repo 'tools\program-status-demo.ps1') (Join-Path $Path 'tools')
Copy-Item (Join-Path $Repo 'tools\approval-demo.ps1') (Join-Path $Path 'tools')
Copy-Item (Join-Path $Repo 'examples\modules') (Join-Path $Config 'modules') -Recurse
Copy-Item $manifestPath $Path

# ------------------------------------------------------------ the config --

$conditions = @()
if (-not (Get-Command code -ErrorAction SilentlyContinue)) { $conditions += 'no-vscode' }
Write-Text (Join-Path $Config 'termica.lua') (New-UvLua $manifest $Path $HomeDir $ConfigProfile $Enable $conditions)

# --------------------------------------------------------- the launchers --

Write-Text (Join-Path $Path 'Start-Termica.cmd') @"
@echo off
rem Starts the sandbox termica with its own config folder. Arguments pass through.
set "APPDATA=%~dp0appdata"
start "" "%~dp0bin\termica.exe" %*
"@
Write-Text (Join-Path $Path 'Start-Termica.ps1') @'
# Starts the sandbox termica with its own config folder. Arguments pass
# through, for example: .\Start-Termica.ps1 --fresh, mux start uvsandbox,
# plugin list, update status, or ctl read-screen.
$env:APPDATA = Join-Path $PSScriptRoot 'appdata'
$exe = Join-Path $PSScriptRoot 'bin\termica.exe'
$cli = @('mux', 'plugin', 'update', 'ctl', 'doctor', 'themes', '--selftest', '--version', '--help', '-h', '-v')
if ($args.Count -and $args[0] -in $cli) { & $exe @args } else { Start-Process $exe -ArgumentList $args }
'@

# ------------------------------------------------------------ demo files --

$mainC = (1..60 | ForEach-Object { "/* line $_ */" }) -join "`n"
Write-Text (Join-Path $HomeDir 'src\main.c') ($mainC + "`n")
Write-Text (Join-Path $HomeDir 'a file.rs') (((1..10) | ForEach-Object { "// line $_" }) -join "`n")
Write-Text (Join-Path $HomeDir 'paths.txt') @"
src\main.c:42:5: error: a relative compiler path (Ctrl+click opens line 42)
$HomeDir\src\main.c(10,3): warning C4100: an MSVC path
$HomeDir\a file.rs:7:2: note: a path with a space
src\missing.c:1:1: error: this file does not exist (toast)
\\server\share\remote.c:3:1: a network path (refused with a toast)
version 1.2.3 at 12:30 is not a path
"@
Write-Text (Join-Path $HomeDir 'hints.txt') @"
docs:  https://example.com/termica/docs
hash:  3f2a9c1d8e7b6a5f4e3d2c1b0a9f8e7d6c5b4a3f
uuid:  4b0f6a52-8a8e-4d6c-9a43-2f1d5f9c7e10
ip:    192.168.10.20
path:  src\main.c:12
"@
$e = [char]27
Write-Text (Join-Path $HomeDir 'wide.txt') @"
Wide characters: 日本語のテキスト 한국어 中文 😀 ✓
Colours: $e[31mred$e[0m $e[32mgreen$e[0m $e[1;34mbold blue$e[0m
Underlines: $e[4msingle$e[0m $e[4:3mcurly$e[0m $e[21mdouble$e[0m
"@
# Fake secrets, assembled here so the repository holds no secret-shaped text.
Write-Text (Join-Path $HomeDir 'secrets.txt') (@(
    'Fake secrets for the redaction review (none of these are real):'
    'AWS_ACCESS_KEY_ID=' + 'AKIA' + 'UVSANDBOXEXAMPLE'
    'GITHUB_TOKEN=' + 'ghp_' + 'uvsandbox0123456789abcdefghijklmnopqr'
    'DB_PASSWORD=' + 'sandbox-' + 'not-a-real-password'
    'Authorization: Bearer ' + 'eyJhbGciOiJIUzI1NiJ9' + '.eyJzdWIiOiJ1diJ9.' + 'c2FuZGJveC1zaWduYXR1cmU'
) -join "`n")
Write-Text (Join-Path $HomeDir 'demo-project\.termica.toml') @'
# Demo project for IP-201. Entering this folder asks before applying it.
version = 1
name = "uv-demo"
theme = "light"

[env]
UV_DEMO = "on"

[[tabs]]
title = "code"
cwd = "src"
run = "Write-Host project-ready UV_DEMO=$env:UV_DEMO"

[[tabs.panes]]
split = "down"
run = "Get-ChildItem"

[[tabs]]
title = "notes"
cwd = "notes"
'@
Write-Text (Join-Path $HomeDir 'demo-project\src\app.txt') "demo source`n"
Write-Text (Join-Path $HomeDir 'demo-project\notes\todo.txt') "demo notes`n"
Write-Text (Join-Path $HomeDir 'broken-project\.termica.toml') @'
# Deliberately broken for IP-201: an unknown key is an error.
version = 1
colour = "red"
'@
Write-Text (Join-Path $HomeDir 'demo-plugin\plugin.toml') @'
# Demo plugin for IP-303. Install with: ..\bin\termica.exe plugin install demo-plugin --grant all
name = "hello"
version = "1.0.0"
description = "Demo plugin for user verification"

[capabilities]
notifications = true
'@
Write-Text (Join-Path $HomeDir 'demo-plugin\init.lua') @'
termica.palette.register("Hi", function(w)
    w:toast("info", "hi")
end)
'@

# ----------------------------------------------------------- the marker --

[ordered]@{
    created = (Get-Date).ToString('s')
    release = $manifest.release
    exe     = $Exe
    profile = $ConfigProfile
    enable  = $Enable
    repo    = $Repo
} | ConvertTo-Json | Set-Content -Encoding utf8 $marker

Write-Host "Sandbox ready: $Path (profile $ConfigProfile)" -ForegroundColor Green
Write-Host "  config:  $(Join-Path $Config 'termica.lua')"
Write-Host "  start:   & '$(Join-Path $Path 'Start-Termica.cmd')'"
