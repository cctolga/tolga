#pragma once
// The phone remote's state publisher, moved out of main's loop: once a frame it tells the
// overlay the QR address (or why there isn't one), and a few times a second it builds the JSON
// the phone's page reads (what plays, the tracks, the playlist, the AirPlay list, the words in
// the player's language). No state of its own but a little caching inside.

#include "tolga/AirPlayApi.h"  // AirPlayTarget, CastStatus

#include <string>
#include <vector>

class RemoteServer;
class Overlay;
class MpvPlayer;
class RecentFiles;
class ResumePositions;
class DurationCache;
struct PlayerState;

// How the film plays here (its sound, subtitles, delays: PlayStyle.h), for a phone taking it
// over; a subtitle file loaded here is offered to it by the remote's server
std::string styleForPhones(RemoteServer& remote, Overlay& overlay, const PlayerState& ps);

// A phone looked for subtitles on OpenSubtitles through this computer (its Subtitles page,
// "Search Online..."): how it goes, in the computer's language (busy: still looking or
// downloading). In the state for 20 s after the last change.
void setPhoneSubtitleNote(const std::string& text, bool busy);
// What OpenSubtitles found when a phone asked ("subsearch"), for its list (a JSON array of
// {id, lang, name, dl, match, done}); "" clears it (another video, a new search)
void setPhoneSubtitleResults(const std::string& json);

void updatePhoneRemote(RemoteServer& remote, Overlay& overlay, MpvPlayer& player,
                       const std::vector<AirPlayTarget>& airplayDevices, const CastStatus& castStatus,
                       bool castActive, const std::string& castTarget, const std::string& castBlocked,
                       bool hasAirPlay, const std::string& remoteProblem);

// What Tolga Player on a phone or tablet may play from here (docs/ecosystem.md), every couple of
// seconds while the remote runs: the recent files and the playlist (local files only), where each
// was left, and what plays now; the server serves exactly these files, by key.
void publishLibrary(RemoteServer& remote, MpvPlayer& player, RecentFiles& recent, ResumePositions& positions,
                    DurationCache& durations, bool castActive, const CastStatus& castStatus);
