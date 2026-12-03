<#
.SYNOPSIS
    Build termica and package it as a release zip.

.DESCRIPTION
    Builds the "release" preset (no "-dev" version suffix) through build.ps1,
    stages the release layout with `cmake --install --component termica`,
    checks that the staged copy runs and passes its self test from the
    package directory (which exercises the bundled ConPTY), and writes

        dist\termica-<version>-windows-<arch>.zip
        dist\termica-<version>-windows-<arch>.zip.sha256

    The zip holds one top-level folder with termica.exe, ghostty-vt.dll,
    conpty.dll, OpenConsole.exe, install.ps1, VERSION, the README, LICENSE,
    third-party notices and a licenses\ folder.

.PARAMETER Preset
    CMake preset to build. Defaults to "release".

.PARAMETER OutputDir
    Where the zip goes. Defaults to dist\ in the checkout.

.PARAMETER SkipSelfTest
    Package without running the staged self test.

.EXAMPLE
    pwsh -File ./scripts/package.ps1
#>
[CmdletBinding()]
param(
    [string] $Preset = 'release',
    [string] $OutputDir,
    [switch] $SkipSelfTest
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

$project = Split-Path -Parent $PSScriptRoot
if (-not $OutputDir) { $OutputDir = Join-Path $project 'dist' }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)

function Write-Step($message) { Write-Host "==> $message" -ForegroundColor Cyan }

& (Join-Path $project 'build.ps1') -Preset $Preset

$buildDir = Join-Path $project "build\$Preset"
$cache = Get-Content -LiteralPath (Join-Path $buildDir 'CMakeCache.txt')
function Get-CacheValue([string] $name) {
    $line = $cache | Where-Object { $_ -match "^$name(:[A-Z]+)?=" } | Select-Object -First 1
    if (-not $line) { throw "$name is not in $buildDir\CMakeCache.txt" }
    return ($line -split '=', 2)[1]
}

$version = (Get-Content -LiteralPath (Join-Path $buildDir 'VERSION') -TotalCount 1).Trim()
switch (Get-CacheValue 'GHOSTTY_ARCH') {
    'x86_64'  { $arch = 'x64' }
    'aarch64' { $arch = 'arm64' }
    default   { throw "Unknown architecture $_" }
}
$name = "termica-$version-windows-$arch"
$stage = Join-Path $OutputDir $name
$zip = Join-Path $OutputDir "$name.zip"

Write-Step "Stage $name"
foreach ($path in $stage, $zip, "$zip.sha256") {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
}
& cmake --install $buildDir --component termica --prefix $stage
if ($LASTEXITCODE -ne 0) { throw "cmake --install failed ($LASTEXITCODE)" }

$required = 'termica.exe', 'ghostty-vt.dll', 'conpty.dll', 'OpenConsole.exe',
            'install.ps1', 'VERSION', 'LICENSE', 'THIRD_PARTY_NOTICES.md'
foreach ($file in $required) {
    if (-not (Test-Path -LiteralPath (Join-Path $stage $file))) {
        throw "The staged package lacks $file"
    }
}

if (-not $SkipSelfTest) {
    Write-Step "Self test from the staged package"
    $log = Join-Path $OutputDir "$name-selftest.log"
    $process = Start-Process -FilePath (Join-Path $stage 'termica.exe') `
        -ArgumentList '--selftest' -WorkingDirectory $stage -NoNewWindow `
        -RedirectStandardOutput $log -PassThru
    $process.WaitForExit()
    $output = Get-Content -LiteralPath $log -Raw
    Remove-Item -LiteralPath $log -Force
    if ($process.ExitCode -ne 0) {
        Write-Host $output
        throw "The staged self test failed (exit $($process.ExitCode))"
    }
    if ($output -notmatch 'PASS\s+the bundled ConPTY forwards the APC image payload') {
        Write-Host $output
        throw 'The staged termica did not load the bundled ConPTY'
    }
    Write-Host "  passed, with the bundled ConPTY"
}

Write-Step "Zip"
# The archive holds the folder itself, so extracting gives termica-<ver>-...\
Compress-Archive -LiteralPath $stage -DestinationPath $zip -CompressionLevel Optimal
$hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
Set-Content -LiteralPath "$zip.sha256" -Value "$hash  $name.zip" -Encoding ascii -NoNewline
Remove-Item -LiteralPath $stage -Recurse -Force

$size = [math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 2)
Write-Step "Done"
Write-Host "  $zip  ($size MB)" -ForegroundColor Green
Write-Host "  sha256 $hash"
