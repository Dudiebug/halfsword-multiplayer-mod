#include "session/hsm_presence.h"
#include <cstdio>
static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

int main() {
    PresenceState p;
    CHECK(PresenceStatus(p).empty());                                           // no lobby: no line (Steam shows plain "Half Sword")
    p.inLobby = true; p.host = true; p.mode = "Teams"; p.players = 3; p.maxPlayers = 8;
    CHECK(PresenceStatus(p) == "Hosting Teams (3/8)");
    p.host = false;
    CHECK(PresenceStatus(p) == "In a lobby: Teams (3/8)");
    p.fighting = true; p.map = "Alley";
    CHECK(PresenceStatus(p) == "Teams on Alley (3/8)");
    p.map.clear(); CHECK(PresenceStatus(p) == "Teams (3/8)");                   // a custom or unknown level: the mode alone
    p.maxPlayers = 0; CHECK(PresenceStatus(p) == "Teams (3)");                  // no limit known
    p.players = 0; p.mode.clear(); CHECK(PresenceStatus(p) == "Half Sword");
    p.mode = std::string(300, 'x'); CHECK(PresenceStatus(p).size() == kPresenceMax);
    std::printf("test_hsm_presence: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
