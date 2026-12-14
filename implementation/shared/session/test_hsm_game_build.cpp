// Unit tests for hsm_game_build.h. Run via implementation/shared/run_tests.sh test_hsm_game_build.
#include "session/hsm_game_build.h"
#include <cstdio>
#include <string>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace hsm;

// The lines tools/game_watch.py bumps with kVerifiedSteamBuild0615 and kVerifiedSteamBuild07; every other case is
// relative to kBuild, the one of this game line (hsm_game_line.h).
static constexpr int kBuild0615 = 24185754;
static constexpr int kBuild07 = 26820056;
static constexpr int kBuild = kGameLine == GameLine::V0615 ? kBuild0615 : kBuild07;
static const std::string kB = std::to_string(kBuild);
// A build before this line's.
static constexpr int kOlder = kGameLine == GameLine::V0615 ? 23000000 : 26568321;

// 26568321, 26615445 and 26641406 have the same exe as later pak-only builds, so only the Steam build id tells them apart.
static void TestCheck() {
    CHECK(kVerifiedSteamBuild == kBuild);
    CHECK(kVerifiedSteamBuild0615 == kBuild0615);
    CHECK(kVerifiedSteamBuild07 == kBuild07);
    CHECK(CheckSteamBuild(kBuild) == SteamBuildCheck::Verified);
    CHECK(CheckSteamBuild(kOlder) == SteamBuildCheck::Older);
    if constexpr (kGameLine == GameLine::V0615) {
        CHECK(CheckSteamBuild(26568321) == SteamBuildCheck::Newer);
        CHECK(CheckSteamBuild(kBuild07) == SteamBuildCheck::Newer);
    } else {
        CHECK(CheckSteamBuild(26615445) == SteamBuildCheck::Older);
        CHECK(CheckSteamBuild(26641406) == SteamBuildCheck::Older);
        CHECK(CheckSteamBuild(kBuild0615) == SteamBuildCheck::Older);
    }
    CHECK(CheckSteamBuild(kBuild - 1) == SteamBuildCheck::Older);
    CHECK(CheckSteamBuild(kBuild + 1) == SteamBuildCheck::Newer);
    CHECK(CheckSteamBuild(0) == SteamBuildCheck::Unknown);
    CHECK(CheckSteamBuild(-1) == SteamBuildCheck::Unknown);
}

// Only an older build has a line (update the game). A newer one has none: the game check says what it changed.
static void TestNotice() {
    CHECK(SteamBuildNotice(kBuild).empty());
    CHECK(SteamBuildNotice(0).empty());
    CHECK(SteamBuildNotice(-3).empty());
    CHECK(SteamBuildNotice(kOlder) == "Half Sword is not up to date (Steam build " + std::to_string(kOlder) +
                                       "). Update it in Steam: this HSMMod was checked on build " + kB + ".");
    CHECK(SteamBuildNotice(kBuild - 1) ==
          "Half Sword is not up to date (Steam build " + std::to_string(kBuild - 1) + "). Update it in Steam: this HSMMod was "
          "checked on build " + kB + ".");
    CHECK(SteamBuildNotice(kBuild + 1).empty());
    CHECK(SteamBuildNotice(999999999).empty());
}

// Peer-written: digits only, at most 9 of them.
static void TestParse() {
    CHECK(ParseSteamBuild("26737211") == 26737211);
    CHECK(ParseSteamBuild("1") == 1);
    CHECK(ParseSteamBuild("999999999") == 999999999);
    CHECK(ParseSteamBuild("") == 0);
    CHECK(ParseSteamBuild("1234567890") == 0);
    CHECK(ParseSteamBuild("26737211 ") == 0);
    CHECK(ParseSteamBuild("-5") == 0);
    CHECK(ParseSteamBuild("2661544x") == 0);
}

// Joinable on one build or when either side cannot say; otherwise the reason names who has to update.
static void TestLobbyReason() {
    CHECK(LobbySteamBuildReason(kBuild, kBuild).empty());
    CHECK(LobbySteamBuildReason(0, 26568321).empty());
    CHECK(LobbySteamBuildReason(kBuild, 0).empty());
    CHECK(LobbySteamBuildReason(26568321, 26820056) == "update Half Sword in Steam (the host is on build 26820056)");
    CHECK(LobbySteamBuildReason(26820056, 26568321) == "the host's Half Sword is not up to date (build 26568321)");
}

// A 0.6.1.5 lobby and a 0.7 lobby never join each other, in either direction.
static void TestLobbyAcrossGames() {
    CHECK(!LobbySteamBuildReason(kBuild0615, kBuild07).empty());
    CHECK(!LobbySteamBuildReason(kBuild07, kBuild0615).empty());
    CHECK(LobbySteamBuildReason(kBuild0615, kBuild0615).empty());
    CHECK(LobbySteamBuildReason(kBuild07, kBuild07).empty());
}

// The engine refuses the other line's exe before its address scan, which would pass on it.
static void TestOtherLineExe() {
    CHECK(kExeKey0615 != kExeKey07);
    CHECK(!OtherLineExe(0));
    CHECK(!OtherLineExe(0x1234567809712000ull));
    if constexpr (kGameLine == GameLine::V0615) {
        CHECK(OtherLineExe(0xA54B1DAD09712000ull));
        CHECK(!OtherLineExe(0x8EFA122909712000ull));
        CHECK(OtherLineExeMessage().find("0.7.0.x (Steam's beta branch)") == 19);   // "this is Half Sword " first
        CHECK(OtherLineExeMessage().find("-hs07") != std::string::npos);
    } else {
        CHECK(OtherLineExe(0x8EFA122909712000ull));
        CHECK(!OtherLineExe(0xA54B1DAD09712000ull));
        CHECK(OtherLineExeMessage().find("0.6.1.5 (Steam's default branch)") == 19);   // "this is Half Sword " first
        CHECK(OtherLineExeMessage().find("without -hs07") != std::string::npos);
    }
}

int main() {
    TestCheck();
    TestOtherLineExe();
    TestNotice();
    TestParse();
    TestLobbyReason();
    TestLobbyAcrossGames();
    if (g_fail) { std::printf("test_hsm_game_build: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_game_build: ok\n");
    return 0;
}
