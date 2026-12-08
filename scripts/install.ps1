<#
.SYNOPSIS
    Install or uninstall termica for the current user, without elevation.

.DESCRIPTION
    Copies the files next to this script into a per-user directory
    (default: %LOCALAPPDATA%\Programs\termica), adds that directory to the
    user PATH, creates a Start menu shortcut and registers an entry under
    Settings > Apps so termica can be removed like any other program.
    Everything lives under HKCU and the user profile; administrator rights
    are neither needed nor used.

    Running it again over an existing installation upgrades it in place.
    Missing starter configs (`termica.lua`, `statusbar.toml`, `top_bar.toml`,
    `modules/`, `bars/`, `themes/`, `integrations/`) are seeded into
    `%APPDATA%\termica` (or `~/.config/termica` fallback) without overwriting
    existing files. Uninstall never deletes user settings.

    Run it from the extracted release zip:

        powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1

.PARAMETER InstallDir
    Where to install. Defaults to %LOCALAPPDATA%\Programs\termica. The
    directory belongs to termica: an upgrade replaces its contents.

.PARAMETER Uninstall
    Remove the installation, the PATH entry, the shortcut and the Apps entry.

.PARAMETER NoPath
    Do not add the install directory to the user PATH.

.PARAMETER NoShortcut
    Do not create a Start menu shortcut.

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File .\install.ps1

.EXAMPLE
    powershell -NoProfile -ExecutionPolicy Bypass -File "$env:LOCALAPPDATA\Programs\termica\install.ps1" -Uninstall
#>
[CmdletBinding()]
param(
    [string] $InstallDir = (Join-Path $env:LOCALAPPDATA 'Programs\termica'),
    [switch] $Uninstall,
    [switch] $NoPath,
    [switch] $NoShortcut
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version 2.0

$AppName      = 'termica'
$UninstallKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\termica'
$Shortcut     = Join-Path ([Environment]::GetFolderPath('Programs')) 'termica.lnk'
# An uninstall without -InstallDir removes what was registered, which may
# be a custom directory.
if ($Uninstall -and -not $PSBoundParameters.ContainsKey('InstallDir') -and
        (Test-Path -LiteralPath $UninstallKey)) {
    $recorded = (Get-ItemProperty -LiteralPath $UninstallKey).InstallLocation
    if ($recorded) { $InstallDir = $recorded }
}
$InstallDir   = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')

# Files the release zip must contain; the rest (docs, licenses) is copied
# along with them.
$Required = @('termica.exe', 'ghostty-vt.dll', 'conpty.dll', 'OpenConsole.exe')

function Write-Step($message) { Write-Host "==> $message" -ForegroundColor Cyan }

# Tell running programs (Explorer, new shells) that the environment changed,
# the same notification the System Properties dialog sends.
function Send-EnvironmentChanged {
    if (-not ('Termica.NativeMethods' -as [type])) {
        Add-Type -Namespace Termica -Name NativeMethods -MemberDefinition @'
[DllImport("user32.dll", SetLastError = true, CharSet = CharSet.Unicode)]
public static extern System.IntPtr SendMessageTimeout(
    System.IntPtr hWnd, uint Msg, System.UIntPtr wParam, string lParam,
    uint fuFlags, uint uTimeout, out System.UIntPtr lpdwResult);
'@
    }
    $result = [UIntPtr]::Zero
    # HWND_BROADCAST, WM_SETTINGCHANGE, SMTO_ABORTIFHUNG, 5 s
    [void][Termica.NativeMethods]::SendMessageTimeout(
        [IntPtr]0xffff, 0x1A, [UIntPtr]::Zero, 'Environment', 2, 5000,
        [ref]$result)
}

# The user PATH is read and written raw, so entries like %USERPROFILE%\bin
# stay unexpanded and the value keeps its REG_EXPAND_SZ type.
function Get-UserPath {
    $key = [Microsoft.Win32.Registry]::CurrentUser.OpenSubKey('Environment')
    try {
        if (-not $key) { return '' }
        $value = $key.GetValue('Path', '',
            [Microsoft.Win32.RegistryValueOptions]::DoNotExpandEnvironmentNames)
        return [string]$value
    } finally {
        if ($key) { $key.Close() }
    }
}

function Set-UserPath([string] $value) {
    $key = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Environment')
    try {
        $key.SetValue('Path', $value,
            [Microsoft.Win32.RegistryValueKind]::ExpandString)
    } finally {
        $key.Close()
    }
    Send-EnvironmentChanged
}

function Test-SameDirectory([string] $a, [string] $b) {
    $expanded = [Environment]::ExpandEnvironmentVariables($a).TrimEnd('\')
    return [string]::Equals($expanded, $b,
        [StringComparison]::OrdinalIgnoreCase)
}

function Add-ToUserPath([string] $dir) {
    $entries = @((Get-UserPath) -split ';' | Where-Object { $_ })
    foreach ($entry in $entries) {
        if (Test-SameDirectory $entry $dir) { return $false }
    }
    Set-UserPath (($entries + $dir) -join ';')
    return $true
}

function Remove-FromUserPath([string] $dir) {
    $entries = @((Get-UserPath) -split ';' | Where-Object { $_ })
    $kept = @($entries | Where-Object { -not (Test-SameDirectory $_ $dir) })
    if ($kept.Count -eq $entries.Count) { return $false }
    Set-UserPath ($kept -join ';')
    return $true
}

# Files in use cannot be replaced or deleted; say so before touching anything.
function Assert-NotRunning([string] $dir) {
    $running = @(Get-Process -ErrorAction SilentlyContinue |
        Where-Object {
            $path = $null
            try { $path = $_.Path } catch { }
            $path -and [string]::Equals([IO.Path]::GetDirectoryName($path),
                $dir, [StringComparison]::OrdinalIgnoreCase)
        })
    if ($running.Count) {
        $names = ($running | ForEach-Object { "$($_.ProcessName) ($($_.Id))" }) -join ', '
        throw "Close termica first; these processes run from ${dir}: $names"
    }
}

function Assert-OwnedDirectory([string] $dir) {
    if (-not (Test-Path -LiteralPath $dir)) { return }
    if (-not (Test-Path -LiteralPath (Join-Path $dir 'termica.exe'))) {
        $items = @(Get-ChildItem -LiteralPath $dir -Force)
        if ($items.Count) {
            throw "$dir exists and is not a termica installation; choose another -InstallDir."
        }
    }
}

function Get-TermicaConfigDir {
    if ($env:APPDATA) { return Join-Path $env:APPDATA 'termica' }
    if ($env:XDG_CONFIG_HOME) { return Join-Path $env:XDG_CONFIG_HOME 'termica' }
    $homeDir = if ($env:USERPROFILE) { $env:USERPROFILE } else { $HOME }
    return Join-Path $homeDir '.config\termica'
}

function Copy-MissingTree([string] $srcDir, [string] $dstDir) {
    if (-not (Test-Path -LiteralPath $srcDir)) { return 0 }
    $copied = 0
    $srcRoot = [IO.Path]::GetFullPath($srcDir).TrimEnd('\')
    foreach ($file in Get-ChildItem -LiteralPath $srcRoot -Recurse -File) {
        $rel = $file.FullName.Substring($srcRoot.Length).TrimStart('\')
        $target = Join-Path $dstDir $rel
        if (-not (Test-Path -LiteralPath $target)) {
            $parent = Split-Path -Parent $target
            if (-not (Test-Path -LiteralPath $parent)) {
                New-Item -ItemType Directory -Path $parent -Force | Out-Null
            }
            Copy-Item -LiteralPath $file.FullName -Destination $target
            $copied++
        }
    }
    return $copied
}

function Seed-ConfigDirectory([string] $installDir) {
    $configDir = Get-TermicaConfigDir
    if (-not (Test-Path -LiteralPath $configDir)) {
        New-Item -ItemType Directory -Path $configDir -Force | Out-Null
    }
    $seeded = 0
    foreach ($name in 'termica.lua', 'statusbar.toml', 'top_bar.toml') {
        $src = Join-Path $installDir $name
        $dst = Join-Path $configDir $name
        if ((Test-Path -LiteralPath $src) -and -not (Test-Path -LiteralPath $dst)) {
            Copy-Item -LiteralPath $src -Destination $dst
            $seeded++
        }
    }
    $seeded += Copy-MissingTree (Join-Path $installDir 'examples\modules') (Join-Path $configDir 'modules')
    $seeded += Copy-MissingTree (Join-Path $installDir 'examples\bars') (Join-Path $configDir 'bars')
    $seeded += Copy-MissingTree (Join-Path $installDir 'examples\themes') (Join-Path $configDir 'themes')
    $seeded += Copy-MissingTree (Join-Path $installDir 'integrations') (Join-Path $configDir 'integrations')
    if ($seeded -gt 0) {
        Write-Host "  seeded $seeded missing config/integration file(s) into $configDir"
    } else {
        Write-Host "  kept existing configuration in $configDir"
    }
}

function Uninstall-Termica {
    Assert-OwnedDirectory $InstallDir
    Assert-NotRunning $InstallDir

    Write-Step "Removing termica from $InstallDir"
    if (Test-Path -LiteralPath $Shortcut) {
        Remove-Item -LiteralPath $Shortcut -Force
        Write-Host "  removed Start menu shortcut"
    }
    if (Remove-FromUserPath $InstallDir) {
        Write-Host "  removed $InstallDir from the user PATH"
    }
    if (Test-Path -LiteralPath $UninstallKey) {
        Remove-Item -LiteralPath $UninstallKey -Recurse -Force
        Write-Host "  removed the Apps entry"
    }
    if (Test-Path -LiteralPath $InstallDir) {
        # This script may be running from the directory it deletes.
        Set-Location -LiteralPath $env:TEMP
        Remove-Item -LiteralPath $InstallDir -Recurse -Force
        Write-Host "  deleted $InstallDir"
    }
    Write-Host "Settings in $(Join-Path $env:APPDATA 'termica') were kept." -ForegroundColor Green
}

function Install-Termica {
    $source = [IO.Path]::GetFullPath($PSScriptRoot).TrimEnd('\')
    foreach ($name in $Required) {
        if (-not (Test-Path -LiteralPath (Join-Path $source $name))) {
            throw "$name is missing next to install.ps1; run it from the extracted release zip."
        }
    }
    if (Test-SameDirectory $source $InstallDir) {
        throw "install.ps1 is running from $InstallDir; run the copy in the extracted release zip."
    }

    $identity = [Security.Principal.WindowsIdentity]::GetCurrent()
    $principal = New-Object Security.Principal.WindowsPrincipal($identity)
    if ($principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        Write-Warning "Running elevated is not needed; termica is installed for $env:USERNAME only."
    }

    Assert-OwnedDirectory $InstallDir
    Assert-NotRunning $InstallDir

    # Copy into a sibling directory first, so a failed copy leaves the
    # previous installation intact; then swap.
    $staging = "$InstallDir.new"
    if (Test-Path -LiteralPath $staging) {
        Remove-Item -LiteralPath $staging -Recurse -Force
    }
    Write-Step "Installing termica to $InstallDir"
    New-Item -ItemType Directory -Path $staging -Force | Out-Null
    Copy-Item -Path (Join-Path $source '*') -Destination $staging -Recurse -Force
    # A zip downloaded from the internet marks every extracted file; clear
    # the mark so Windows does not warn each time termica starts.
    Get-ChildItem -LiteralPath $staging -Recurse -File | Unblock-File

    if (Test-Path -LiteralPath $InstallDir) {
        Remove-Item -LiteralPath $InstallDir -Recurse -Force
    }
    Move-Item -LiteralPath $staging -Destination $InstallDir

    $exe = Join-Path $InstallDir 'termica.exe'
    $version = ''
    $versionFile = Join-Path $InstallDir 'VERSION'
    if (Test-Path -LiteralPath $versionFile) {
        $version = (Get-Content -LiteralPath $versionFile -TotalCount 1).Trim()
    }

    if (-not $NoShortcut) {
        $shell = New-Object -ComObject WScript.Shell
        $link = $shell.CreateShortcut($Shortcut)
        $link.TargetPath = $exe
        $link.WorkingDirectory = $env:USERPROFILE
        $link.IconLocation = "$exe,0"
        $link.Description = 'termica terminal'
        $link.Save()
        Write-Host "  Start menu shortcut: $Shortcut"
    }

    if (-not $NoPath) {
        if (Add-ToUserPath $InstallDir) {
            Write-Host "  added $InstallDir to the user PATH (new shells pick it up)"
        }
    }

    Seed-ConfigDirectory $InstallDir

    $sizeKb = [int]((Get-ChildItem -LiteralPath $InstallDir -Recurse -File |
        Measure-Object -Property Length -Sum).Sum / 1KB)
    $uninstall = 'powershell.exe -NoProfile -ExecutionPolicy Bypass -File "' +
        (Join-Path $InstallDir 'install.ps1') + '" -Uninstall -InstallDir "' +
        $InstallDir + '"'
    New-Item -Path $UninstallKey -Force | Out-Null
    $values = @{
        DisplayName          = $AppName
        DisplayVersion       = $version
        DisplayIcon          = "$exe,0"
        InstallLocation      = $InstallDir
        UninstallString      = $uninstall
        QuietUninstallString = $uninstall
    }
    foreach ($name in $values.Keys) {
        New-ItemProperty -Path $UninstallKey -Name $name -Value $values[$name] `
            -PropertyType String -Force | Out-Null
    }
    foreach ($name in 'NoModify', 'NoRepair') {
        New-ItemProperty -Path $UninstallKey -Name $name -Value 1 `
            -PropertyType DWord -Force | Out-Null
    }
    New-ItemProperty -Path $UninstallKey -Name EstimatedSize -Value $sizeKb `
        -PropertyType DWord -Force | Out-Null
    Write-Host "  registered under Settings > Apps"

    Write-Host "termica $version installed." -ForegroundColor Green
}

if ($Uninstall) {
    Uninstall-Termica
} else {
    Install-Termica
}
