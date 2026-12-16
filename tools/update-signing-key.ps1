<#
.SYNOPSIS
    Make and use the key that signs termica release checksums (IP-305).

.DESCRIPTION
    -Generate writes a new ECDSA P-256 private key (PKCS#8 PEM) and prints
    the public key as the 130 hex digits for src/app/update_key.h. Store
    the PEM text as the TERMICA_UPDATE_SIGNING_KEY secret of the GitHub
    repository; the release workflow then signs SHA256SUMS. Keep the file
    offline; anyone holding it can sign releases termica will install.

    -Sums DIR writes DIR\SHA256SUMS for the zips in DIR (sha256sum format).

    -Sign FILE writes FILE.sig, a DER signature of FILE, with -KeyFile.
    The release workflow does the same with openssl on Linux.

.EXAMPLE
    pwsh -File tools/update-signing-key.ps1 -Generate -KeyFile $HOME\termica-update.pem

.EXAMPLE
    pwsh -File tools/update-signing-key.ps1 -Sums dist
    pwsh -File tools/update-signing-key.ps1 -Sign dist\SHA256SUMS -KeyFile $HOME\termica-update.pem
#>
[CmdletBinding()]
param(
    [switch] $Generate,
    [string] $Sums,
    [string] $Sign,
    [string] $KeyFile = (Join-Path (Get-Location) 'termica-update-signing.pem'),
    [switch] $PublicKey
)

$ErrorActionPreference = 'Stop'

function Get-PublicHex([System.Security.Cryptography.ECDsa] $key) {
    $q = $key.ExportParameters($false).Q
    '04' + [Convert]::ToHexString($q.X).ToLowerInvariant() + [Convert]::ToHexString($q.Y).ToLowerInvariant()
}

function Read-Key {
    if (-not (Test-Path -LiteralPath $KeyFile)) { throw "No key file at $KeyFile" }
    $key = [System.Security.Cryptography.ECDsa]::Create()
    $key.ImportFromPem((Get-Content -Raw -LiteralPath $KeyFile))
    if ($key.KeySize -ne 256) { throw 'The key is not P-256.' }
    $key
}

if ($Generate) {
    if (Test-Path -LiteralPath $KeyFile) { throw "$KeyFile exists; not overwriting a signing key." }
    $key = [System.Security.Cryptography.ECDsa]::Create([System.Security.Cryptography.ECCurve+NamedCurves]::nistP256)
    Set-Content -LiteralPath $KeyFile -Value $key.ExportPkcs8PrivateKeyPem() -Encoding ascii
    Write-Host "Private key: $KeyFile"
    Write-Host '  Store its text as the TERMICA_UPDATE_SIGNING_KEY repository secret, then keep it offline.'
    Write-Host 'Public key for src/app/update_key.h (TERMICA_UPDATE_PUBLIC_KEY):'
    Get-PublicHex $key
    return
}

if ($PublicKey) {
    Get-PublicHex (Read-Key)
    return
}

if ($Sums) {
    $lines = Get-ChildItem -LiteralPath $Sums -Filter '*.zip' | Sort-Object Name | ForEach-Object {
        "$((Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant())  $($_.Name)"
    }
    if (-not $lines) { throw "No zips in $Sums" }
    $out = Join-Path $Sums 'SHA256SUMS'
    [IO.File]::WriteAllText($out, (($lines -join "`n") + "`n"))
    Write-Host "Wrote $out"
}

if ($Sign) {
    $key = Read-Key
    $data = [IO.File]::ReadAllBytes((Resolve-Path -LiteralPath $Sign))
    $sig = $key.SignData($data, [System.Security.Cryptography.HashAlgorithmName]::SHA256,
        [System.Security.Cryptography.DSASignatureFormat]::Rfc3279DerSequence)
    [IO.File]::WriteAllBytes("$((Resolve-Path -LiteralPath $Sign).Path).sig", $sig)
    Write-Host "Wrote $Sign.sig"
}

if (-not ($Generate -or $Sums -or $Sign -or $PublicKey)) {
    Get-Help $PSCommandPath -Detailed
}
