/*
 * termica - the public key release SHA256SUMS files are signed with
 * (IP-305): an uncompressed ECDSA P-256 point, 04 || X || Y, as 130 hex
 * digits. tools/update-signing-key.ps1 makes a key pair; its private half
 * is the TERMICA_UPDATE_SIGNING_KEY secret of the release workflow.
 *
 * Empty: this build cannot verify releases, so `termica update` refuses
 * to install anything (unless --public-key names a key explicitly).
 */
#ifndef TERMICA_UPDATE_KEY_H
#define TERMICA_UPDATE_KEY_H

#define TERMICA_UPDATE_PUBLIC_KEY ""

#endif /* TERMICA_UPDATE_KEY_H */
