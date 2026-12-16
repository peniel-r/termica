# Updating termica

termica never checks for updates on its own. When you want one, run:

```powershell
termica update status     # installed and previous version, signing key
termica update check      # is a newer signed release out?
termica update apply      # download, verify and install it
termica update rollback   # go back to the version before
```

`apply` and `check` take `--version 0.6.0` to pick a release (a
downgrade is allowed when you name it) and `--from` to read a release from
another https URL or a local folder holding the zips, `SHA256SUMS` and
`SHA256SUMS.sig`.

## How a release is verified

Each GitHub release carries `SHA256SUMS`, the SHA-256 of every zip, and
`SHA256SUMS.sig`, an ECDSA P-256 signature of that file. termica:

1. downloads both over HTTPS (WinHTTP, your system proxy settings);
2. checks the signature with the public key built into termica, using
   Windows CNG, and stops if it does not verify;
3. picks `termica-<version>-windows-<arch>.zip` for this machine from the
   signed list, downloads it and stops unless its SHA-256 matches.

Nothing is changed on disk until all three pass.

A build without a key in `src/app/update_key.h` (forks, local builds)
refuses to install anything; install the zip with its `install.ps1`
instead, or pass your own key with `--public-key <hex>`.

## Staged install and rollback

The update is extracted (with Windows' own `tar.exe`) into
`<install>.staged`, next to the install folder. Then the entries the new
version replaces are moved into `<install>.previous` and the new ones
into place. Windows lets running programs' files be renamed, so open
termica windows keep working; they run the old version until you close
them. If any move fails, every move is undone.

`rollback` swaps the two versions back, so running it twice returns to
the newer one. Files that only the newer version has are taken out with
it. Files of your own in the install folder are never moved. Your
configuration lives in `%APPDATA%\termica` and is not touched.

The install folder must be a release install (with `VERSION` and `ARCH`);
development builds refuse unless you pass `--force`.

## For maintainers

`tools/update-signing-key.ps1 -Generate` makes the key pair. Put the
printed public key in `src/app/update_key.h` and the PEM text in the
repository secret `TERMICA_UPDATE_SIGNING_KEY`; the release workflow then
signs `SHA256SUMS` with openssl and checks the signature before
publishing. Without the secret it publishes an unsigned `SHA256SUMS` and
warns.
