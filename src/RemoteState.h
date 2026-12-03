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

void updatePhoneRemote(RemoteServer& remote, Overlay& overlay, MpvPlayer& player,
                       const std::vector<AirPlayTarget>& airplayDevices, const CastStatus& castStatus,
                       bool castActive, const std::string& castTarget, const std::string& castBlocked,
                       bool hasAirPlay, const std::string& remoteProblem);
