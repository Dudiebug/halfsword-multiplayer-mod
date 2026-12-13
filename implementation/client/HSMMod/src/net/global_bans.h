// The server's global ban list: once per game start, one HTTPS GET of <report_url>/v1/bans on a worker thread (a
// User-Agent of "HSMMod/<version>" and nothing else about the player). The answer, a list of ban hashes
// (session/hsm_global_bans.h), is kept in HSMMod.globalbans beside the game exe, so a start without an answer still
// uses the last list. Banned() is the built-in list plus that one, so the owner can ban an account without a release.
#pragma once
#include <cstdint>
#include <string>

namespace hsm::bans {
// Loads the cached list and starts the fetch (a no-op when already started). Returns at once.
void Start(const std::string& reportUrl);
// The account is on the built-in list or the server's (the fetched one, else the cached one). Any thread.
bool Banned(uint64_t steamId);
}  // namespace hsm::bans
