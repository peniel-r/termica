<#
.SYNOPSIS
    Build termica and package it as a release zip.

.DESCRIPTION
    Builds with Zig 0.17.1 and -Drelease=true into an install prefix,
    flattens its bin directory into the release layout,
    checks that the staged copy runs and passes its self test from the
    package directory (which exercises the bundled ConPTY), and writes

        dist\termica-<version>-windows-<arch>.zip
        dist\termica-<version>-windows-<arch>.zip.sha256

    The zip holds one top-level folder with termica.exe, ghostty-vt.dll,
    conpty.dll, OpenConsole.exe, install.ps1, VERSION, the README, LICENSE,
    third-party notices, starter configs (`termica.lua`, `statusbar.toml`,
    `top_bar.toml`), `examples/` (bars, themes, and Lua modules including
    `folder_tree.lua`), `integrations/`, and `licenses/`.

.PARAMETER Target
    Optional Zig Windows target: x86_64-windows-gnu or aarch64-windows-gnu.

.PARAMETER OutputDir
    Where the zip goes. Defaults to dist\ in the checkout.

.PARAMETER SkipSelfTest
    Package without running the staged self test.

.PARAMETER ZigPath
    Compiler executable. Defaults to the local build/tools toolchain, then PATH.

.PARAMETER Install
    After the zip is written, run install.ps1 from the staged package.

.PARAMETER InstallDir
    Install location passed to install.ps1 (requires -Install).

.PARAMETER NoPath
    Pass -NoPath to install.ps1 (requires -Install).

.PARAMETER NoShortcut
    Pass -NoShortcut to install.ps1 (requires -Install).

.EXAMPLE
    pwsh -File ./scripts/package.ps1
#>
[CmdletBinding()]
param(
    [string] $Target,
    [string] $OutputDir,
    [switch] $SkipSelfTest,
    [ValidateSet('Debug', 'ReleaseSafe', 'ReleaseFast', 'ReleaseSmall')]
    [string] $Optimize = 'ReleaseFast',
    [bool] $Sanitize = $false,
    [ValidateNotNullOrEmpty()]
    [string] $ZigPath,
    [switch] $Install,
    [ValidateNotNullOrEmpty()]
    [string] $InstallDir,
    [switch] $NoPath,
    [switch] $NoShortcut
)

$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $false

if (-not $Install -and ($InstallDir -or $NoPath -or $NoShortcut)) {
    throw '-InstallDir, -NoPath and -NoShortcut require -Install.'
}

$project = Split-Path -Parent $PSScriptRoot
if (-not $OutputDir) { $OutputDir = Join-Path $project 'dist' }
$OutputDir = [IO.Path]::GetFullPath($OutputDir)

function Write-Step($message) { Write-Host "==> $message" -ForegroundColor Cyan }

Set-Location $project
. (Join-Path $project 'build-support/zig.ps1')
$zig = Resolve-TermicaZig -Project $project -ZigPath $ZigPath
if ($Target -and $Target -notmatch '^(x86_64|aarch64)-windows(-gnu)?$') {
    throw 'Release zips require a Windows x86_64 or aarch64 target (for example, -Target aarch64-windows-gnu).'
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$stage = Join-Path $OutputDir ('.termica-stage-' + [guid]::NewGuid().ToString('N'))
$buildArgs = @('build', '-Drelease=true', "-Doptimize=$Optimize",
    "-Dsanitize=$($Sanitize.ToString().ToLowerInvariant())", '--prefix', $stage)
if ($Target) { $buildArgs += "-Dtarget=$Target" }
Write-Step 'Build and stage release'
& $zig @buildArgs
if ($LASTEXITCODE -ne 0) { throw "zig build release failed ($LASTEXITCODE). Staging directory: $stage" }

$bin = Join-Path $stage 'bin'
$version = (Get-Content -LiteralPath (Join-Path $bin 'VERSION') -TotalCount 1).Trim()
$manifest = Get-Content -LiteralPath (Join-Path $project 'build.zig.zon') -Raw
if ($manifest -notmatch '(?m)^\s*\.version\s*=\s*"([^"]+)"') {
    throw 'build.zig.zon has no .version field.'
}
$expected = $Matches[1]
if ($version -ne $expected) { throw "Expected release VERSION $expected (build.zig.zon); staged '$version'." }
$stagedArch = (Get-Content -LiteralPath (Join-Path $bin 'ARCH') -TotalCount 1).Trim()
switch ($stagedArch) {
    { $_ -in 'x86_64', 'x64' } { $arch = 'x64' }
    { $_ -in 'aarch64', 'arm64' } { $arch = 'arm64' }
    default { throw "Unsupported Windows release architecture '$stagedArch'." }
}
if (-not (Test-Path -LiteralPath (Join-Path $bin 'termica.exe'))) {
    throw 'Release packaging requires a Windows build containing bin/termica.exe.'
}
Get-ChildItem -LiteralPath $bin -Force | Move-Item -Destination $stage
Remove-Item -LiteralPath $bin -Force
$name = "termica-$version-windows-$arch"
$releaseStage = Join-Path $OutputDir $name
$zip = Join-Path $OutputDir "$name.zip"
foreach ($path in $releaseStage, $zip, "$zip.sha256") {
    if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
}
Move-Item -LiteralPath $stage -Destination $releaseStage
$stage = $releaseStage

$required = 'termica.exe', 'ghostty-vt.dll', 'conpty.dll', 'OpenConsole.exe',
            'install.ps1', 'VERSION', 'ARCH', 'README.md', 'LICENSE', 'THIRD_PARTY_NOTICES.md',
            'licenses', 'licenses\clay.txt', 'examples', 'examples\modules\folder_tree.lua', 'examples\modules\serial_console.lua',
            'integrations', 'shell\termica-pwsh.ps1', 'shell\termica-bash.sh', 'shell\termica-zsh.sh',
            'termica.lua', 'statusbar.toml', 'top_bar.toml'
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
    $null = $process.Handle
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
try {
    # The archive holds the folder itself, so extracting gives termica-<ver>-...\
    Compress-Archive -LiteralPath $stage -DestinationPath $zip -CompressionLevel Optimal
    $hash = (Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash.ToLowerInvariant()
    Set-Content -LiteralPath "$zip.sha256" -Value "$hash  $name.zip" -Encoding ascii -NoNewline

    if ($Install) {
        Write-Step 'Install from staged package'
        $installArgs = @{}
        if ($InstallDir) { $installArgs.InstallDir = $InstallDir }
        if ($NoPath) { $installArgs.NoPath = $true }
        if ($NoShortcut) { $installArgs.NoShortcut = $true }
        & (Join-Path $stage 'install.ps1') @installArgs
    }
} finally {
    if (Test-Path -LiteralPath $stage) { Remove-Item -LiteralPath $stage -Recurse -Force }
}

$size = [math]::Round((Get-Item -LiteralPath $zip).Length / 1MB, 2)
Write-Step "Done"
Write-Host "  $zip  ($size MB)" -ForegroundColor Green
Write-Host "  sha256 $hash"
