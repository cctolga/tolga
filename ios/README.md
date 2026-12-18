# Tolga Player for iPhone and iPad

A first version: plays videos from the Files app (or "Open in Tolga" from other apps)
with the desktop app's playback core (libmpv + FFmpeg, LGPL builds), with touch controls.

```bash
brew install meson ninja nasm pkg-config cmake   # once
scripts/build-ios-deps.sh                         # once, 20-40 minutes: libraries for iPhone/iPad and the simulator
cmake -S ios -B build-ios -G Xcode -DTOLGA_TEAM=<Team ID>
open build-ios/TolgaIOS.xcodeproj
```

In Xcode pick the `tolga_ios` scheme and your iPhone (or a simulator), then Run (⌘R).
The Team ID is on developer.apple.com > Account > Membership.

Touch: tap shows or hides the controls, a double tap on the left or right side skips 10 s,
the bar seeks (tap or drag). Logs (`[ios] ...`) show in Xcode's console.

Each library is a separate framework inside the app, so the LGPL parts stay replaceable;
`deps/ios-arm64/licenses/` holds their license texts.

While a paired computer plays (and nothing plays on the phone), its film shows on the lock
screen and in the Dynamic Island with play/pause and ±10 s (iOS 17): a Live Activity, made by
the widget extension in `LiveActivity/` (target `tolga_live`, bundle ID `app.tolga.player.live`,
signed with the same team). Logs: `[live] ...`.
