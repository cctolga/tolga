# Tolga Player on a computer and on an iPhone / iPad

What the two do together when both are installed. The computer's **Phone Remote** server
(`src/RemoteServer`) is the meeting point: the iPhone/iPad app talks to it, the same way the
remote's web page does.

## What works (v1, December 2026)

- **Pairing, once.** Settings > General > Phone Remote on the computer shows its QR code. The
  phone's Camera opens the remote's page; on an iPhone or iPad the page has an
  "Open in the Tolga Player app" link (`tolgaplayer://link?u=http://<ip>:<port>/<secret>/`).
  The app asks `GET <secret>/info` who the computer is and keeps it (`link-computers.json`).
- **Finding it again.** While Phone Remote is on, the computer announces itself on the home
  network as `_tolga._tcp` (Bonjour / mDNS) with its ID in the TXT record (`src/LinkHost`): macOS
  through the system's Bonjour, Linux and Windows with a small responder on `third_party/mdns`.
  The app browses for it (`src/LinkClient`, dns_sd) and follows a new address by the ID.
- **Network > Computers** in the app: each paired computer, and its page with
  - what plays there and a small remote (back / on 10 s, play / pause, volume, audio and
    subtitle tracks), also while it plays on a TV;
  - "Continue on This iPhone": the computer pauses, the phone streams the film from there;
  - its recent files and its playlist, with where each was left there; a tap plays one on
    the phone (streamed) or on the computer ("Play On").
- **Where it was left goes back.** A computer's film played on the phone tells the computer
  where it is (every 15 s, when it changes, when the app goes to the background), so the
  computer continues from there. In the TV list (the AirPlay button) the computer shows too:
  the film goes back there and goes on from where the phone was.

## The protocol (api 1)

All under `http://<ip>:<port>/<secret>/` (the remote's 24-hex-digit secret; anything else: 403).

| Request | What |
|---|---|
| `GET info` | `{"api":1,"id","name","app","version","os"}` |
| `GET state` | the remote's state (what plays, tracks, volume...) |
| `GET library` | `{"recent":[...], "playlist":[...], "now":{...}\|null}`; each file `{"k","n","pos","dur"}` (a recent one also `"w"`: when it was opened, unix seconds) |
| `GET poster/<key>` | a library file's picture (JPEG, about 480 px wide): `200`; `202` while it is being made (a frame by ffmpeg, the first time: ask again in a few seconds); `410` none (a song, a film it can't read) |
| `GET subs/<key>` | `{"subs":[{"k","n"}]}`: the subtitle files beside a library file (its name, a dot, anything: `Film.tr.srt`), each then served as `file/<k>/<n>` (a phone downloading the film takes them too) |
| `GET recent` | `{"recent":[...]}`: the library's recent list alone (the paired devices read it every 5 s) |
| `GET/HEAD file/<k>[/<name>]` | the file, with byte ranges (seeking) |
| `POST cmd` | `c=<command>&v=<value>[&p=<pos>&d=<dur>&o=<style>]`; besides the remote's: `open` (play a library file there, from `p`), `resume` (where it was left). `o` (with `open`, `playurl`, `playkey`): how it played on the sender, `{"a","al","at","s","sl","st","su","so","sd","ad"}` (src/PlayStyle.h): its sound track, its subtitles (in the file, a subtitle file's address `su`, or off `so`), the subtitle and sound delays; `GET state` has the same as `style` |

Only the files the computer lists in `library` (its recent files, its playlist, the one playing)
can be read, by key (a hash of the path); nothing else on the computer. Each connection has a
thread of its own, so a film being streamed doesn't hold up the remote.

## One recent list

Paired devices are one user's, so each home screen lists its own recent files and those of the
paired devices that answer now, newest first (`w`); a file on both (the same name) once, the one
opened last. Each device keeps its own list: unpaired or off, its files drop out by themselves.
A device's file plays streamed from it, from where it was left; the commands `forget` (`v`: its
key) and `clearrecent` take it off the owner's own list. A phone answers only while Tolga is open
on it (iOS), so its files are on the computer's list only then.

## Next (not done)

1. **The phone's own files on the computer.** "Play on the computer" for a file on the phone:
   the app would serve it the same way (a small server in the app) and send `open-url`.
2. **Where it was left, both ways, for every file** both have (by file name and size), not
   only the computer's.
3. **The computer as the phone's relay to a TV.** A film the phone can't convert fast enough
   (4K HEVC to H.264) converted by the computer.
4. **One license** for both: done (see "One license" below).
5. **The desktop finding phones**, and Linux/Windows browsing for computers (mdns.h queries).

## To check on real devices

- Windows: the mDNS responder (third_party/mdns) next to Windows' own mDNS on port 5353.
- iPhone: the Local Network permission prompt, and Bonjour finding the Mac after a change of
  Wi-Fi address.

## The phone's files on the computer, and "Play On" both ways

The other way round (ios/PhoneShare.h): while a computer is paired and the app is on the
screen, the phone runs a server of its own (the same RemoteServer) and tells each computer
that is on where it is, every 15 s: `POST cmd c=phone v=http://<ip>:<port>/<secret>/`. The
computer pairs with it as the phone pairs with a computer (a LinkClient of its own, kept in
`link-phones.json`) and lists it in Network > Phones and Tablets.

The phone's `GET library` has, beside `recent` (Tolga's own files) and `now`:
- `photos`: the videos in Photos (the latest 300; `t` when it was taken). A file request reads
  the video where the system keeps it, or copies it out first (iCloud, an edited one).
- `music`: the songs in Music that can be played elsewhere (not Apple Music's protected ones,
  not ones only in iCloud; `t` the title, `a` the artist). A song is copied out as M4A once.
Photos and Music ask the user for access the first time the server starts.

Sending a film over (the phone's TV list, the computer's cast menu): it stops (phone) or pauses
(computer) where it is, and the other one opens it from there:
- `playurl` (value: the address to stream it from, `p` where, `d` its length): a file of the
  sender's, streamed from it.
- `playkey` (value: a key of the receiver's library): one of the receiver's own files that the
  sender was streaming, back home.
- `resume` goes both ways: where a streamed file was left.
The phone then shows the computer's page (its remote).

## One license

A computer with a license key (bought on the website, Paddle) unlocks casting on the iPhone /
iPad it is paired with. The computer gives its key to the paired devices (`GET <secret>/license`:
`{"key":"TOLGA1-..."}`, 404 when it has none). While casting isn't unlocked on the phone, the app
asks each paired computer that answers for it (at most every 10 minutes each), checks the key's
Ed25519 signature itself (the same check as a key typed in) and saves it: the phone stays
unlocked from then on, also away from the computer. The App Store purchase stays in the app as
well (App Review Guideline 3.1.3(b), Multiplatform Services: features bought on another platform
may be unlocked when they can also be bought in the app). Nothing in the app points to buying
elsewhere. The other way round (the App Store purchase unlocking a computer) is not done.
