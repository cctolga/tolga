# Tolga Player

Every movie, on your TV. Tolga Player is a small, fast video player for macOS, Windows, Linux
and iPhone that sends any movie to your TV over AirPlay or Google Cast: MKV and DTS too, with
every audio language and subtitle. With Tolga Player on both your computer and your iPhone,
the phone is the computer's remote.

**Download:** Mac: [Apple Silicon](https://github.com/cctolga/tolga/releases/latest/download/Tolga-Player-Mac-AppleSilicon.dmg),
[Intel](https://github.com/cctolga/tolga/releases/latest/download/Tolga-Player-Mac-Intel.dmg) or
[both in one](https://github.com/cctolga/tolga/releases/latest/download/Tolga-Player-Mac.dmg) ·
[Windows 10/11](https://github.com/cctolga/tolga/releases/latest/download/Tolga-Player-Win.exe) ·
[Linux (AppImage)](https://github.com/cctolga/tolga/releases/latest/download/Tolga-Player-Linux.AppImage) ·
iPhone and iPad: coming soon to the App Store

[Website](https://cctolga.github.io/tolga/) · [Help](https://cctolga.github.io/tolga/help.html) ·
[User guide](docs/GUIDE.md) · [Building from source](docs/BUILDING.md)

![Tolga Player sending a film to a TV: drop it in, pick the TV, switch subtitles from the computer](docs/screenshots/demo.gif)

![Tolga Player's cast menu: TVs over AirPlay and Google Cast](docs/screenshots/airplay.png)

| | |
|---|---|
| ![Playback](docs/screenshots/player.png) | ![Audio panel: track, equalizer, night mode](docs/screenshots/audio-tracks.png) |
| Playback with subtitles | Audio tracks and equalizer |
| ![Video settings panel](docs/screenshots/video-settings.png) | ![Playlist panel](docs/screenshots/playlist.png) |
| Video settings | Playlist |

## Free player, paid casting

- **The player is free and open source** (Apache License 2.0), on the computer and on the iPhone.
- **Casting to your TV is the paid part:** free for 14 days, then $9.99 once, for AirPlay and
  Google Cast.
- **One license is all you need:** the one for the device that sends the movie to the TV.
  Casting from your computer? Buy it on the computer (one key works on all your Macs and PCs,
  with a 30-day refund). Casting from your iPhone? Buy it in the iPhone app.
- **Your iPhone as the computer's remote is free.** Cast from your computer and control it from
  your iPhone: $9.99 covers it all.
- **No account, nothing uploaded:** movies go from device to device over your own Wi-Fi.

## On your TV

**AirPlay** to an Apple TV, or a TV with AirPlay built in (recent LG TVs, for example). Over
AirPlay the Apple TV only takes MP4 and MOV, without DTS; Tolga Player puts each movie into a
form the TV understands while it plays, so it starts within a few seconds:

- MKV, 4K HEVC: the picture goes through untouched, with no loss in quality.
- DTS, DTS-HD MA, TrueHD, FLAC, Opus: converted to Dolby Digital Plus or AAC; 5.1 stays 5.1.
- Every audio language and subtitle (SRT, ASS, built-in), switched with the Siri Remote or
  from the computer; the subtitle delay reaches the TV too.
- Blu-ray (PGS) and DVD picture subtitles are read into text with one click.
- HDR is tone-mapped for SDR TVs; music goes with its cover.
- AV1, VP9, MPEG-2, VC-1 and DivX are converted to H.264 while they play, at up to 1080p,
  with the computer's hardware encoder.

**Google Cast** to a Chromecast, a Google TV or Android TV box, or a TV with Google Cast built
in, from the same menu, with no code to type. The sound arrives in stereo; a 4K HEVC movie
needs a device that plays HEVC.

While casting, the player's controls are the remote. **This Computer** in the cast menu brings
the movie back at the same second. If the TV isn't found or the movie stutters, see
[Help](https://cctolga.github.io/tolga/help.html).

## A player first

- Plays almost anything (libmpv and FFmpeg, the engines IINA uses too), 4K with hardware
  decoding, in 13 languages.
- Seek-bar previews, chapters, a playlist, and the next episode in the folder with a countdown.
- Remembers each video: where you stopped, audio and subtitle tracks, delays, equalizer,
  picture settings.
- Subtitles: OpenSubtitles search, and an automatic download when none is in your language;
  size, color, background and position.
- Audio: output device, 10-band equalizer, night mode, and Dolby/DTS passthrough to a receiver
  on Windows and Linux.
- Open URL: direct links, live streams, and YouTube and similar pages through
  [yt-dlp](https://github.com/yt-dlp/yt-dlp).
- A-B loop, frame stepping, screenshots, picture in picture; every shortcut can be changed.
- Updates itself (the Microsoft Store build is updated by the Store).

More in the [user guide](docs/GUIDE.md).

## Your NAS and media servers

- **Media servers (DLNA/UPnP)** show up by themselves under Network, on the computer and on the
  iPhone: Plex, Jellyfin, Emby, Kodi, minidlna, and the media server of a Synology, QNAP or other
  NAS. Browse their folders and play; the rest of the folder becomes the playlist. On the
  computer, the movie can go on to the TV like a local one. If yours doesn't show up, turn on its DLNA option (in
  Jellyfin, the DLNA plugin).
- **Shared folders (SMB)** from a NAS, a Windows PC or a Mac. On the computer, type the address in
  Network (Cmd/Ctrl+K), like `smb://nas/Movies`: the system connects it and asks for the password
  (Finder, the Linux file manager, Explorer). On the iPhone, Network > Add Server takes the address
  and the login, kept only on the phone; a movie plays as it is read, from any point, without
  being copied to the phone first.

## Your computer and your iPhone together

- **Pair once:** scan the code the computer shows (Settings > General > Phone Remote). From then
  on they find each other on the home network by themselves.
- **Your iPhone is the remote:** a touch pad for play/pause, ±10 s, seeking with a preview and
  volume; audio tracks, subtitles and their style; a sleep timer. While the computer plays, the
  movie is on the lock screen and in the Dynamic Island too.
- **Continue on the iPhone** at the same second, and back on the computer later from where the
  phone was. Each device's recent movies are on the others' home screens.
- Without the app, any phone's browser can be the remote: the same code opens a web page.

## Keyboard shortcuts

The defaults; all of them can be changed in Settings > General > Keyboard Shortcuts. Cmd is Ctrl
on Windows and Linux.

| Key / action        | Function                 |
|---------------------|--------------------------|
| Space               | Play / pause             |
| Left / Right        | Seek -5 s / +5 s         |
| Up / Down           | Volume +5 / -5           |
| M                   | Mute                     |
| F, double-click     | Toggle fullscreen        |
| Esc                 | Close a dialog or panel, leave picture in picture or fullscreen |
| Cmd+O               | Open file                |
| Cmd+U               | Open URL                 |
| Cmd+K               | Network (media servers, shared folders) |
| Cmd+Shift+S         | Take screenshot          |
| Cmd+Shift+P         | Picture in picture       |
| Cmd+Q               | Quit                     |
| Drag & drop         | Open file (.srt etc. is added as subtitle) |
| V                   | Show / hide subtitles    |
| J                   | Next subtitle track      |
| S                   | Subtitles panel          |
| A                   | Audio panel              |
| P                   | Playlist                 |
| N                   | Next video in the playlist |
| L                   | A-B loop: set start, set end, off |
| . / ,               | One frame forward / back (pauses) |

## License

The player is open source under the Apache License 2.0 (`LICENSE`, `NOTICE`): anyone may build,
use, change and share it, also in their own products. Its libraries (libmpv, FFmpeg and others)
are LGPL builds; their licenses come with every release.

Casting (AirPlay and Google Cast) is a separate, **closed-source** module, which the player only
talks to through `include/tolga/AirPlayApi.h`. A build from source downloads the prebuilt module
and checks it; it works for 14 days, then needs a license. Building without it is one switch
(`-DTOLGA_AIRPLAY_PREBUILT=OFF`). The licenses sold for casting pay for the work on both.
Details in [Building from source](docs/BUILDING.md).
