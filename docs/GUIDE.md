# Tolga Player: user guide

How each part of Tolga Player works on the computer. For casting problems (the TV isn't found,
the movie stutters, what your network needs) see [Help](https://cctolga.github.io/tolga/help.html);
for an overview, the [README](../README.md).

## Casting to a TV

The cast button in the control bar lists the TVs on the local network: **AirPlay** (Apple TV,
TVs with AirPlay built in such as recent LG TVs) and **Google Cast** (Chromecast, Google TV and
Android TV boxes, TVs with Google Cast built in). Devices that can't play video (HomePod) are
greyed out. Casting is free to try for 14 days; "Enter License..." in the cast menu takes a key.
In builds without the casting module the menu only offers this computer and a link to the
official app.

Pick a TV and the current video continues there from the same position:

- The first time, an Apple TV (or an AirPlay TV) shows a 4-digit code; type it into the
  "Pair with ..." dialog. The pairing is saved (readable only by you) in
  `~/Library/Application Support/Tolga/` (macOS), `~/.local/share/Tolga/` (Linux) or
  `%APPDATA%\Tolga\` (Windows). Google Cast needs no code.
- While casting, the control bar is a remote: play/pause (button or Space), the seek bar,
  the ±10 s buttons and the arrow keys work on the TV. Volume stays with the TV remote.
- Choose **This Computer** in the cast menu to continue locally from where the TV was.
- Any video in H.264 or HEVC can be cast, whatever the container (MP4, MOV, MKV, TS,
  AVI...), and goes as it is. Other video (AV1, VP9, MPEG-2, VC-1, DivX, 10-bit H.264...)
  is converted to H.264 while the TV plays, at up to 1080p, with the computer's hardware
  encoder (VideoToolbox, Media Foundation, VA-API).
- Sound: over AirPlay, sound the TV can't play (DTS, TrueHD, FLAC, Opus...) is converted and
  surround stays surround (Dolby Digital Plus). Over Google Cast every soundtrack arrives in
  stereo, since not every Cast device plays Dolby or DTS.
- Audio tracks and subtitles can be switched in Tolga or with the TV's remote (the Siri
  Remote on an Apple TV), and the two stay in step. The subtitle delay reaches the TV too.

On macOS the first start may ask for **Local Network** access (for Terminal, if you start it
from there). Allow it, otherwise no TVs are found. On Windows the firewall may ask whether
Tolga Player may use private networks: allow it, the TV fetches the video from Tolga Player.

## The phone remote and the iPhone app

Settings > General > **Phone Remote** shows a QR code. Scanned with the Tolga Player app on an
iPhone or iPad, it pairs the two once; from then on they find each other on the home network.
The app then shows the computer under Network > Computers: what plays there with a remote
(touch pad, tracks, subtitle style, sleep timer), "Continue on This iPhone", and the computer's
recent files and playlist. Scanned with any other phone, the code opens the same remote as a
web page. How the two talk to each other: [ecosystem.md](ecosystem.md).

## Network

**Network...** (Cmd/Ctrl+K, or the button on the start screen) lists the DLNA/UPnP media
servers on the local network (SSDP discovery, ContentDirectory browsing). Open a server,
browse its folders and play; the rest of the folder goes into the playlist, and the files
can be cast to a TV like local ones.

The same window takes an SMB address (`smb://nas/Movies`). The system connects it and asks
for the password itself: Finder on macOS, the file manager (GVfs) on Linux, Explorer on
Windows. Tolga then opens the share's folder in the file dialog.

A media server that doesn't show up usually has its DLNA option off: turn it on in the server's
settings (in Jellyfin, install the DLNA plugin). The computer and the server must be on the same
network; some routers keep Wi-Fi and wired devices, or a guest network, apart.

On the **iPhone and iPad**, Network lists the same media servers, and **Add Server** opens a shared
folder: its address (`nas.local`, `192.168.1.20`) and a user name and password (or none, as a
guest). The login is kept only on the phone, never as part of an address. The app reads the
share itself (libsmb2), so a movie plays as it is read, from any point; the Files app would copy
the whole file to the phone first.

## Open URL

**Open URL...** (Cmd/Ctrl+U) plays a direct link (MP4, MKV...) or a live stream (`.m3u8`).
For pages such as YouTube it runs `yt-dlp` when it is installed (Homebrew, winget, or the
binary on Linux; the dialog shows the right command) and plays up to 1080p H.264 with AAC
sound, so the video can also go to a TV. libmpv is built without Lua, so its own ytdl hook
is not used.

## Audio output

The Audio panel lists the output devices (speakers, headphones, HDMI, a receiver); the choice
is kept. On Windows and Linux **Passthrough** sends Dolby Digital, Dolby Digital Plus and DTS
untouched to a receiver. macOS has no passthrough (Core Audio only allows AC-3 and locks the
device); multichannel PCM is sent instead. **Night mode** compresses loud scenes and keeps
voices at the same level.

## Window

Drag anywhere on the video to move the window (a plain click or double-click still works
as before). On macOS the title bar is transparent over the video and fades out together
with the controls.

## Seek bar preview

Hovering over the seek bar shows a small picture of that moment. When a local file opens,
ffmpeg reads only its keyframes in the background and keeps one small frame every few
seconds (at most 240 per file); previews appear as they become ready. For files on the
network (media servers, shared folders, links) the previews start about 12 seconds after
opening, so they don't compete with playback.

## Playlist

The list button at the left of the control bar, next to the volume (or P), opens the playlist.
Videos dropped on the window, picked with "+", opened together (Cmd+O lets you select several)
or given on the command line (`tolga a.mp4 b.mp4`) go into it. Double-click plays a video, drag
rows to reorder, "-" removes the selected one, the bin clears the list (the playing video stays).
Each row shows the length and a blue bar for how far it was watched. Footer: repeat
(off / playlist / this video), shuffle, sort by name, total length. The second tab lists
the video's chapters. While casting, the next video goes to the TV too.

## Video, audio and subtitle panel

The settings button (gear, right of the control bar) opens the side panel with the Video,
Audio and Subtitles tabs (S and A open those tabs directly). It also has:

- **Delay** for audio and for subtitles: drag the slider (-5..+5 s, double-click = 0) or
  type an exact value. Handy when a downloaded subtitle is a little early or late.
- **Equalizer**: 10 bands from 32 Hz to 16 kHz (±12 dB) with presets (Bass Booster,
  Vocal Booster, Rock, ...). Double-click a band to reset it, Reset sets all to 0.

While casting, the subtitle delay also reaches the TV (the subtitles are rewritten and the
video continues from the same place after a short pause). Audio delay and the equalizer only
work on this computer, so they are greyed out while casting, together with anything else the
TV can't do (video track, volume, and track lists when the file was sent without HLS).

The **Video** tab has aspect ratio override, crop (centred, to 4:3 / 16:9 / 16:10 / 21:9 /
5:4), rotation, playback speed (0.25x-16x, double-click = 1x), hardware decoding on/off and
brightness / contrast / saturation / gamma / hue (double-click or the round button resets).
Aspect, crop, rotation, speed and picture settings start fresh with every new file.
These only apply on this computer and are greyed out while casting.

## Online subtitles

**Search Online...** in the subtitles panel (S) searches OpenSubtitles.com for the current
file: by its OpenSubtitles hash (results marked "Exact match" were made for exactly this
file) and by a title guessed from the file name, in the languages you set (default `tr,en`).
Pick a result and press DOWNLOAD; the subtitle is added and shown right away (and goes to
the TV too while casting).

Official builds have their own API key built in, so nobody is asked for one; builds without
it ask for the user's own free API key (opensubtitles.com > Consumers) under Account.
Logging in there with an opensubtitles.com user name and password is optional and raises
the daily download limit. The settings are stored in `opensubtitles.json` in the app data
folder, readable only by your user; downloaded subtitles go to its `Subtitles/` folder.
