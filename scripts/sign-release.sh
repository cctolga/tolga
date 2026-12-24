#!/bin/sh
# Signs a release's downloads: SHA512SUMS (one line a download) and SHA512SUMS.sig (its Ed25519
# signature), both attached to the release. The app installs an update only when the release's
# signed sums have it (src/ReleaseCheck.h; docs/release-signing.md).
#
#   RELEASE_SIGNING_KEY="$(cat release-signing.pem)" scripts/sign-release.sh v0.1.37
#
# Needs gh (signed in, or GH_TOKEN) and openssl 3. Without the key it says so and does nothing,
# so the release still goes out (its updates then only open the page).
set -eu
TAG=${1:?usage: sign-release.sh <tag>}
FILES="Tolga-Player-Mac.dmg Tolga-Player-Mac-AppleSilicon.dmg Tolga-Player-Mac-Intel.dmg Tolga-Player-Win.exe Tolga-Player-Win.zip Tolga-Player-Linux.AppImage Tolga-Player-Linux.AppImage.zsync"

if [ -z "${RELEASE_SIGNING_KEY:-}" ]; then
  echo "::warning::RELEASE_SIGNING_KEY isn't set: $TAG is not signed, so its updates only open the page"
  exit 0
fi

# (the work happens in a temporary folder, so gh is told the repository here)
GH_REPO=${GH_REPO:-$(gh repo view --json nameWithOwner -q .nameWithOwner)}
export GH_REPO

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
umask 077
printf '%s\n' "$RELEASE_SIGNING_KEY" > "$work/key.pem"

cd "$work"
mkdir files
for f in $FILES; do
  gh release download "$TAG" --pattern "$f" --dir files --clobber
done
(cd files && sha512sum $FILES) > SHA512SUMS
openssl pkeyutl -sign -inkey key.pem -rawin -in SHA512SUMS -out SHA512SUMS.sig
rm -f key.pem

# the signature checked against the key's own public half before anything is uploaded
openssl pkey -in /dev/stdin -pubout -out pub.pem <<KEY
$RELEASE_SIGNING_KEY
KEY
openssl pkeyutl -verify -pubin -inkey pub.pem -rawin -in SHA512SUMS -sigfile SHA512SUMS.sig
echo "public key (resources/release-signing.pub should be the same):"
openssl pkey -pubin -in pub.pem -outform DER | tail -c 32 | base64

cat SHA512SUMS
gh release upload "$TAG" SHA512SUMS SHA512SUMS.sig --clobber
echo "signed $TAG"
