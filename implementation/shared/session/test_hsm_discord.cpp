#include "session/hsm_discord.h"
#include <cstdio>
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

static void TestAppId() {
    CHECK(DiscordAppIdValid("12345678901234567"));
    CHECK(DiscordAppIdValid("12345678901234567890"));
    CHECK(!DiscordAppIdValid(""));                                  // the default: off
    CHECK(!DiscordAppIdValid("1234567890123456"));                  // too short
    CHECK(!DiscordAppIdValid("123456789012345678901"));             // too long
    CHECK(!DiscordAppIdValid("1234567890123456a"));
    CHECK(!DiscordAppIdValid("12345678901234567\""));               // nothing that could break the handshake's JSON
}

static void TestFrames() {
    const std::string f = DiscordFrame(DiscordOp::Frame, "{}");
    CHECK(f.size() == 10 && f[0] == 1 && f[1] == 0 && f[4] == 2 && f[5] == 0 && f.substr(8) == "{}");
    DiscordOp op{}; std::string json; size_t used = 0; bool bad = false;
    CHECK(DiscordParseFrame(f, op, json, used, bad) && op == DiscordOp::Frame && json == "{}" && used == 10 && !bad);
    for (size_t n = 0; n < f.size(); ++n) {                             // a frame split across reads waits for the rest
        CHECK(!DiscordParseFrame(f.substr(0, n), op, json, used, bad) && !bad);
    }
    const std::string two = DiscordFrame(DiscordOp::Ping, "{\"a\":1}") + DiscordFrame(DiscordOp::Close, "{}");
    CHECK(DiscordParseFrame(two, op, json, used, bad) && op == DiscordOp::Ping && json == "{\"a\":1}");
    CHECK(DiscordParseFrame(two.substr(used), op, json, used, bad) && op == DiscordOp::Close);
    std::string big = DiscordFrame(DiscordOp::Frame, "");
    big[4] = char(0xFF); big[5] = char(0xFF); big[6] = char(0xFF);   // a 16 MB length is not Discord
    CHECK(!DiscordParseFrame(big, op, json, used, bad) && bad);
    std::string unknown = DiscordFrame(DiscordOp::Frame, "{}");
    unknown[0] = 9;
    CHECK(!DiscordParseFrame(unknown, op, json, used, bad) && bad);
    const std::string long_ = DiscordFrame(DiscordOp::Frame, std::string(300, 'x'));
    CHECK(long_[4] == char(300 & 0xFF) && long_[5] == char(300 >> 8));   // little-endian length
}

static void TestActivity() {
    PresenceState p;
    CHECK(DiscordActivityFor(p, 100).details.empty());                // no lobby: nothing on the card
    CHECK(DiscordSetActivity(7, 1, DiscordActivityFor(p, 100)) ==
          "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":7,\"activity\":null},\"nonce\":\"1\"}");   // null clears it
    p.inLobby = true; p.host = true; p.mode = "Teams"; p.players = 3; p.maxPlayers = 8;
    DiscordActivity a = DiscordActivityFor(p, 1700000000);
    CHECK(a.details == "Teams" && a.state == "Hosting a lobby" && a.players == 3 && a.maxPlayers == 8 && a.startUnix == 1700000000);
    CHECK(DiscordSetActivity(42, 9, a) ==
          "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":42,\"activity\":{\"details\":\"Teams\",\"state\":\"Hosting a lobby\","
          "\"timestamps\":{\"start\":1700000000},\"party\":{\"size\":[3,8]}}},\"nonce\":\"9\"}");
    p.host = false;
    CHECK(DiscordActivityFor(p, 0).state == "In a lobby" && DiscordActivityFor(p, 0).startUnix == 0);
    p.fighting = true; p.map = "Alley";
    a = DiscordActivityFor(p, 0);
    CHECK(a.details == "Teams on Alley" && a.state == "In a fight");
    CHECK(DiscordSetActivity(1, 1, a).find("timestamps") == std::string::npos);   // no start: no timer
    p.map.clear();
    CHECK(DiscordActivityFor(p, 0).details == "Teams");                  // off a known map: the mode alone
    p.mode.clear();
    CHECK(DiscordActivityFor(p, 0).details == "Half Sword");
    p.maxPlayers = 1;                                                    // a count that does not add up is left off
    CHECK(DiscordActivityFor(p, 0).players == 0 && DiscordSetActivity(1, 1, DiscordActivityFor(p, 0)).find("party") == std::string::npos);
    p.mode = "Say \"hi\"\\";
    CHECK(DiscordSetActivity(1, 1, DiscordActivityFor(p, 0)).find("Say \\\"hi\\\"\\\\") != std::string::npos);   // escaped
    p.mode = std::string(200, 'a');
    CHECK(DiscordActivityFor(p, 0).details.size() == kDiscordFieldMax);
    p.mode = std::string(119, 'a') + "\xC3\xA9\xC3\xA9";               // é straddling the cut: cut before it
    const std::string cut = DiscordActivityFor(p, 0).details;
    CHECK(cut.size() == 119 && cut == std::string(119, 'a'));
    CHECK(DiscordHandshake("12345678901234567") == "{\"v\":1,\"client_id\":\"12345678901234567\"}");
    CHECK(DiscordActivityFor(p, 5) == DiscordActivityFor(p, 5) && !(DiscordActivityFor(p, 5) == DiscordActivityFor(p, 6)));
}

int main() {
    TestAppId();
    TestFrames();
    TestActivity();
    if (!g_fail) std::printf("test_hsm_discord: all passed\n");
    return g_fail ? 1 : 0;
}
