// Discord rich presence over Discord's local IPC pipe (public #4162): what Discord friends see while this player is in an
// HSMMod lobby. The same facts as the Steam status line (hsm_presence.h): the mode, the map once the fight is on, how full
// the lobby is. Never a lobby id, a join secret, a lobby name or a player's name. Game-independent; net/discord_presence.cpp
// owns the pipe and the thread.
//
// The pipe protocol (\\.\pipe\discord-ipc-N, N = 0..9): frames of a little-endian uint32 opcode, a little-endian uint32
// length and that many bytes of JSON. Opcodes: 0 handshake, 1 frame (commands and replies), 2 close, 3 ping, 4 pong.
#pragma once
#include "hsm_presence.h"
#include "hsm_report.h"   // JsonEscape, ValidUtf8
#include <cstdint>
#include <string>

namespace hsm {

enum class DiscordOp : uint32_t { Handshake = 0, Frame = 1, Close = 2, Ping = 3, Pong = 4 };
constexpr uint32_t kDiscordMaxFrame = 64 * 1024;   // a reply longer than this is not Discord: drop the connection
constexpr size_t kDiscordFieldMax = 120;           // Discord cuts details and state at 128 characters

// A Discord application id is a snowflake: 17 to 20 digits. Anything else turns the feature off.
inline bool DiscordAppIdValid(const std::string& id) {
    if (id.size() < 17 || id.size() > 20) return false;
    for (char c : id) if (c < '0' || c > '9') return false;
    return true;
}

inline std::string DiscordFrame(DiscordOp op, const std::string& json) {
    std::string out(8, '\0');
    const uint32_t v[2] = {uint32_t(op), uint32_t(json.size())};
    for (int k = 0; k < 2; ++k) for (int b = 0; b < 4; ++b) out[size_t(k * 4 + b)] = char((v[k] >> (8 * b)) & 0xFF);
    return out + json;
}

// One whole frame from the front of `buf`: true and `used` set when it is all there; false while more bytes are due.
// `bad` is set when the header cannot be Discord's (an unknown opcode or an oversized length).
inline bool DiscordParseFrame(const std::string& buf, DiscordOp& op, std::string& json, size_t& used, bool& bad) {
    bad = false; used = 0;
    if (buf.size() < 8) return false;
    uint32_t v[2] = {0, 0};
    for (int k = 0; k < 2; ++k) for (int b = 0; b < 4; ++b) v[k] |= uint32_t(uint8_t(buf[size_t(k * 4 + b)])) << (8 * b);
    if (v[0] > uint32_t(DiscordOp::Pong) || v[1] > kDiscordMaxFrame) { bad = true; return false; }
    if (buf.size() - 8 < v[1]) return false;
    op = DiscordOp(v[0]); json = buf.substr(8, v[1]); used = 8 + size_t(v[1]);
    return true;
}

inline std::string DiscordHandshake(const std::string& appId) {
    return "{\"v\":1,\"client_id\":\"" + JsonEscape(appId) + "\"}";
}

// What the Discord card shows: "details" (the first line) and "state" (the second), the party count and when the lobby
// was joined (the elapsed timer). Empty details means no activity: the card is cleared.
struct DiscordActivity {
    std::string details, state;
    int players = 0, maxPlayers = 0;
    int64_t startUnix = 0;   // seconds; 0 leaves the timer off
    bool operator==(const DiscordActivity&) const = default;
};

inline std::string DiscordCut(std::string s) {
    s = ValidUtf8(s);
    if (s.size() <= kDiscordFieldMax) return s;
    size_t n = kDiscordFieldMax;
    while (n > 0 && (uint8_t(s[n]) & 0xC0) == 0x80) --n;   // never cut inside a UTF-8 sequence
    return s.substr(0, n);
}

inline DiscordActivity DiscordActivityFor(const PresenceState& p, int64_t joinedUnix) {
    DiscordActivity a;
    if (!p.inLobby) return a;
    const std::string mode = p.mode.empty() ? std::string("Half Sword") : p.mode;
    a.details = DiscordCut(p.fighting && !p.map.empty() ? mode + " on " + p.map : mode);
    a.state = p.fighting ? "In a fight" : p.host ? "Hosting a lobby" : "In a lobby";
    if (p.players > 0 && p.maxPlayers >= p.players) { a.players = p.players; a.maxPlayers = p.maxPlayers; }
    a.startUnix = joinedUnix > 0 ? joinedUnix : 0;
    return a;
}

// SET_ACTIVITY for this process; an empty activity sends null, which clears the card.
inline std::string DiscordSetActivity(uint32_t pid, uint32_t nonce, const DiscordActivity& a) {
    std::string act = "null";
    if (!a.details.empty()) {
        act = "{\"details\":\"" + JsonEscape(a.details) + "\",\"state\":\"" + JsonEscape(a.state) + "\"";
        if (a.startUnix > 0) act += ",\"timestamps\":{\"start\":" + std::to_string(a.startUnix) + "}";
        if (a.players > 0) act += ",\"party\":{\"size\":[" + std::to_string(a.players) + "," + std::to_string(a.maxPlayers) + "]}";
        act += "}";
    }
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(pid) + ",\"activity\":" + act + "},\"nonce\":\"" +
           std::to_string(nonce) + "\"}";
}

}  // namespace hsm
