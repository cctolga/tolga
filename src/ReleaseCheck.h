#pragma once
// Checks a download of a release against the release's signed list of sums.
//
// Each release carries SHA512SUMS (one "<sha-512 in hex>  <file name>" line a download) and
// SHA512SUMS.sig, the Ed25519 signature of that file made with the release signing key
// (scripts/sign-release.sh, in the release workflows). The app has only the public key
// (resources/release-signing.pub), so a file changed on the way, or put in the release by
// someone without the key, is refused. Monocypher does the Ed25519 and the SHA-512.

#include <string>

namespace releasecheck {

// Whether `sig` (the 64 bytes of SHA512SUMS.sig) is the signature of `sums` by the key
// `publicKeyB64` (32 bytes in base64). `error` says why not.
bool verifySums(const std::string& sums, const std::string& sig, const std::string& publicKeyB64,
                std::string& error);

// The sum the list gives for a file name (lower-case hex; "" when it has none).
std::string sumFor(const std::string& sums, const std::string& name);

// The SHA-512 of a file, in lower-case hex ("" when it can't be read).
std::string sha512File(const std::string& path);

// All of it: the list's signature, then the file's sum against the list's line for `name`.
bool checkFile(const std::string& path, const std::string& name, const std::string& sums,
               const std::string& sig, const std::string& publicKeyB64, std::string& error);

}  // namespace releasecheck
