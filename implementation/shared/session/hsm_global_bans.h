// Steam accounts kept out of every HalfSwordMP lobby, whoever hosts it. Each is listed by a hash of its Steam ID, so the
// list doesn't print the number. Every host refuses them at the hello (session.cpp); their own copy won't host or join, and
// nobody else's joins a lobby they own. The build gate keeps older builds, which lack the list, out of the same lobbies.
// Two sources: kGlobalBans below, built into the DLL, and the server list (GET <report_url>/v1/bans, fetched once per
// game start by net/global_bans.cpp and kept in HSMMod.globalbans for a start without an answer). ParseBanList reads both
// the server's answer and that file. Game-independent, tested in test_hsm_global_bans.cpp.
#pragma once
#include "util/hsm_sha256.h"
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace hsm {

// SHA-256 of "hsm-ban:<SteamID64>", as lower-case hex.
inline std::string GlobalBanHash(uint64_t steamId) {
    const std::string text = "hsm-ban:" + std::to_string(steamId);
    return Sha256Hex(Sha256Of(reinterpret_cast<const uint8_t*>(text.data()), text.size()));
}

inline constexpr std::array<std::string_view, 1> kGlobalBans = {
    "259308e82dbaf1526d94a19668e7d7090a635995e95c276d857580f5e7676208",
};

template <class List>
inline bool GloballyBannedIn(uint64_t steamId, const List& list) {
    if (!steamId) return false;   // no Steam ID (a direct-IP player): nothing to match
    const std::string h = GlobalBanHash(steamId);
    for (std::string_view b : list) if (b == h) return true;
    return false;
}
inline bool GloballyBanned(uint64_t steamId) { return GloballyBannedIn(steamId, kGlobalBans); }

inline constexpr size_t kMaxServerBans = 100000;   // far above any real list; a bigger answer is refused whole

inline bool IsBanHash(std::string_view s) {
    if (s.size() != 64) return false;
    for (char c : s) if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return false;
    return true;
}

// The server's answer, {"v":1,"bans":["<hash>", ...]}, or the cache file (the same JSON). Every entry must be a ban
// hash (IsBanHash); anything else (a raw Steam ID, a bad string, a cut-off answer, too many entries) refuses the whole
// list, so a broken answer never replaces a good list with a part of one. An empty "bans" array is a valid, empty list.
inline bool ParseBanList(std::string_view body, std::vector<std::string>& out) {
    out.clear();
    const auto skipWs = [&](size_t i) { while (i < body.size() && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) ++i; return i; };
    size_t i = skipWs(0);
    if (i >= body.size() || body[i] != '{') return false;
    const size_t key = body.find("\"bans\"", i);
    if (key == std::string_view::npos) return false;
    i = skipWs(key + 6);
    if (i >= body.size() || body[i] != ':') return false;
    i = skipWs(i + 1);
    if (i >= body.size() || body[i] != '[') return false;
    i = skipWs(i + 1);
    if (i < body.size() && body[i] == ']') return true;
    for (;;) {
        if (i >= body.size() || body[i] != '"') { out.clear(); return false; }
        const size_t end = body.find('"', i + 1);
        if (end == std::string_view::npos || !IsBanHash(body.substr(i + 1, end - i - 1)) || out.size() >= kMaxServerBans) { out.clear(); return false; }
        out.emplace_back(body.substr(i + 1, 64));
        i = skipWs(end + 1);
        if (i < body.size() && body[i] == ',') { i = skipWs(i + 1); continue; }
        if (i < body.size() && body[i] == ']') return true;
        out.clear();
        return false;
    }
}

// The cache file's text for a list: the same shape the server sends.
inline std::string SerializeBanList(const std::vector<std::string>& list) {
    std::string s = "{\"v\":1,\"bans\":[";
    for (size_t i = 0; i < list.size(); ++i) s += (i ? ",\"" : "\"") + list[i] + "\"";
    return s + "]}\n";
}

}  // namespace hsm
