// Discord rich presence (public #4162): the lobby's mode, map and player count on this player's Discord card, through the
// Discord desktop app's local pipe. One worker thread owns the pipe: it connects when Discord runs (retrying quietly every
// 15 s while it does not), answers Discord's pings and sends the latest activity when it changes. The game thread only
// hands over the newest activity (Set), so a slow or missing Discord never stalls a frame.
//
// [mod] discord_presence=1 (default) turns it on, but it needs the HSMMod application's Discord id (discord_app_id=, a
// 17-20 digit number); while that is blank the feature is off and says so once in the log.
#pragma once
#include "session/hsm_discord.h"
#include <string>

namespace hsm::discord {
// Starts the worker once (a no-op when off, when the id is not a Discord id, or already started).
void Start(bool enabled, const std::string& appId);
// Game thread: the activity to show now; an empty one clears the card. Cheap: the worker sends only a change.
void Set(const DiscordActivity& a);
}  // namespace hsm::discord
