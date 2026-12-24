# Signed releases

The app updates itself on Windows and Linux only with a download it can check. Each release has
two more files:

- `SHA512SUMS`: the SHA-512 of each download, one line each (`sha512sum`'s own form)
- `SHA512SUMS.sig`: the Ed25519 signature of that file, made with the release signing key

The app has the key's public half built in (`resources/release-signing.pub`). Before an update
goes in, it checks the signature of the list, then the download's sum against the list
(`src/ReleaseCheck.cpp`, with Monocypher in `third_party/monocypher`). A download that doesn't
match is deleted and the update panel says so. A build without the public key, or a release
without signed sums, only opens the release's page.

On the Mac the download is also checked by its code signature and team (the update script, in
`src/Updater.cpp`). The sums are checked there too when the release has them.

## The key, once

```sh
openssl genpkey -algorithm ed25519 -out release-signing.pem
openssl pkey -in release-signing.pem -pubout -outform DER | tail -c 32 | base64 > resources/release-signing.pub
gh secret set RELEASE_SIGNING_KEY < release-signing.pem
```

Keep `release-signing.pem` outside the repository, in a safe place (a password manager). It is
the only copy besides the GitHub secret. `*.pem` is in `.gitignore`. Commit
`resources/release-signing.pub`.

## Each release

The Linux and Windows jobs (`.github/workflows/linux.yml`, `windows.yml`) sign the release with
`scripts/sign-release.sh` just before they publish it, when all five downloads are attached.
When the Mac's download is attached last, sign and publish it by hand:

```sh
gh workflow run sign-release.yml -f tag=v0.1.37
```

## Tests

```sh
cmake -S tests -B build-tests && cmake --build build-tests && ctest --test-dir build-tests --output-on-failure
```

They run on every push too (`.github/workflows/tests.yml`).
