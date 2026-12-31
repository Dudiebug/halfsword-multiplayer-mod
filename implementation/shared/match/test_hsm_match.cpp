// AC-1 / AC-2: match rules, team resolution, kill attribution, waves, spawn sides.
#include "match/hsm_match.h"
#include <cstdio>
#include <limits>
#include <set>
#include <string>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;
static bool Near(double a, double b, double eps) { return std::fabs(a - b) <= eps; }
static int T(const std::map<uint8_t, int8_t>& m, uint8_t slot) { auto it = m.find(slot); return it == m.end() ? -99 : it->second; }

static MatchConfig Cfg(Format f, uint16_t limit, uint16_t timeS = 0, uint16_t respawnS = 5) {
    MatchConfig c; c.format = f; c.scoreLimit = limit; c.timeLimitS = timeS; c.respawnDelayS = respawnS; return c;
}

static void TestSanitize() {
    MatchConfig c; c.format = Format(kFormatCount); c.scoreLimit = 0; c.timeLimitS = 9000; c.respawnDelayS = 500;
    c.gear = Gear(7); c.tier = 9;
    MatchConfig s = Sanitize(c);
    CHECK(s.format == Format::FreeForAll && s.scoreLimit == 1 && s.timeLimitS == 3600 && s.respawnDelayS == 60);
    CHECK(s.gear == Gear::Own && s.tier == 7);
    c.format = Format::Zombies; CHECK(Sanitize(c).format == Format::Zombies && TeamCount(Format::Zombies, 3) == 2 && TeamCount(Format::Duel, 3) == 0 && TeamCount(Format::LastManStanding, 3) == 0);
    CHECK(IsBotFormat(Format::Zombies) && IsBotFormat(Format::PlayersVsBots) && !IsBotFormat(Format::Duel));
    CHECK(DefaultScoreLimit(Format::Duel) == 3);
    c = Cfg(Format::TwoTeams, 250); c.teams = 3; CHECK(Sanitize(c).scoreLimit == 100 && Sanitize(c).format == Format::TwoTeams && Sanitize(c).teams == 3);
    CHECK(TeamCount(Format::FreeForAll, 3) == 0 && TeamCount(Format::TwoTeams, 2) == 2 && TeamCount(Format::TwoTeams, 3) == 3 && TeamCount(Format::TwoTeams, 4) == 4
          && TeamCount(Format::PlayersVsBots, 4) == 2);
    CHECK(TeamCount(Format::TwoTeams, 0) == 2 && TeamCount(Format::TwoTeams, 9) == 4);   // out of range: clamped
    for (int t : {0, 1, 5, 200}) { c = Cfg(Format::TwoTeams, 5); c.teams = uint8_t(t); CHECK(Sanitize(c).teams == (t < 2 ? 2 : t > 4 ? 4 : t)); }
    // The old "3 teams" mode (lobby data hsm_fmt=2, server_format=teams3) loads as Teams with 3 teams.
    c = Cfg(Format::ThreeTeams, 7); CHECK(Sanitize(c).format == Format::TwoTeams && Sanitize(c).teams == 3 && Sanitize(c).scoreLimit == 7);
    c.teams = 4; CHECK(Sanitize(c).format == Format::TwoTeams && Sanitize(c).teams == 3);
    c = Cfg(Format::LastManStanding, 250); CHECK(Sanitize(c).format == Format::LastManStanding && Sanitize(c).scoreLimit == 100 && kFormatCount == 20);
    CHECK(DefaultScoreLimit(Format::LastManStanding) == 3 && IsRoundFormat(Format::Duel) && IsRoundFormat(Format::LastManStanding) && !IsRoundFormat(Format::FreeForAll));
    c = Cfg(Format::LastManStanding, 3); c.clearGroundS = 300; CHECK(Sanitize(c).clearGroundS == 0);   // like Duel: cleared each round
    CHECK(DefaultScoreLimit(Format::FreeForAll) == 5 && DefaultScoreLimit(Format::TwoTeams) == 10);
    // The Weapons row is a set of the game's types, one bit each: bit N-1 is game type N. Sanitize keeps the seven bits.
    c = MatchConfig{}; CHECK(c.weapons == 0);
    CHECK(WeaponBit(0) == 0 && WeaponBit(1) == 1 && WeaponBit(2) == 2 && WeaponBit(3) == 4 && WeaponBit(7) == 64 && WeaponBit(8) == 0 && WeaponBit(255) == 0);
    CHECK(kWeaponMaskAll == 0x7F && kWeaponTypeCount == 7);
    for (unsigned w = 0; w < 256; ++w) { c.weapons = WeaponMask(w); CHECK(Sanitize(c).weapons == (w & 0x7F)); }
    CHECK(WeaponTypesTicked(0) == 0 && WeaponTypesTicked(1) == 1 && WeaponTypesTicked(0x7F) == 7 && WeaponTypesTicked(0x80) == 0 && WeaponTypesTicked(0x55) == 4);
    // The game's own type values: swords 1H 1, swords 2H 2, polearms 7 (3 is one-handed maces: Polearms sent it before). None
    // ticked is 0 (any). One ticked is that type whatever the roll. Several rotate by the roll, counted up from type 1; any
    // run of rolls as long as the ticked types gives all of them.
    CHECK(GameWeaponTypeByte(0) == 0 && GameWeaponTypeByte(0, 5) == 0 && GameWeaponTypeByte(0x80) == 0);
    for (uint8_t t = 1; t <= kWeaponTypeCount; ++t)
        for (uint32_t roll : {0u, 1u, 6u, 0xFFFFFFFFu}) CHECK(GameWeaponTypeByte(WeaponBit(t), roll) == t);
    const WeaponMask axesMaces = WeaponMask(WeaponBit(3) | WeaponBit(4) | WeaponBit(5) | WeaponBit(6));
    for (uint32_t start : {0u, 1u, 6u, 0xFFFFFFFEu}) {
        unsigned seen = 0;
        for (uint32_t i = 0; i < 4; ++i) {
            const uint8_t t = GameWeaponTypeByte(axesMaces, start + i);
            CHECK(t >= 3 && t <= 6);
            seen |= 1u << t;
        }
        CHECK(seen == 0x78);   // 3, 4, 5 and 6
    }
    CHECK(GameWeaponTypeByte(axesMaces, 0) == 3 && GameWeaponTypeByte(axesMaces, 1) == 4 && GameWeaponTypeByte(axesMaces, 2) == 5 &&
          GameWeaponTypeByte(axesMaces, 3) == 6 && GameWeaponTypeByte(axesMaces, 4) == 3);
    const WeaponMask swordsPole = WeaponMask(WeaponBit(2) | WeaponBit(7));
    CHECK(GameWeaponTypeByte(swordsPole, 0) == 2 && GameWeaponTypeByte(swordsPole, 1) == 7 && GameWeaponTypeByte(swordsPole, 2) == 2 && GameWeaponTypeByte(swordsPole, 3) == 7);
    CHECK(GameWeaponTypeByte(WeaponMask(0xFF), 3) == 4);   // the unticked eighth bit counts for nothing: seven types
    for (unsigned w = 0; w < 256; ++w) CHECK(GameWeaponTypeByte(WeaponMask(w), w) < kGameWeaponTypeCount);
    // A tick on a chip flips that type; the Any chip clears all; an unknown chip changes nothing.
    CHECK(ToggleWeaponType(0, 3) == 4 && ToggleWeaponType(4, 3) == 0 && ToggleWeaponType(5, 1) == 4 && ToggleWeaponType(5, 0) == 0);
    CHECK(ToggleWeaponType(5, 8) == 5 && ToggleWeaponType(0x7F, 7) == 0x3F && ToggleWeaponType(0, 7) == 64);
    // An earlier host's hsm_wpn filter (0 any, 1 swords 1H, 2 swords 2H, 3 polearms, 4 axes & maces) becomes a mask; hsm_wpm wins when it is there.
    CHECK(WeaponMaskFromOldFilter(0) == 0 && WeaponMaskFromOldFilter(1) == WeaponBit(1) && WeaponMaskFromOldFilter(2) == WeaponBit(2));
    CHECK(WeaponMaskFromOldFilter(3) == WeaponBit(7) && WeaponMaskFromOldFilter(4) == axesMaces);
    CHECK(WeaponMaskFromOldFilter(5) == 0 && WeaponMaskFromOldFilter(-1) == 0 && WeaponMaskFromOldFilter(255) == 0);
    CHECK(WeaponMaskFromKeys(true, 5, 3) == 5 && WeaponMaskFromKeys(true, 0, 3) == 0);     // a new host's key, even an explicit Any
    CHECK(WeaponMaskFromKeys(false, 99, 3) == WeaponBit(7) && WeaponMaskFromKeys(false, 99, 4) == axesMaces && WeaponMaskFromKeys(false, 99, 0) == 0);
    CHECK(WeaponMaskFromKeys(true, 0xFF, 0) == 0x7F && WeaponMaskFromKeys(true, 300, 0) == 0x7F && WeaponMaskFromKeys(true, -5, 0) == 0);
    // Names: the chips, the row's value and the summary line.
    CHECK(std::string(WeaponTypeName(0)) == "Any" && std::string(WeaponTypeName(1)) == "1H swords" && std::string(WeaponTypeName(2)) == "2H swords" &&
          std::string(WeaponTypeName(3)) == "1H maces" && std::string(WeaponTypeName(4)) == "2H maces" && std::string(WeaponTypeName(5)) == "1H axes" &&
          std::string(WeaponTypeName(6)) == "2H axes" && std::string(WeaponTypeName(7)) == "Polearms" && std::string(WeaponTypeName(8)) == "?");
    CHECK(WeaponMaskName(0) == "Any" && WeaponMaskName(WeaponBit(1)) == "1H swords" && WeaponMaskName(WeaponBit(7)) == "Polearms");
    CHECK(WeaponMaskName(WeaponMask(WeaponBit(1) | WeaponBit(2))) == "1H swords / 2H swords");
    CHECK(WeaponMaskName(WeaponMask(WeaponBit(1) | WeaponBit(3) | WeaponBit(7))) == "1H swords / 1H maces / Polearms");
    CHECK(WeaponMaskName(axesMaces) == "4 weapon types" && WeaponMaskName(kWeaponMaskAll) == "7 weapon types");
    CHECK(std::string(GameWeaponTypeName(0)) == "any" && std::string(GameWeaponTypeName(7)) == "polearms");
    CHECK(std::string(GameWeaponTypeName(3)) == "maces 1H" && std::string(GameWeaponTypeName(6)) == "hafted 2H");
    CHECK(std::string(GameWeaponTypeName(kGameWeaponTypeCount)) == "?" && std::string(GameWeaponTypeName(255)) == "?");
}

static void TestResolveTeams() {
    std::vector<TeamRequest> m = {{0, -1, -1}, {1, 1, -1}, {2, -1, -1}, {3, 1, 0}, {4, 1, -1}, {5, -1, -1}};
    auto two = ResolveTeams(m, Format::TwoTeams, 2);
    // slot 3 override 0; slots 1,4 pick 1; unassigned 0,2,5 fill the smaller team in slot order.
    CHECK(T(two, 3) == 0 && T(two, 1) == 1 && T(two, 4) == 1);
    CHECK(T(two, 0) == 0 && T(two, 2) == 0 && T(two, 5) == 1);       // 0 -> team 0 (1 vs 2), 2 -> tie -> 0, 5 -> 1
    auto three = ResolveTeams({{0, -1, -1}, {1, -1, -1}, {2, -1, -1}, {3, 2, -1}}, Format::TwoTeams, 3);
    CHECK(T(three, 3) == 2 && T(three, 0) == 0 && T(three, 1) == 1 && T(three, 2) == 0);   // smallest team, ties lowest index
    auto old = ResolveTeams({{0, -1, -1}, {1, -1, -1}, {2, -1, -1}, {3, 2, -1}}, Format::ThreeTeams, 2);   // the old value is 3 teams whatever the count
    CHECK(old == three);
    // Four teams: eight players with no picks fill the teams two by two, in slot order; a pick of the fourth team is honoured.
    std::vector<TeamRequest> eight;
    for (uint8_t i = 0; i < 8; ++i) eight.push_back({i, -1, -1});
    auto four = ResolveTeams(eight, Format::TwoTeams, 4);
    for (uint8_t i = 0; i < 8; ++i) CHECK(T(four, i) == i % 4);
    auto gold = ResolveTeams({{0, -1, -1}, {1, 3, -1}, {2, -1, 3}, {3, -1, -1}}, Format::TwoTeams, 4);
    CHECK(T(gold, 1) == 3 && T(gold, 2) == 3 && T(gold, 0) == 0 && T(gold, 3) == 1);
    auto clipped = ResolveTeams({{0, 3, -1}}, Format::TwoTeams, 3);                     // team 3 is not there with 3 teams: Auto
    CHECK(T(clipped, 0) == 0);
    auto bad = ResolveTeams({{0, 5, 7}, {1, -3, -1}}, Format::TwoTeams, 2);              // out-of-range picks ignored
    CHECK(T(bad, 0) == 0 && T(bad, 1) == 1);
    auto uneven = ResolveTeams({{0, 0, -1}, {1, 0, -1}, {2, 0, -1}}, Format::TwoTeams, 2);
    CHECK(T(uneven, 0) == 0 && T(uneven, 1) == 0 && T(uneven, 2) == 0);            // picks are honoured, uneven allowed
    auto ffa = ResolveTeams(m, Format::FreeForAll, 2);
    for (auto& [s, t] : ffa) CHECK(t == kNoTeam);
    auto pvb = ResolveTeams(m, Format::PlayersVsBots, 2);
    for (auto& [s, t] : pvb) CHECK(t == kHumanTeam);
    for (auto& [s, t] : ResolveTeams(m, Format::Zombies, 2)) CHECK(t == kHumanTeam);
    for (auto& [s, t] : ResolveTeams(m, Format::Duel, 2)) CHECK(t == kNoTeam);
    for (auto& [s, t] : ResolveTeams(m, Format::LastManStanding, 2)) CHECK(t == kNoTeam);
    CHECK(ffa.size() == 6 && pvb.size() == 6);
}

// Shuffle teams (#772): the teams dealt again at random and balanced. The picks are ignored, a host move is a lock, the same seed
// deals the same, and the formats that pick no teams are left to ResolveTeams.
static std::vector<int> TeamSizes(const std::map<uint8_t, int8_t>& deal, int teams) {
    std::vector<int> n(size_t(teams), 0);
    for (const auto& [slot, team] : deal) {
        CHECK(team >= 0 && team < teams);
        if (team >= 0 && team < teams) ++n[size_t(team)];
    }
    return n;
}
static int Spread(const std::vector<int>& n) { return *std::max_element(n.begin(), n.end()) - *std::min_element(n.begin(), n.end()); }

static void TestShuffleTeams() {
    std::vector<TeamRequest> eight;
    for (uint8_t i = 0; i < 8; ++i) eight.push_back({i, 0, -1});             // everybody picked team 0
    // Balanced for every head count and team count, whatever the picks: the sizes differ by at most one.
    for (int teams = 2; teams <= 4; ++teams)
        for (size_t n = 0; n <= 8; ++n)
            for (uint32_t seed : {0u, 1u, 7u, 12345u, 0xFFFFFFFFu}) {
                const std::vector<TeamRequest> m(eight.begin(), eight.begin() + long(n));
                const auto deal = ShuffleTeams(m, Format::TwoTeams, teams, seed);
                CHECK(deal.size() == n && Spread(TeamSizes(deal, teams)) <= 1);
            }
    // The picks do not count: ResolveTeams would put all eight on team 0.
    CHECK(Spread(TeamSizes(ResolveTeams(eight, Format::TwoTeams, 2), 2)) == 8);
    CHECK(TeamSizes(ShuffleTeams(eight, Format::TwoTeams, 2, 5), 2) == (std::vector<int>{4, 4}));
    CHECK(TeamSizes(ShuffleTeams(eight, Format::TeamDuel, 4, 5), 4) == (std::vector<int>{2, 2, 2, 2}));
    CHECK(TeamSizes(ShuffleTeams(eight, Format::CrossbowTDM, 3, 5), 3).size() == 3);
    {
        const auto three = ShuffleTeams(eight, Format::TwoTeams, 3, 9);
        const std::vector<int> n = TeamSizes(three, 3);
        CHECK(n[0] + n[1] + n[2] == 8 && Spread(n) == 1);                  // 3 + 3 + 2 in some order
        const auto old = ShuffleTeams(eight, Format::ThreeTeams, 2, 9);     // the old value is 3 teams whatever the count
        CHECK(old == three);
    }
    // Random: seeds give different deals, and every fighter can land on every team.
    std::set<std::map<uint8_t, int8_t>> deals;
    for (uint32_t seed = 0; seed < 64; ++seed) deals.insert(ShuffleTeams(eight, Format::TwoTeams, 2, seed));
    CHECK(deals.size() > 8);
    for (uint8_t slot = 0; slot < 8; ++slot) {
        bool on[4] = {false, false, false, false};
        for (uint32_t seed = 0; seed < 200; ++seed) on[ShuffleTeams(eight, Format::TwoTeams, 4, seed).at(slot)] = true;
        CHECK(on[0] && on[1] && on[2] && on[3]);
    }
    // No fixed pairing: any two fighters land together on some deals and apart on others (dealing in slot order would always split slots 0 and 1).
    for (uint8_t a = 0; a < 8; ++a)
        for (uint8_t b = uint8_t(a + 1); b < 8; ++b) {
            bool together = false, apart = false;
            for (uint32_t seed = 0; seed < 200; ++seed) {
                const auto deal = ShuffleTeams(eight, Format::TwoTeams, 2, seed);
                (deal.at(a) == deal.at(b) ? together : apart) = true;
            }
            CHECK(together && apart);
        }
    // An odd head count: either team can be the bigger one.
    {
        const std::vector<TeamRequest> three(eight.begin(), eight.begin() + 3);
        bool big0 = false, big1 = false;
        for (uint32_t seed = 0; seed < 100; ++seed) {
            const std::vector<int> n = TeamSizes(ShuffleTeams(three, Format::TwoTeams, 2, seed), 2);
            big0 = big0 || n[0] == 2;
            big1 = big1 || n[1] == 2;
        }
        CHECK(big0 && big1);
    }
    // The same members and seed give the same deal, whatever the order of the list or the slot numbers.
    CHECK(ShuffleTeams(eight, Format::TwoTeams, 3, 99) == ShuffleTeams(eight, Format::TwoTeams, 3, 99));
    std::vector<TeamRequest> backwards(eight.rbegin(), eight.rend());
    CHECK(ShuffleTeams(backwards, Format::TwoTeams, 3, 99) == ShuffleTeams(eight, Format::TwoTeams, 3, 99));
    const std::vector<TeamRequest> sparse = {{3, -1, -1}, {7, -1, -1}, {9, -1, -1}, {200, -1, -1}};
    const auto sp = ShuffleTeams(sparse, Format::TwoTeams, 2, 4);
    CHECK(sp.size() == 4 && sp.count(3) && sp.count(7) && sp.count(9) && sp.count(200) && TeamSizes(sp, 2) == (std::vector<int>{2, 2}));
    CHECK(ShuffleTeams({}, Format::TwoTeams, 2, 1).empty());
    // A host move is a lock: that fighter stays, the rest are dealt around it.
    {
        std::vector<TeamRequest> m = eight;
        m[0].hostOverride = 1; m[1].hostOverride = 1;
        for (uint32_t seed = 0; seed < 50; ++seed) {
            const auto deal = ShuffleTeams(m, Format::TwoTeams, 2, seed);
            CHECK(deal.at(0) == 1 && deal.at(1) == 1 && TeamSizes(deal, 2) == (std::vector<int>{4, 4}));
        }
        std::vector<TeamRequest> heavy = eight;
        for (int i = 0; i < 4; ++i) heavy[size_t(i)].hostOverride = 0;       // four locked on team 0
        for (uint32_t seed = 0; seed < 50; ++seed) {
            const auto deal = ShuffleTeams(heavy, Format::TwoTeams, 2, seed);
            CHECK(deal.at(0) == 0 && deal.at(3) == 0 && deal.at(4) == 1 && deal.at(7) == 1 && TeamSizes(deal, 2) == (std::vector<int>{4, 4}));
        }
        std::vector<TeamRequest> lopsided = eight;
        for (int i = 0; i < 6; ++i) lopsided[size_t(i)].hostOverride = 1;    // six locked on team 1: the two others fill team 0, the spread is the locks'
        for (uint32_t seed = 0; seed < 20; ++seed) {
            const auto deal = ShuffleTeams(lopsided, Format::TwoTeams, 2, seed);
            CHECK(deal.at(6) == 0 && deal.at(7) == 0 && TeamSizes(deal, 2) == (std::vector<int>{2, 6}));
        }
        std::vector<TeamRequest> bad = eight;
        bad[0].hostOverride = 5; bad[1].hostOverride = 2;                    // a team that is not there is no lock (2 teams)
        for (uint32_t seed = 0; seed < 20; ++seed) CHECK(Spread(TeamSizes(ShuffleTeams(bad, Format::TwoTeams, 2, seed), 2)) == 0);
    }
    // The formats that pick no teams are not shuffled: ResolveTeams' answer.
    std::vector<TeamRequest> mixed = {{0, -1, -1}, {1, 1, -1}, {2, -1, 0}, {3, 0, -1}};
    for (Format f : {Format::FreeForAll, Format::Duel, Format::LastManStanding, Format::PlayersVsBots, Format::Zombies, Format::Tag, Format::Tournament,
                     Format::PitBridgeDuel, Format::Riot, Format::Juggernaut, Format::Infection})
        CHECK(ShuffleTeams(mixed, f, 2, 77) == ResolveTeams(mixed, f, 2));

    // When it is due: Each match at a rematch, Each round also at a round reset; the others never.
    using C = RespawnCause;
    for (C cause : {C::Individual, C::RoundReset, C::WaveCleared, C::Rematch}) CHECK(!ShuffleDue(TeamShuffle::Off, cause));
    CHECK(ShuffleDue(TeamShuffle::EachMatch, C::Rematch) && !ShuffleDue(TeamShuffle::EachMatch, C::RoundReset));
    CHECK(!ShuffleDue(TeamShuffle::EachMatch, C::Individual) && !ShuffleDue(TeamShuffle::EachMatch, C::WaveCleared));
    CHECK(ShuffleDue(TeamShuffle::EachRound, C::Rematch) && ShuffleDue(TeamShuffle::EachRound, C::RoundReset));
    CHECK(!ShuffleDue(TeamShuffle::EachRound, C::Individual) && !ShuffleDue(TeamShuffle::EachRound, C::WaveCleared));

    // The row survives Sanitize only where it means something.
    MatchConfig c;
    CHECK(c.shuffle == TeamShuffle::Off && kTeamShuffleCount == 3);
    for (Format f : {Format::TwoTeams, Format::TeamDuel, Format::CrossbowTDM}) {
        c = MatchConfig{}; c.format = f;
        c.shuffle = TeamShuffle::EachMatch; CHECK(Sanitize(c).shuffle == TeamShuffle::EachMatch);
        c.shuffle = TeamShuffle::EachRound; CHECK(Sanitize(c).shuffle == (f == Format::TeamDuel ? TeamShuffle::EachRound : TeamShuffle::EachMatch));
        c.shuffle = TeamShuffle::Off; CHECK(Sanitize(c).shuffle == TeamShuffle::Off);
        c.shuffle = TeamShuffle(3); CHECK(Sanitize(c).shuffle == TeamShuffle::Off);
        c.shuffle = TeamShuffle(255); CHECK(Sanitize(c).shuffle == TeamShuffle::Off);
    }
    for (int i = 0; i < kFormatCount; ++i) {
        c = MatchConfig{}; c.format = Format(i);
        for (TeamShuffle s : {TeamShuffle::EachMatch, TeamShuffle::EachRound}) {
            c.shuffle = s;
            const MatchConfig out = Sanitize(c);                                 // the old Three teams and Capture the flag come out as Teams
            if (!PicksTeams(out.format)) CHECK(out.shuffle == TeamShuffle::Off);
            else CHECK(out.shuffle != TeamShuffle::Off);
        }
    }
}

static void TestColors() {
    CHECK(TeamColor(kNoTeam).a == 0.f);
    std::set<std::tuple<float, float, float>> seen;
    for (int t = 0; t < 4; ++t) { Rgba c = TeamColor(t); CHECK(c.a == 1.f); seen.insert({c.r, c.g, c.b}); }
    CHECK(seen.size() == 4);
    CHECK(TeamColor(0).r > TeamColor(0).b && TeamColor(1).b > TeamColor(1).r);   // red, blue first
}

static void TestKillLog() {
    KillLog k;
    CHECK(k.KillerOf(2, 0) == 0);
    k.OnHit(2, 3, 1000); k.OnHit(2, 4, 2000);
    CHECK(k.KillerOf(2, 5000) == 4);                                   // last contact wins
    CHECK(k.KillerOf(2, 2000 + KillLog::kWindowMs) == 4);
    CHECK(k.KillerOf(2, 2000 + KillLog::kWindowMs + 1) == 0);          // stale
    k.OnHit(5, 5, 100); CHECK(k.KillerOf(5, 200) == 0);                // self contact ignored
    k.OnHit(6, 0, 100); CHECK(k.KillerOf(6, 200) == 0);
    k.Forget(2); CHECK(k.KillerOf(2, 2500) == 0);
    k.OnHit(7, 3, 1000); CHECK(k.KillerOf(7, 1000 + 45000) == 3);   // a bleed-out 45 s after the blow is still a kill
    CHECK(!CombatPhase(MatchPhase::Idle) && !CombatPhase(MatchPhase::Countdown) && !CombatPhase(MatchPhase::Results));
    CHECK(CombatPhase(MatchPhase::Live) && CombatPhase(MatchPhase::SuddenDeath));
}

// 0.8.0-pre20 (#294 #295 #301): every player's build is forced per tier. A Free Mode passport with Weight 2.0 made one
// fighter 33% heavier with a 60% stronger grip than a 0.5 one, so one player could lift the other and not back.
static void TestForcedBuild() {
    for (int t = 0; t < 7; ++t) CHECK(TierWeight(t) < TierWeight(t + 1));                       // more muscle every rank up
    CHECK(TierWeight(0) == 0.0 && TierWeight(7) == 1.0 && TierWeight(-3) == TierWeight(0) && TierWeight(12) == TierWeight(7));
    CHECK(TierWeight(3) == 0.45 && TierWeight(4) == 0.60);                                       // the game's bot table
    MatchConfig c = Cfg(Format::FreeForAll, 5);
    for (int t = 0; t < 8; ++t) {
        c.tier = uint8_t(t);
        CHECK(ForcedWeight(c) == kTierWeight[t] && ForcedWeight(Format::TwoTeams, Gear::Own, t) == kTierWeight[t]);
    }
    c.tier = 7; c.gear = Gear::Fists;
    CHECK(ForcedWeight(c) == kTierWeight[7] && TierWeight(kBrawlTier) == 0.75);                 // Brawl: its tier's too
    CHECK(ForcedWeight(Format::TwoTeams, Gear::Fists, 7) == kTierWeight[7]);                     // only free-for-all is Brawl
    // On: exactly the forced value, up and down, whatever the passport holds.
    const double nan = std::numeric_limits<double>::quiet_NaN(), inf = std::numeric_limits<double>::infinity();
    CHECK(BuildWeight(0.1, 0.45, true) == 0.45 && BuildWeight(0.95, 0.45, true) == 0.45 && BuildWeight(0.45, 0.45, true) == 0.45);
    CHECK(BuildWeight(2.0, 0.45, true) == 0.45 && BuildWeight(-1.0, 0.0, true) == 0.0 && BuildWeight(2.0, 1.0, true) == 1.0);
    CHECK(BuildWeight(nan, 0.6, true) == 0.6 && BuildWeight(inf, 0.6, true) == 0.6);
    CHECK(BuildWeight(0.3, 7.0, true) == 1.0 && BuildWeight(0.3, nan, true) == kDefaultWeight);   // a forced value out of range is clamped too
    // Off (a bot, or force_strength=0): their own, but never outside 0..1.
    CHECK(BuildWeight(0.3, 0.9, false) == 0.3 && BuildWeight(0.0, 0.9, false) == 0.0 && BuildWeight(1.0, 0.0, false) == 1.0);
    CHECK(BuildWeight(2.0, 0.45, false) == 1.0 && BuildWeight(-0.5, 0.45, false) == 0.0);       // the 2.0 Free Mode passport
    CHECK(BuildWeight(nan, 0.45, false) == kDefaultWeight && BuildWeight(-inf, 0.45, false) == kDefaultWeight);
    // Two players in one match are one build whatever their passports hold: same mass, same grip.
    for (int t = 0; t < 8; ++t) {
        c.tier = uint8_t(t); c.gear = Gear::Own;
        const double a = BuildWeight(2.0, ForcedWeight(c), true), b = BuildWeight(0.5, ForcedWeight(c), true);
        CHECK(a == b && MassScaleFor(a) == MassScaleFor(b) && GripScaleFor(a) == GripScaleFor(b));
    }
    // What the game makes of it (Willie_BP): the 2.0 passport against the 0.5 one, and the log line's example.
    CHECK(Near(MassScaleFor(2.0) / MassScaleFor(0.5), 1.5 / 1.125, 1e-12) && Near(GripScaleFor(2.0) / GripScaleFor(0.5), 2.0 / 1.25, 1e-12));
    CHECK(Near(MassScaleFor(0.45), 1.1125, 1e-12) && Near(GripScaleFor(0.45), 1.225, 1e-12));
    CHECK(MassScaleFor(0.0) == 1.0 && MassScaleFor(1.0) == 1.25 && GripScaleFor(0.0) == 1.0 && GripScaleFor(1.0) == 1.5);
}

// Survival and Zombies take the gear setting like PvP (Own / Random by tier / Everyone identical, never Fists); the
// loadout is rolled at the run's start and kept through every wave and respawn.
static void TestBotFormatGear() {
    using C = RespawnCause;
    for (Format f : {Format::PlayersVsBots, Format::Zombies}) {
        for (Gear g : {Gear::Own, Gear::RandomTier, Gear::Mirror, Gear::HostKit}) {
            MatchConfig c = Cfg(f, 10); c.gear = g; c.tier = 4;
            CHECK(GearAllowed(f, g) && Sanitize(c).gear == g && Sanitize(c).tier == 4);
            for (C cause : {C::Individual, C::RoundReset, C::WaveCleared}) CHECK(RegearFor(c, cause) == Regear::None);   // the run's loadout stays
            CHECK(RegearFor(c, C::Rematch) == (g == Gear::Own ? Regear::None : g == Gear::RandomTier ? Regear::Each : Regear::Shared));
            CHECK(JoinRegearFor(c) == (g == Gear::RandomTier ? Regear::Each : Regear::None));
            CHECK(StartLoadoutsAhead(c, 3) == (g == Gear::RandomTier ? 3u : g == Gear::Mirror ? 1u : 0u));   // the host's loadout is not rolled
        }
        MatchConfig fists = Cfg(f, 10); fists.gear = Gear::Fists;
        CHECK(!GearAllowed(f, Gear::Fists) && Sanitize(fists).gear == Gear::Own);              // Brawl is free-for-all's
        MatchConfig odd = Cfg(f, 10); odd.gear = Gear(9);
        CHECK(Sanitize(odd).gear == Gear::Own);
    }
    CHECK(GearAllowed(Format::FreeForAll, Gear::Fists) && !GearAllowed(Format::Duel, Gear::Fists) && !GearAllowed(Format::TwoTeams, Gear::Fists));
    CHECK(GearAllowed(Format::Duel, Gear::Mirror) && GearAllowed(Format::Duel, Gear::HostKit) && GearAllowed(Format::Duel, Gear::Crypts) && !GearAllowed(Format::Duel, Gear(6)));
    MatchConfig pvp = Cfg(Format::Duel, 3); pvp.gear = Gear::RandomTier;
    CHECK(JoinRegearFor(pvp) == Regear::Each);                                                 // PvP joiners: as before
    pvp.gear = Gear::Fists; pvp.format = Format::FreeForAll;
    CHECK(JoinRegearFor(pvp) == Regear::None);

    // 0.8.0-pre49 (report 2JP4Nyb2Hm): a player who left a random-gear match and came back uploaded their loadout
    // again; it replaced the dealt one and they fought three lives in their own Free Mode kit.
    const uint32_t dealt = 0x02000002u, upload = 0x02000003u;
    for (Gear g : {Gear::RandomTier, Gear::Mirror, Gear::HostKit}) {
        MatchConfig c = Cfg(Format::FreeForAll, 10); c.gear = g;
        CHECK(NeedsDealtGear(c, MatchPhase::Live, true, upload, dealt));          // the upload replaced the deal
        CHECK(!NeedsDealtGear(c, MatchPhase::Live, true, dealt, dealt));          // still the deal: nothing to do
        CHECK(NeedsDealtGear(c, MatchPhase::Live, true, upload, 0));              // never dealt (it loaded after the start)
        CHECK(NeedsDealtGear(c, MatchPhase::Live, true, 0, 0));
        CHECK(NeedsDealtGear(c, MatchPhase::Countdown, true, upload, dealt) && NeedsDealtGear(c, MatchPhase::Results, true, upload, dealt));
        CHECK(!NeedsDealtGear(c, MatchPhase::Idle, true, upload, dealt) && !NeedsDealtGear(c, MatchPhase::Idle, false, upload, dealt));
        CHECK(NeedsDealtGear(c, MatchPhase::Live, false, dealt, dealt));          // new to the match: as before
    }
    for (Gear g : {Gear::Own, Gear::Fists}) {                                     // nothing is dealt: the upload is the loadout
        MatchConfig c = Cfg(Format::FreeForAll, 10); c.gear = g;
        CHECK(!NeedsDealtGear(c, MatchPhase::Live, true, upload, dealt) && !NeedsDealtGear(c, MatchPhase::Live, true, upload, 0));
        CHECK(NeedsDealtGear(c, MatchPhase::Live, false, upload, 0));             // a joiner still goes through JoinerGear (a no-op there)
    }
    MatchConfig wave = Cfg(Format::PlayersVsBots, 10); wave.gear = Gear::RandomTier;   // the run's loadout: a returning player gets one again
    CHECK(NeedsDealtGear(wave, MatchPhase::Live, true, upload, dealt) && !NeedsDealtGear(wave, MatchPhase::Live, true, dealt, dealt));
}

static std::vector<FighterInfo> Teams2() { return {{1, 0, true}, {2, 1, true}, {3, 0, true}, {4, 1, true}}; }

static void TestTeamScoringAndLimit() {
    Match m; m.Start(Cfg(Format::TwoTeams, 3), Teams2(), 0);
    CHECK(m.phase() == MatchPhase::Countdown && m.TimeLeftMs(1000) == Match::kCountdownMs - 1000);
    m.PlayerSpawnFailed(1);
    {
        Match ffa;
        auto cfg = Cfg(Format::FreeForAll, 10);
        cfg.gear = Gear::RandomTier;
        ffa.Start(cfg, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
        ffa.Tick(Match::kCountdownMs);
        const uint32_t death = Match::kCountdownMs + 10;
        ffa.OnDeath(1, 2, death);
        const uint32_t due = death + 5000;
        const auto first = ffa.Tick(due);
        CHECK(first.respawn == std::vector<uint8_t>{1} && first.regear == Regear::Each);
        ffa.PlayerSpawnFailed(1);
        for (uint32_t t : {due + 1, due + 1000, due + 8000}) {
            const auto waiting = ffa.Tick(t);
            CHECK(waiting.respawn.empty() && waiting.regear == Regear::None && !ffa.Alive(1));
        }
        ffa.MarkRespawned(1);
        CHECK(ffa.Alive(1));
        ffa.OnDeath(1, 2, due + 9000);
        CHECK(ffa.Tick(due + 14000).respawn == std::vector<uint8_t>{1});
    }
    Match duel;
    duel.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    duel.PlayerSpawnFailed(1);
    CHECK(duel.Tick(1100).respawn.empty() && !duel.Alive(1));
    CHECK(duel.Tick(Match::kCountdownMs).respawn.empty() && !duel.Alive(1));
    duel.MarkRespawned(1);
    CHECK(duel.Alive(1) && duel.Deaths(1) == 0);
    CHECK(!m.Alive(1) && m.Deaths(1) == 0 && m.Score(1) == 0);
    m.MarkRespawned(1);
    CHECK(m.Alive(1) && m.Deaths(1) == 0);
    m.OnDeath(2, 1, 1000); CHECK(m.Score(0) == 0 && m.Deaths(2) == 0 && !m.Alive(2));   // countdown: dies, not scored
    m.MarkRespawned(2);
    auto ev = m.Tick(Match::kCountdownMs);
    CHECK(ev.live && m.phase() == MatchPhase::Live);
    uint32_t t = Match::kCountdownMs;
    m.OnDeath(2, 1, t + 10); CHECK(m.Score(0) == 1 && m.Kills(1) == 1 && m.Deaths(2) == 1 && !m.Alive(2));
    m.OnDeath(3, 1, t + 20); CHECK(m.Score(0) == 0 && m.Kills(1) == 1);      // teamkill: -1, no kill credit
    m.OnDeath(1, 1, t + 30); CHECK(m.Score(0) == -1);                         // suicide: -1
    m.OnDeath(4, 0, t + 40); CHECK(m.Score(1) == 0 && m.Deaths(4) == 1);      // environment: no score change
    for (uint8_t e : {1, 2, 3, 4}) m.MarkRespawned(e);
    m.OnDeath(4, 1, t + 50); m.MarkRespawned(4);
    m.OnDeath(2, 3, t + 60); m.OnDeath(2, 3, t + 65);                        // second report of the same death ignored
    m.MarkRespawned(2); m.OnDeath(4, 3, t + 70);
    CHECK(m.Score(0) == 2 && m.Kills(3) == 2 && m.Deaths(2) == 2 && m.phase() == MatchPhase::Live);
    m.MarkRespawned(4); m.OnDeath(4, 1, t + 80);
    CHECK(m.Score(0) == 3 && m.phase() == MatchPhase::Results && m.winner() == 0);
    ev = m.Tick(t + 81); CHECK(ev.ended);
    m.OnDeath(1, 2, t + 90); CHECK(m.Score(1) == 0);                          // results: not scored
    ev = m.Tick(t + 80 + Match::kResultsMs);
    CHECK(ev.rematch && m.phase() == MatchPhase::Countdown && m.Score(0) == 0 && m.Kills(1) == 0 && m.Alive(4) && m.winner() == Match::kNoWinner);
}

static void TestRespawnSchedule() {
    Match m; m.Start(Cfg(Format::TwoTeams, 10, 0, 5), Teams2(), 0);
    m.Tick(Match::kCountdownMs);
    uint32_t t = 10000;
    m.OnDeath(2, 1, t);
    CHECK(m.Tick(t + 4999).respawn.empty());
    auto ev = m.Tick(t + 5000);
    CHECK(ev.respawn.size() == 1 && ev.respawn[0] == 2);
    CHECK(m.Tick(t + 6000).respawn == std::vector<uint8_t>({2}));            // repeats until marked
    m.MarkRespawned(2); CHECK(m.Tick(t + 7000).respawn.empty() && m.Alive(2));
    m.OnDeath(2, 1, t + 8000); m.OnDeath(2, 1, t + 8100);                     // duplicate death report ignored
    CHECK(m.Deaths(2) == 2 && m.Score(0) == 2);
}

static void TestTimeLimitAndSuddenDeath() {
    Match m; m.Start(Cfg(Format::TwoTeams, 10, 60), Teams2(), 0);
    m.Tick(Match::kCountdownMs);
    uint32_t live = Match::kCountdownMs;
    CHECK(m.TimeLeftMs(live + 1000) == 59000);
    m.OnDeath(2, 1, live + 100); m.OnDeath(1, 2, live + 200);                 // 1 : 1
    auto ev = m.Tick(live + 60000);
    CHECK(m.phase() == MatchPhase::SuddenDeath && !ev.ended);
    m.MarkRespawned(1); m.OnDeath(1, 1, live + 61000);                        // suicide breaks the tie for team 1
    CHECK(m.phase() == MatchPhase::Results && m.winner() == 1);
    Match w; w.Start(Cfg(Format::TwoTeams, 10, 30), Teams2(), 0); w.Tick(Match::kCountdownMs);
    w.OnDeath(2, 1, Match::kCountdownMs + 5);
    w.Tick(Match::kCountdownMs + 30000);
    CHECK(w.phase() == MatchPhase::Results && w.winner() == 0);               // leader at time-out wins
    Match u; u.Start(Cfg(Format::TwoTeams, 10, 0), Teams2(), 0); u.Tick(Match::kCountdownMs);
    CHECK(u.TimeLeftMs(Match::kCountdownMs + 999999) == 0 && u.Tick(Match::kCountdownMs + 999999).ended == false);
}

static void TestFreeForAll() {
    Match m; m.Start(Cfg(Format::FreeForAll, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.ScoreKeyOf(2) == 2);
    m.OnDeath(2, 3, t + 1); m.OnDeath(1, 1, t + 2);
    CHECK(m.Score(3) == 1 && m.Score(1) == -1 && m.phase() == MatchPhase::Live);
    m.MarkRespawned(2); m.OnDeath(2, 3, t + 3);
    CHECK(m.phase() == MatchPhase::Results && m.winner() == 3);
}

// Carnage (match/hsm_scenarios.h): computer fighters in a free-for-all. Points move between players only; the bots take part in
// the fight (a player they kill is dead and respawns) but never score, never lose a point and never lead.
static void TestCarnageBots() {
    const uint8_t bot = 40, bot2 = 41;
    {
        Match m; m.Start(Cfg(Format::FreeForAll, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
        m.Tick(Match::kCountdownMs);
        const uint32_t t = Match::kCountdownMs;
        m.AddFighter({bot, kBotTeam, false}); m.AddFighter({bot2, kBotTeam, false});
        m.OnDeath(bot, 1, t + 1);                                              // a player fells a bot: no point, no kill on the board
        CHECK(m.Score(1) == 0 && m.Kills(1) == 0 && !m.Alive(bot) && m.phase() == MatchPhase::Live);
        for (int i = 0; i < 5; ++i) { m.OnDeath(2, bot2, t + 2 + uint32_t(i)); m.MarkRespawned(2); }   // a bot fells a player, five times
        CHECK(m.Score(bot2) == 0 && m.Score(2) == 0 && m.Deaths(2) == 5 && m.Kills(bot2) == 0 && m.phase() == MatchPhase::Live);
        m.OnDeath(bot2, bot2, t + 10);                                          // a bot falls by itself: nothing
        CHECK(m.Score(bot2) == 0 && m.phase() == MatchPhase::Live);
        m.OnDeath(1, 1, t + 11);                                                // a player's own fall still costs the point
        CHECK(m.Score(1) == -1);
        m.MarkRespawned(1); m.OnDeath(2, 1, t + 12);                            // players against each other still score
        CHECK(m.Score(1) == 0 && m.Kills(1) == 1);
        m.MarkRespawned(2); m.OnDeath(1, 2, t + 13); m.MarkRespawned(1); m.OnDeath(1, 2, t + 14);
        CHECK(m.Score(2) == 2 && m.phase() == MatchPhase::Results && m.winner() == 2);   // the limit is reached by players
        CHECK(m.StaleBotCorpses(t + 1 + Match::kCorpseMs, Match::kCorpseMs).size() == 1);
    }
    {   // The clock: two players level below the bots' 0 do not hand the match to a bot.
        Match m; m.Start(Cfg(Format::FreeForAll, 5, 10), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
        m.Tick(Match::kCountdownMs);
        const uint32_t t = Match::kCountdownMs;
        m.AddFighter({bot, kBotTeam, false});
        m.OnDeath(1, 1, t + 1); m.OnDeath(2, 2, t + 2); m.MarkRespawned(1); m.MarkRespawned(2);
        m.Tick(t + 10000);
        CHECK(m.phase() == MatchPhase::SuddenDeath && m.winner() == Match::kNoWinner);
        m.OnDeath(2, 1, t + 10001);                                             // the next kill decides it, for a player
        CHECK(m.phase() == MatchPhase::Results && m.winner() == 1);
    }
    {   // Two deaths in one tick at the limit: a bot's kill does not count in the second.
        Match m; m.Start(Cfg(Format::FreeForAll, 1), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
        m.Tick(Match::kCountdownMs);
        const uint32_t t = Match::kCountdownMs;
        m.AddFighter({bot, kBotTeam, false});
        m.OnDeath(2, 1, t + 1);
        CHECK(m.phase() == MatchPhase::Results && m.winner() == 1);
        m.OnDeath(3, bot, t + 1);
        CHECK(m.phase() == MatchPhase::Results && m.winner() == 1 && m.Score(bot) == 0 && m.Deaths(3) == 1);
        m.OnDeath(bot, 1, t + 1);                                               // and a bot's fall gives the winner nothing more
        CHECK(m.phase() == MatchPhase::Results && m.winner() == 1 && m.Score(1) == 1);
    }
}

// Spec revision (V2-P3B, user answers): players-vs-bots is now Survival - endless waves scored by waves cleared,
// no timed respawns (downed players return when their team clears a wave), the run ends when every player is down.
static std::vector<FighterInfo> Two() { return {{1, kHumanTeam, true}, {2, kHumanTeam, true}}; }
static Match LiveSurvival(Format f, uint32_t& t) {
    MatchConfig c = Cfg(f, 10); c.tier = 2;
    Match m; m.Start(c, Two(), 0);
    auto ev = m.Tick(Match::kCountdownMs);
    CHECK(ev.live && ev.waveStarted && m.wave() == 0);
    t = Match::kCountdownMs;
    return m;
}

static void TestSurvivalWaves() {
    uint32_t t = 0;
    Match m = LiveSurvival(Format::PlayersVsBots, t);
    Wave w0 = WaveFor(Format::PlayersVsBots, 0, 2, 2);
    CHECK(m.botsLeft() == w0.count);
    auto ev = m.Tick(t + 1);
    CHECK(ev.spawnBots == 1 && ev.botRank == w0.rank);                          // one bot per tick (TestWavePacing)
    for (int i = 0; i < w0.count; ++i) {
        if (i) CHECK(m.Tick(t + 1).spawnBots == 1);
        m.AddFighter({uint8_t(7 + i), kBotTeam, false});
    }
    CHECK(m.Tick(t + 2).spawnBots == 0 && m.botsLeft() == w0.count);              // all spawned, all alive
    m.OnDeath(1, 7, t + 3);                                                     // a player goes down: stays down
    CHECK(m.Tick(t + 3 + 60000).respawn.empty());
    for (int i = 0; i < w0.count - 1; ++i) m.OnDeath(uint8_t(7 + i), 2, t + 10);
    CHECK(m.Kills(2) == w0.count - 1 && m.Score(kHumanTeam) == 0);              // kills credited, not scored
    m.OnDeath(uint8_t(7 + w0.count - 1), 2, t + 20);                            // last bot: wave cleared
    ev = m.Tick(t + 21);
    CHECK(ev.waveCleared && ev.respawn == std::vector<uint8_t>({1}) && m.Score(kHumanTeam) == 1 && m.wave() == 1);
    m.MarkRespawned(1);
    CHECK(m.Tick(t + 22).spawnBots == 0);                                       // break: nothing spawns
    ev = m.Tick(t + 21 + Match::kWaveBreakMs);
    CHECK(ev.waveStarted && m.botsLeft() == WaveFor(Format::PlayersVsBots, 1, 2, 2).count);
    auto stale = m.StaleBotCorpses(t + 20 + Match::kCorpseMs, Match::kCorpseMs);
    CHECK(stale.size() == size_t(w0.count));
    CHECK(m.StaleBotCorpses(t + 19 + Match::kCorpseMs, Match::kCorpseMs).size() == size_t(w0.count - 1));
    m.OnDeath(1, 0, t + 30000); m.OnDeath(2, 0, t + 30001);                     // everyone down: run over
    CHECK(m.phase() == MatchPhase::Results && m.winner() == kBotTeam);
}

// Progression's optional One life rule leaves a fallen human out of the later waves/round travel. A second death still
// ends the run cleanly when every human is out, and a new Match can seed an earlier round's elimination before spawning.
static void TestProgressionOneLife() {
    MatchConfig c = Cfg(Format::PlayersVsBots, 100);
    c.progressionOneLife = true;
    Match m; m.Start(c, Two(), 0);
    CHECK(m.Tick(Match::kCountdownMs).waveStarted);
    const uint32_t live = Match::kCountdownMs;
    const Wave w0 = WaveFor(Format::PlayersVsBots, 0, 2, c.tier);
    for (int i = 0; i < w0.count; ++i) {
        CHECK(m.Tick(live + 1).spawnBots == 1);
        m.AddFighter({uint8_t(7 + i), kBotTeam, false});
    }
    CHECK(m.Tick(live + 2).spawnBots == 0);
    m.OnDeath(1, 7, live + 1);
    CHECK(m.OneLifeEliminated(1) && !m.Alive(1));
    CHECK(m.Tick(live + 60000).respawn.empty());
    m.OnDeath(7, 2, live + 2); m.OnDeath(8, 2, live + 2);                // the wave clears; the eliminated human stays out
    const Match::Events wave = m.Tick(live + 3);
    CHECK(wave.waveCleared && wave.respawn.empty());
    m.OnDeath(2, 0, live + 4);
    CHECK(m.phase() == MatchPhase::Results && m.winner() == kBotTeam);   // everyone dead: no stalled next round

    Match next;
    next.Start(c, Two(), 0);
    CHECK(next.MarkOneLifeEliminated(1) && next.OneLifeEliminated(1) && !next.Alive(1));
    CHECK(next.MarkOneLifeEliminated(1) && !next.Alive(1));              // idempotent state, still no revival
    CHECK(!next.MarkOneLifeEliminated(7));                               // bots and unknown entities are not human lives
    MatchConfig zombie = Cfg(Format::Zombies, 10); zombie.progressionOneLife = true;
    Match z; z.Start(zombie, Two(), 0);
    CHECK(!z.MarkOneLifeEliminated(1) && !z.OneLifeEliminated(1));        // One life is scoped to Progression's PvB format
}

// Zombies: one zombie alive per player (the host's own fighter too), at least one; a dead one makes room.
static void TestSurvivalAliveCap() {
    uint32_t t = 0;
    Match m = LiveSurvival(Format::Zombies, t);
    CHECK(m.MaxBotsAlive() == 1);                                               // no player counted yet: one
    m.SetPlayers(2); CHECK(m.MaxBotsAlive() == 2);
    m.SetPlayers(50); CHECK(m.MaxBotsAlive() == Match::kMaxBotsAlive);
    m.SetPlayers(1);
    Wave w = WaveFor(Format::Zombies, 0, 2, 2);
    CHECK(w.count >= 3);
    CHECK(m.Tick(t + 1).spawnBots == 1);
    m.AddFighter({7, kBotTeam, false});
    CHECK(m.Tick(t + 2).spawnBots == 0);                                        // one player: one zombie at a time
    m.SetPlayers(2);                                                            // a second player joins
    CHECK(m.Tick(t + 3).spawnBots == 1);
    m.AddFighter({8, kBotTeam, false});
    CHECK(m.Tick(t + 4).spawnBots == 0);
    m.OnDeath(7, 1, t + 5); m.RemoveFighter(7);                                 // one dies and is cleaned up
    CHECK(m.Tick(t + 6).spawnBots == 1);                                        // refill from the wave's remainder
    CHECK(m.Score(kHumanTeam) == 0 && m.botsLeft() == w.count - 1);
    m.OnDeath(1, 8, t + 7);
    CHECK(m.Tick(t + 8).respawn.empty());                                       // no timed respawns
    m.SetPlayers(1);
    CHECK(m.Tick(t + 9).spawnBots == 0);                                        // a player left: no more until one dies
    uint32_t s = 0;
    Match v = LiveSurvival(Format::PlayersVsBots, s);
    v.SetPlayers(1);
    CHECK(v.MaxBotsAlive() == Match::kMaxBotsAlive);                            // Survival keeps its own cap
}

// #4502: the host's max_bots_alive lowers the cap for every bot format; the wave's other bots wait for a death.
static void TestHostBotCap() {
    MatchConfig c = Cfg(Format::PlayersVsBots, 10); c.tier = 2; c.maxBotsAlive = 1;
    Match m; m.Start(c, Two(), 0);
    CHECK(m.Tick(Match::kCountdownMs).waveStarted && m.MaxBotsAlive() == 1);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.Tick(t + 1).spawnBots == 1);
    m.AddFighter({16, kBotTeam, false});
    CHECK(m.Tick(t + 2).spawnBots == 0 && m.botsLeft() == WaveFor(Format::PlayersVsBots, 0, 2, 2).count);   // one alive: the rest wait
    m.OnDeath(16, 0, t + 3);
    CHECK(m.Tick(t + 4).spawnBots == 1);                                        // it fell: the next one comes
    MatchConfig z = Cfg(Format::Zombies, 10); z.maxBotsAlive = 3;
    Match zm; zm.Start(z, Two(), 0);
    zm.SetPlayers(8); CHECK(zm.MaxBotsAlive() == 3);                             // the host's cap under one per player
    zm.SetPlayers(2); CHECK(zm.MaxBotsAlive() == 2);
    MatchConfig big = c; big.maxBotsAlive = 200;
    Match b; b.Start(big, Two(), 0); CHECK(b.MaxBotsAlive() == Match::kMaxBotsAlive);   // never above the entity range
    MatchConfig none = c; none.maxBotsAlive = 0;
    Match n; n.Start(none, Two(), 0); CHECK(n.MaxBotsAlive() == Match::kMaxBotsAlive);  // 0: the format's own
}

// A wave spawns one bot per Tick (the host ticks once a frame): test 5 spawned a whole Abyss horde in one frame and the
// frame took seconds. The alive cap and the wave count still hold; a bot that died makes room for the next one.
static void TestWavePacing() {
    uint32_t t = 0;
    Match m = LiveSurvival(Format::Zombies, t);
    const int cap = 3;
    m.SetPlayers(cap);
    Wave w = WaveFor(Format::Zombies, 0, 2, 2);
    CHECK(w.count >= cap + 2);
    for (int i = 0; i < cap; ++i) {
        auto ev = m.Tick(t + 1 + uint32_t(i));
        CHECK(ev.spawnBots == 1 && ev.botRank == w.rank);
        if (i < cap - 1) m.AddFighter({uint8_t(7 + i), kBotTeam, false});
    }
    CHECK(m.Tick(t + 19).spawnBots == 0);                                       // a requested bot not added yet counts
    m.AddFighter({uint8_t(7 + cap - 1), kBotTeam, false});     // against the alive cap
    CHECK(m.Tick(t + 20).spawnBots == 0 && m.botsLeft() == w.count);            // at the alive cap
    m.OnDeath(7, 1, t + 21); m.OnDeath(8, 1, t + 21);                           // two die at once: refilled one at a time
    CHECK(m.Tick(t + 22).spawnBots == 1);
    m.AddFighter({17, kBotTeam, false});
    CHECK(m.Tick(t + 23).spawnBots == 1);
    m.AddFighter({18, kBotTeam, false});
    CHECK(m.Tick(t + 24).spawnBots == 0 && m.botsLeft() == w.count - 2);
    Match f = LiveSurvival(Format::PlayersVsBots, t);
    Wave w0 = WaveFor(Format::PlayersVsBots, 0, 2, 2);
    CHECK(w0.count == 2);
    CHECK(f.Tick(t + 1).spawnBots == 1);                                        // not yet added: the next tick asks for
    CHECK(f.Tick(t + 2).spawnBots == 1);                                        // the next bot of the wave
    CHECK(f.Tick(t + 3).spawnBots == 0 && f.botsLeft() == w0.count);            // the wave is all requested
    f.SpawnFailed(1);                                                           // one could not be spawned: back to the wave
    CHECK(f.Tick(t + 4).spawnBots == 1);

    // Fighters that are not the wave's own (the Abyss's souls, #6029): the host gives every request back, so none of them uses
    // the wave up and a moment with nobody standing clears nothing.
    Match a = LiveSurvival(Format::PlayersVsBots, t);
    for (uint32_t k = 1; k <= 40; ++k) {
        const Match::Events ev = a.Tick(t + k);
        CHECK(!ev.waveCleared && a.wave() == 0);
        a.SpawnFailed(ev.spawnBots);
        const uint8_t soul = uint8_t(20 + k);
        a.AddFighter({soul, kBotTeam, false});
        a.OnDeath(soul, 0, t + k);
    }
}

static void TestWaves() {
    Wave s0 = WaveFor(Format::PlayersVsBots, 0, 2, 2), s3 = WaveFor(Format::PlayersVsBots, 3, 2, 2);
    CHECK(s0.count == 2 && s0.rank == 2 && s3.count == 5 && s3.rank == 3);      // humans + wave; tier + wave/2
    Wave z0 = WaveFor(Format::Zombies, 0, 2, 0), z6 = WaveFor(Format::Zombies, 6, 2, 0);
    CHECK(z0.count == 6 && z6.count == 18 && z0.rank == 0 && z6.rank == 2);    // 3 per human + 2 per wave; tier + wave/3
    CHECK(WaveFor(Format::PlayersVsBots, 100, 6, 7).rank == 7 && WaveFor(Format::PlayersVsBots, 100, 6, 7).count == 30);
    CHECK(WaveFor(Format::Zombies, 100, 6, 0).count == 40 && WaveFor(Format::PlayersVsBots, 0, 0, 0).count == 1);
}

// Spec revision (rounds plan 1.1): the gap between Duel rounds is the lobby's respawn delay (default 5 s), not a fixed
// 4 s, so the host controls it and the HUD counts it down (RoundGapLeftMs). round() numbers the rounds.
static void TestDuelRounds() {
    MatchConfig c = Cfg(Format::Duel, 2);                                       // respawn delay 5 s: the gap
    Match m; m.Start(c, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    CHECK(m.round() == 1 && m.RoundGapLeftMs(0) == 0 && m.roundWinner() == 0);
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.round() == 1 && m.RoundGapLeftMs(t + 1) == 0);                      // no gap while the round is fought
    m.OnDeath(2, 0, t + 1);                                                     // fell off / bled out: round still goes to 1
    CHECK(m.Score(1) == 1 && m.phase() == MatchPhase::Live && m.roundWinner() == 1);
    CHECK(m.RoundGapLeftMs(t + 1) == 5000 && m.RoundGapLeftMs(t + 2001) == 3000 && m.RoundGapLeftMs(t + 5000) == 1);
    CHECK(m.RoundGapLeftMs(t + 5001) == 0);
    m.OnDeath(1, 0, t + 2);                                                     // round already decided: no point
    CHECK(m.Score(2) == 0 && m.roundWinner() == 1);                             // still player 1's round, though down
    CHECK(m.Tick(t + 1 + 5000 - 1).respawn.empty() && m.round() == 1);
    auto ev = m.Tick(t + 1 + 5000);
    CHECK(ev.roundReset && ev.respawn == std::vector<uint8_t>({1, 2}) && m.Alive(1) && m.Alive(2));
    CHECK(m.round() == 2 && m.RoundGapLeftMs(t + 5001) == 0 && m.roundWinner() == 0);
    ev = m.Tick(t + 5002);
    CHECK(!ev.roundReset && ev.respawn.empty() && m.round() == 2);              // one reset, one round
    m.OnDeath(1, 2, t + 10000);                                                 // second round to player 2
    CHECK(m.Score(2) == 1 && m.Kills(2) == 1 && m.roundWinner() == 2 && m.round() == 2);
    CHECK(m.Tick(t + 10000 + 60000).respawn.empty() == false);                  // only the round reset revives
    CHECK(m.round() == 3);
    m.OnDeath(2, 1, t + 80000);
    CHECK(m.phase() == MatchPhase::Results && m.winner() == 1);
    CHECK(m.RoundGapLeftMs(t + 80000) == 0 && m.round() == 3);                  // the deciding round has no gap
    CHECK(!m.Tick(t + 80000 + 5000).roundReset && m.round() == 3);
    ev = m.Tick(t + 80000 + Match::kResultsMs);
    CHECK(ev.rematch && m.round() == 1 && m.roundWinner() == 0);                // the rematch starts at round 1
    Match slow; slow.Start(Cfg(Format::Duel, 3, 0, 7), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    slow.Tick(Match::kCountdownMs);
    slow.OnDeath(2, 1, t + 100);
    CHECK(slow.RoundGapLeftMs(t + 100) == 7000);                                // a 7 s respawn delay is a 7 s gap
    CHECK(slow.Tick(t + 100 + 6999).respawn.empty() && slow.Tick(t + 100 + 7000).roundReset);
    Match three; three.Start(Cfg(Format::Duel, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    three.Tick(Match::kCountdownMs);
    three.OnDeath(1, 2, t + 1); CHECK(three.Score(2) == 0 && three.Score(3) == 0);  // two still standing
    CHECK(three.RoundGapLeftMs(t + 1) == 0 && three.roundWinner() == 0);
    three.OnDeath(3, 2, t + 2); CHECK(three.Score(2) == 1 && three.roundWinner() == 2);   // last one standing
    Match solo; solo.Start(Cfg(Format::Duel, 3), {{1, kNoTeam, true}}, 0);
    solo.Tick(Match::kCountdownMs);
    solo.OnDeath(1, 0, t + 1);                                                  // nobody standing: a drawn round
    CHECK(solo.roundWinner() == 0 && solo.RoundGapLeftMs(t + 1) == 5000 && solo.Score(1) == 0);
    Match ffa; ffa.Start(Cfg(Format::FreeForAll, 5), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    CHECK(ffa.round() == 0);                                                    // rounds are Duel's
    ffa.Tick(Match::kCountdownMs); ffa.OnDeath(2, 1, t + 1);
    CHECK(ffa.round() == 0 && ffa.RoundGapLeftMs(t + 2) == 0 && ffa.roundWinner() == 0);
}

// Hold G to give up (2026-10-25 request): a Duel round can be conceded; it scores as the forfeiter falling, without a
// kill for the opponent, and only while the round is being fought.
static void TestDuelForfeit() {
    Match m; m.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    CHECK(!m.Forfeit(1, 100) && m.Alive(1));                                    // countdown: nothing to give up
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(!m.Forfeit(9, t + 1));                                                // not in the match
    CHECK(m.Forfeit(1, t + 1));
    CHECK(!m.Alive(1) && m.Score(2) == 1 && m.Kills(2) == 0 && m.roundWinner() == 2 && m.RoundGapLeftMs(t + 1) == 5000);
    CHECK(m.Deaths(1) == 1 && m.phase() == MatchPhase::Live);
    CHECK(!m.Forfeit(2, t + 2) && m.Alive(2) && m.Score(1) == 0);               // round gap: already decided
    auto ev = m.Tick(t + 1 + 5000);
    CHECK(ev.roundReset && ev.respawn == std::vector<uint8_t>({1, 2}) && m.Alive(1));   // the forfeiter comes back
    CHECK(m.Forfeit(1, t + 6000) && m.phase() == MatchPhase::Results && m.winner() == 2);   // and can concede the match
    CHECK(!m.Forfeit(2, t + 6001));                                             // results: no round to give up
    Match three; three.Start(Cfg(Format::Duel, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    three.Tick(Match::kCountdownMs);
    CHECK(three.Forfeit(3, t + 1) && three.roundWinner() == 0);                 // two still standing: the round goes on
    CHECK(!three.Forfeit(3, t + 2));                                            // already out of this round
    CHECK(three.Forfeit(2, t + 3) && three.roundWinner() == 1 && three.Score(1) == 1);
    Match ffa; ffa.Start(Cfg(Format::FreeForAll, 5), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    ffa.Tick(Match::kCountdownMs);
    CHECK(!ffa.Forfeit(1, t + 1) && ffa.Alive(1) && ffa.Score(1) == 0 && ffa.Score(2) == 0);   // Duel only
}

static void TestGiveUpHold() {
    GiveUpHold h;
    CHECK(!h.Update(false, 0) && h.progress() == 0.0f);
    CHECK(!h.Update(true, 1000) && h.progress() == 0.0f);                       // the hold starts
    CHECK(!h.Update(true, 1750) && h.progress() > 0.49f && h.progress() < 0.51f);
    CHECK(!h.Update(true, 1000 + GiveUpHold::kHoldMs - 1) && h.progress() < 1.0f);
    CHECK(h.Update(true, 1000 + GiveUpHold::kHoldMs));                          // fires once at the full hold
    CHECK(h.progress() == 0.0f);
    CHECK(!h.Update(true, 5000) && !h.Update(true, 9000) && h.progress() == 0.0f);   // keeps holding: no repeat
    CHECK(!h.Update(false, 9001));
    CHECK(!h.Update(true, 9002) && !h.Update(true, 9002 + GiveUpHold::kHoldMs - 1));
    CHECK(!h.Update(false, 9002 + GiveUpHold::kHoldMs) && h.progress() == 0.0f);   // let go just short: cancelled
    CHECK(!h.Update(true, 20000) && h.Update(true, 20000 + GiveUpHold::kHoldMs + 500));   // a late frame still fires
    GiveUpHold w;
    CHECK(!w.Update(true, 0xFFFFFF00u) && w.Update(true, 0xFFFFFF00u + GiveUpHold::kHoldMs));   // clock wrap
}

static void TestLoadoutsAhead() {
    MatchConfig c = Cfg(Format::Duel, 2); c.gear = Gear::RandomTier;
    Match m; m.Start(c, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    CHECK(m.LoadoutsAhead() == 0);                                              // countdown
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.LoadoutsAhead() == 0);                                              // fighting: never
    m.OnDeath(1, 2, t + 1);
    CHECK(m.LoadoutsAhead() == 2);                                              // the round gap: both come back
    m.Tick(t + 1 + 5000);
    CHECK(m.LoadoutsAhead() == 0);
    m.OnDeath(1, 2, t + 6000);
    CHECK(m.phase() == MatchPhase::Results && m.LoadoutsAhead() == 2);          // the rematch regears everyone
    MatchConfig mc = c; mc.gear = Gear::Mirror;
    Match mirror; mirror.Start(mc, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    mirror.Tick(Match::kCountdownMs);
    mirror.OnDeath(2, 1, t + 1);
    CHECK(mirror.LoadoutsAhead() == 1);                                         // one loadout shared by all
    MatchConfig oc = c; oc.gear = Gear::Own;
    Match own; own.Start(oc, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    own.Tick(Match::kCountdownMs);
    own.OnDeath(2, 1, t + 1);
    CHECK(own.LoadoutsAhead() == 0);                                            // own gear: nothing generated
    MatchConfig fc = c; fc.format = Format::FreeForAll;
    Match ffa; ffa.Start(fc, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    ffa.Tick(Match::kCountdownMs);
    ffa.OnDeath(2, 1, t + 1);
    CHECK(ffa.LoadoutsAhead() == 1);                                            // the fallen one's next loadout, while it waits
    ffa.MarkRespawned(2);
    CHECK(ffa.LoadoutsAhead() == 0);                                            // everyone fights: nothing ahead
    MatchConfig fo = fc; fo.gear = Gear::Own;
    Match ffaOwn; ffaOwn.Start(fo, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    ffaOwn.Tick(Match::kCountdownMs);
    ffaOwn.OnDeath(2, 1, t + 1);
    CHECK(ffaOwn.LoadoutsAhead() == 0);                                         // own gear: nothing generated
}

// Host's loadout (#777): everyone in the loadout the host built. It is handed out when everybody starts together (the
// match's start, a rematch) and kept at every other respawn; nothing is rolled, so nothing is made ahead.
static void TestHostKit() {
    CHECK(uint8_t(Gear::HostKit) == 4 && uint8_t(Gear::Crypts) == 5 && kGearCount == 6 && kGearRowCount == 4);
    CHECK(kGearRow[0] == Gear::Own && kGearRow[1] == Gear::RandomTier && kGearRow[2] == Gear::Mirror && kGearRow[3] == Gear::HostKit);
    CHECK(GearRolled(Gear::RandomTier) && GearRolled(Gear::Mirror) && !GearRolled(Gear::Own) && !GearRolled(Gear::HostKit) && !GearRolled(Gear::Fists));
    for (Format f : {Format::FreeForAll, Format::Duel, Format::LastManStanding, Format::TwoTeams, Format::TeamDuel, Format::Tournament, Format::PlayersVsBots}) {
        MatchConfig c = Cfg(f, 3); c.gear = Gear::HostKit;
        CHECK(Sanitize(c).gear == Gear::HostKit && StartLoadoutsAhead(c, 4) == 0 && JoinRegearFor(c) == Regear::None);
    }
    { MatchConfig c = Cfg(Format::Riot, 3); c.gear = Gear::HostKit; CHECK(Sanitize(c).gear == Gear::RandomTier); }   // the roles deal the gear
    MatchConfig c = Cfg(Format::Duel, 2); c.gear = Gear::HostKit;
    Match m; m.Start(c, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    const uint32_t t = Match::kCountdownMs;
    m.Tick(t);
    m.OnDeath(2, 1, t + 1);
    CHECK(m.LoadoutsAhead() == 0);                                              // the round gap: nothing to make
    const auto reset = m.Tick(t + 1 + 5000);
    CHECK(reset.roundReset && reset.regear == Regear::None);                    // the next round: everyone keeps the host's loadout
    m.OnDeath(2, 1, t + 6000);
    CHECK(m.phase() == MatchPhase::Results && m.LoadoutsAhead() == 0);
    const auto again = m.Tick(t + 6000 + Match::kResultsMs);
    CHECK(again.rematch && again.regear == Regear::Shared);                     // the rematch: handed out again (the host may have changed it)
    MatchConfig fc = c; fc.format = Format::FreeForAll;
    Match ffa; ffa.Start(fc, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    ffa.Tick(t);
    ffa.OnDeath(2, 1, t + 1);
    CHECK(ffa.LoadoutsAhead() == 0);                                            // a fallen fighter comes back in the same loadout
}

// The Bodies row (#1410): Own leaves every player's build their own character's, with own loadouts only; the host's
// force_strength=0 still turns the forced build off for every gear.
static void TestBodiesOwn() {
    MatchConfig c;
    CHECK(!c.ownBodies && !BodiesOwn(c) && ForcesBuild(true, c) && !ForcesBuild(false, c));
    c.ownBodies = true;
    CHECK(BodiesOwn(c) && !ForcesBuild(true, c) && !ForcesBuild(false, c));
    for (Gear g : {Gear::RandomTier, Gear::Mirror, Gear::Fists, Gear::HostKit}) {
        MatchConfig o = c; o.gear = g;
        CHECK(!BodiesOwn(o) && ForcesBuild(true, o) && !ForcesBuild(false, o));
    }
    MatchConfig s = c; s.format = Format::Duel;
    CHECK(Sanitize(s).ownBodies && BodiesOwn(Sanitize(s)));                     // Sanitize keeps the choice
    s.format = Format::Riot;
    CHECK(!BodiesOwn(Sanitize(s)));                                             // the roles deal the gear: the tier's build
    MatchConfig k = c; k.gear = Gear::Crypts;                                   // the Crypts: the gathered character's build
    CHECK(BodiesOwn(k) && !ForcesBuild(true, k));
    k.ownBodies = false; CHECK(!BodiesOwn(k) && ForcesBuild(true, k));
}

static void TestStartLoadoutsAhead() {
    MatchConfig c = Cfg(Format::Duel, 2); c.gear = Gear::RandomTier;
    CHECK(StartLoadoutsAhead(c, 2) == 2);                                       // one each, made while they come in
    CHECK(StartLoadoutsAhead(c, 0) == 0);
    MatchConfig mc = c; mc.gear = Gear::Mirror; mc.format = Format::FreeForAll;
    CHECK(StartLoadoutsAhead(mc, 3) == 1);                                      // one shared by all
    CHECK(StartLoadoutsAhead(mc, 0) == 0);                                      // nobody to wear it
    MatchConfig oc = c; oc.gear = Gear::Own;
    CHECK(StartLoadoutsAhead(oc, 2) == 0);                                      // own gear: nothing generated
    MatchConfig bc = c; bc.format = Format::PlayersVsBots;
    CHECK(StartLoadoutsAhead(bc, 2) == 2);                                      // Survival rolls one each at the run's start too
    MatchConfig tc = c; tc.format = Format::TwoTeams;
    CHECK(StartLoadoutsAhead(tc, 4) == 4);
}

static void TestGearPool() {
    const WeaponMask any = 0;
    GearPool p;
    CHECK(p.Wants(4, any, 2) && p.size() == 0 && p.Take(4, any).empty());
    p.Put(4, any, {1});
    p.Put(4, any, {});                                                          // a failed generation
    CHECK(p.size() == 1 && p.Wants(4, any, 2));
    p.Put(4, any, {2});
    CHECK(!p.Wants(4, any, 2) && p.Wants(4, any, 3) && !p.Wants(4, any, 0));
    CHECK(p.Take(4, any) == std::vector<uint8_t>({1}) && p.Take(4, any) == std::vector<uint8_t>({2}) && p.Take(4, any).empty());
    p.Put(4, any, {3});
    CHECK(p.Take(5, any).empty() && p.size() == 0);                             // another tier empties it
    p.Put(5, any, {5});
    CHECK(p.Wants(6, any, 1) && p.size() == 0);
    p.Put(6, any, {6});
    p.Put(7, any, {7});
    CHECK(p.size() == 1 && p.Take(7, any) == std::vector<uint8_t>({7}));
    // Keyed by the weapon mask too: a roll made under one mask is never served under another.
    const WeaponMask pole = WeaponBit(7), swords2 = WeaponBit(2), axes = WeaponMask(WeaponBit(3) | WeaponBit(4) | WeaponBit(5) | WeaponBit(6));
    GearPool w;
    w.Put(3, pole, {9});
    CHECK(w.size() == 1 && !w.Wants(3, pole, 1));
    CHECK(w.Wants(3, swords2, 1) && w.size() == 0);                             // the mask changed: emptied
    w.Put(3, swords2, {8});
    CHECK(w.Take(3, any).empty() && w.size() == 0);
    w.Put(3, axes, {7});
    CHECK(w.Take(3, pole).empty());
    w.Put(3, axes, {6});
    CHECK(w.Take(3, axes) == std::vector<uint8_t>({6}));
    w.Put(3, WeaponMask(pole | swords2), {4});
    CHECK(w.Take(3, WeaponMask(pole | swords2)) == std::vector<uint8_t>({4}));  // a mask of two types is one key
}

// Spec revision (user, 2026-10-25): what clears the dropped weapons and loose armour differs per format. Duel: each new
// round (as before). Free-for-all and teams: each rematch. The bot formats, fought in waves with loot from the fallen
// bots: a minute after each piece was dropped (session/hsm_lease.h IdleDespawnDue, LooseTimer).
static void TestDropClearFor() {
    CHECK(DropClearFor(Format::Duel) == DropClear::EachRound);
    CHECK(DropClearFor(Format::FreeForAll) == DropClear::EachMatch);
    CHECK(DropClearFor(Format::TwoTeams) == DropClear::EachMatch && DropClearFor(Format::ThreeTeams) == DropClear::EachMatch);
    CHECK(DropClearFor(Format::PlayersVsBots) == DropClear::AfterIdle && DropClearFor(Format::Zombies) == DropClear::AfterIdle);
}

// The moment each machine clears: Duel's round moving on from one already seen (the next round, or the rematch's round
// 1); free-for-all and teams' rematch (the results giving way to the next countdown). Never in the bot formats. Another
// format or round 0 forgets what was seen.
static void TestDropClearWatch() {
    const uint8_t live = uint8_t(MatchPhase::Live), results = uint8_t(MatchPhase::Results), countdown = uint8_t(MatchPhase::Countdown);
    DropClearWatch w;
    CHECK(!w.Observe(Format::Duel, live, 1));                                   // the first round seen: nothing before it
    CHECK(!w.Observe(Format::Duel, live, 1));
    CHECK(w.Observe(Format::Duel, live, 2) && !w.Observe(Format::Duel, live, 2));   // once per new round
    CHECK(w.Observe(Format::Duel, live, 3));
    CHECK(w.Observe(Format::Duel, countdown, 1));                               // the rematch
    CHECK(!w.Observe(Format::FreeForAll, live, 0) && !w.Observe(Format::FreeForAll, live, 2));
    CHECK(!w.Observe(Format::Duel, live, 2));                                   // another format forgot the round
    CHECK(!w.Observe(Format::Duel, live, 0) && !w.Observe(Format::Duel, live, 3));   // so does round 0 (no match)
    CHECK(w.Observe(Format::Duel, live, 4));
    DropClearWatch f;
    CHECK(!f.Observe(Format::FreeForAll, countdown, 0) && !f.Observe(Format::FreeForAll, live, 0));   // the first match
    CHECK(!f.Observe(Format::FreeForAll, results, 0) && !f.Observe(Format::FreeForAll, results, 0));
    CHECK(f.Observe(Format::FreeForAll, countdown, 0));                         // the rematch: once
    CHECK(!f.Observe(Format::FreeForAll, countdown, 0) && !f.Observe(Format::FreeForAll, live, 0));
    CHECK(!f.Observe(Format::FreeForAll, results, 0) && f.Observe(Format::FreeForAll, live, 0));   // a rematch seen late
    CHECK(!f.Observe(Format::TwoTeams, live, 0) && !f.Observe(Format::TwoTeams, countdown, 0));     // a new format: first seen
    CHECK(!f.Observe(Format::TwoTeams, results, 0) && !f.Observe(Format::ThreeTeams, countdown, 0));   // and again
    CHECK(!f.Observe(Format::ThreeTeams, results, 0) && f.Observe(Format::ThreeTeams, countdown, 0));
    DropClearWatch b;
    for (Format g : {Format::PlayersVsBots, Format::Zombies}) {
        CHECK(!b.Observe(g, live, 0) && !b.Observe(g, results, 0) && !b.Observe(g, countdown, 0) && !b.Observe(g, live, 0));
    }
}

// The bot formats' break between waves. Survival's is a minute of looting the fallen bots (Zombies keep 10 s). Every
// player may vote to skip it (held G); when all of them have, the next wave starts on the next Tick.
// Progression co-op, test 2026-10-25: both players lay downed but alive with the stock give-up screen suppressed, so
// the fight could never end. Holding G gives the fight up; when every human has, the bots win.
static void TestGiveUpFight() {
    uint32_t t = 0;
    Match m = LiveSurvival(Format::PlayersVsBots, t);
    m.AddFighter({7, kBotTeam, false});
    CHECK(!m.GiveUpFight(7, t + 1) && m.Alive(7));                              // a bot cannot
    CHECK(!m.GiveUpFight(9, t + 1));                                            // not in the match
    CHECK(m.GiveUpFight(1, t + 1) && !m.Alive(1) && m.phase() == MatchPhase::Live);
    CHECK(!m.GiveUpFight(1, t + 2));                                            // already down
    CHECK(m.GiveUpFight(2, t + 3) && m.phase() == MatchPhase::Results && m.winner() == kBotTeam);
    CHECK(!m.GiveUpFight(2, t + 4));                                            // results: nothing to give up
    Match duel; duel.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    duel.Tick(Match::kCountdownMs);
    CHECK(!duel.GiveUpFight(1, Match::kCountdownMs + 1) && duel.Alive(1));      // PvP: Forfeit's rules instead
}

static void TestWaveBreakSkip() {
    CHECK(Match::kWaveBreakMs == 60000 && Match::kZombieBreakMs == 10000);
    uint32_t t = 0;
    Match m = LiveSurvival(Format::PlayersVsBots, t);
    const int n = m.botsLeft();
    CHECK(m.SkipVotesNeeded() == 2 && m.SkipVotes() == 0 && m.BreakLeftMs(t) == 0);
    CHECK(!m.VoteSkip(1, t));                                                  // not in a break: no vote
    for (int i = 0; i < n; ++i) { m.Tick(t + 1); m.AddFighter({uint8_t(7 + i), kBotTeam, false}); }
    for (int i = 0; i < n; ++i) m.OnDeath(uint8_t(7 + i), 1, t + 10);
    CHECK(m.Tick(t + 11).waveCleared && m.BreakLeftMs(t + 11) == Match::kWaveBreakMs);
    CHECK(m.BreakLeftMs(t + 11 + 15000) == Match::kWaveBreakMs - 15000);
    CHECK(m.VoteSkip(1, t + 12) && m.SkipVotes() == 1);
    CHECK(!m.VoteSkip(1, t + 13) && m.SkipVotes() == 1);                         // once per player
    CHECK(!m.VoteSkip(7, t + 13) && !m.VoteSkip(99, t + 13));                    // bots and strangers do not vote
    CHECK(!m.Tick(t + 14).waveStarted);                                          // one of two: the break goes on
    CHECK(m.VoteSkip(2, t + 15) && m.SkipVotes() == 2);
    auto ev = m.Tick(t + 16);
    CHECK(ev.waveStarted && m.SkipVotes() == 0 && m.BreakLeftMs(t + 16) == 0);  // everyone: the next wave now
    CHECK(!m.VoteSkip(1, t + 17));                                              // fighting again
    // A player who left does not hold the break up.
    for (int i = 0; i < m.botsLeft(); ++i) { m.Tick(t + 20); m.AddFighter({uint8_t(30 + i), kBotTeam, false}); }
    for (int i = 0; i < 30; ++i) if (m.Has(uint8_t(30 + i))) m.OnDeath(uint8_t(30 + i), 2, t + 30);
    CHECK(m.Tick(t + 31).waveCleared);
    CHECK(m.VoteSkip(1, t + 32) && !m.Tick(t + 33).waveStarted);
    Match gone = m;                                                            // a leaver still in the roster (Leave, not RemoveFighter)
    gone.Leave(2, t + 33);
    CHECK(gone.SkipVotesNeeded() == 1 && gone.Tick(t + 34).waveStarted);
    m.RemoveFighter(2);
    CHECK(m.SkipVotesNeeded() == 1 && m.Tick(t + 34).waveStarted);
    // Zombies' short break; no votes outside the bot formats.
    uint32_t z = 0;
    Match zm = LiveSurvival(Format::Zombies, z);
    CHECK(zm.BreakLeftMs(z) == 0);
    Match d; d.Start(Cfg(Format::Duel, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0); d.Tick(Match::kCountdownMs);
    CHECK(!d.VoteSkip(1, Match::kCountdownMs + 1) && d.BreakLeftMs(Match::kCountdownMs + 1) == 0);
    Match f; f.Start(Cfg(Format::FreeForAll, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0); f.Tick(Match::kCountdownMs);
    CHECK(!f.VoteSkip(1, Match::kCountdownMs + 1));
}

// Lobby settings: the wave break (bot formats) and the ground-clear timer (free-for-all, teams, Brawl).
static void TestWaveBreakAndClearSettings() {
    MatchConfig c = Cfg(Format::PlayersVsBots, 10);
    CHECK(Sanitize(c).waveBreakS == 0);                                          // default: the format's own
    c.waveBreakS = 30; CHECK(Sanitize(c).waveBreakS == 30);
    c.waveBreakS = 45; CHECK(Sanitize(c).waveBreakS == 0);                       // not an option
    c = Cfg(Format::TwoTeams, 10); c.waveBreakS = 30; c.clearGroundS = 180;
    CHECK(Sanitize(c).waveBreakS == 0 && Sanitize(c).clearGroundS == 180);       // wave break: bot formats only
    c.clearGroundS = 240; CHECK(Sanitize(c).clearGroundS == 0);                  // not a stop
    c = Cfg(Format::Duel, 3); c.clearGroundS = 300; CHECK(Sanitize(c).clearGroundS == 0);
    c = Cfg(Format::Zombies, 10); c.clearGroundS = 300; CHECK(Sanitize(c).clearGroundS == 0);
    c = Cfg(Format::FreeForAll, 5); c.gear = Gear::Fists; c.clearGroundS = 120; CHECK(Sanitize(c).clearGroundS == 120);   // Brawl
    // Clear ground (the owner's third default): every 30 s, 1, 2, 3, 5 or 10 min, no Off. 2 min is the lobby's start; the struct's 0 is "never"
    // for the matches that have no lobby. Every stop survives Sanitize in the formats that have the row, and only there.
    CHECK(kClearGroundDefaultS == 120 && ValidClearGroundS(kClearGroundDefaultS) && MatchConfig{}.clearGroundS == 0);
    {
        const uint16_t stops[6] = {30, 60, 120, 180, 300, 600};
        for (size_t i = 0; i < 6; ++i) CHECK(kClearGroundOptionsS[i] == stops[i] && ValidClearGroundS(stops[i]));
        for (uint16_t bad : {1, 29, 31, 45, 90, 121, 240, 599, 601, 3600, 65535}) CHECK(!ValidClearGroundS(bad));
        CHECK(ValidClearGroundS(0));
        for (int f = 0; f < kFormatCount; ++f) {
            const Format fmt = Format(f);
            if (fmt == Format::ThreeTeams || fmt == Format::CaptureTheFlag) continue;   // Sanitize rewrites these two
            for (uint16_t s : stops) {
                c = Cfg(fmt, 5); c.clearGroundS = s;
                CHECK(Sanitize(c).clearGroundS == (ClearGroundApplies(Sanitize(c).format) ? s : 0));
            }
        }
        CHECK(ClearGroundApplies(Format::FreeForAll) && ClearGroundApplies(Format::TwoTeams) && !ClearGroundApplies(Format::Duel) && !ClearGroundApplies(Format::Zombies));
        CHECK(!ClearGroundApplies(Format::PlayersVsBots) && !ClearGroundApplies(Format::Infection) && !ClearGroundApplies(Format::LastManStanding));
    }
    // The wire still carries whole minutes (0, 2, 3, 5: ValidClearGroundMin), whatever the seconds: no wire change, so no revision.
    CHECK(ClearGroundWireMin(0) == 0 && ClearGroundWireMin(30) == 2 && ClearGroundWireMin(60) == 2 && ClearGroundWireMin(120) == 2);
    CHECK(ClearGroundWireMin(180) == 3 && ClearGroundWireMin(300) == 5 && ClearGroundWireMin(600) == 5);
    for (uint16_t s : {0, 30, 60, 120, 180, 300, 600}) CHECK(ValidClearGroundMin(ClearGroundWireMin(s)) && (s == 0) == (ClearGroundWireMin(s) == 0));
    // An older host's hsm_clr (whole minutes; 0 = off) reads as seconds; its 2, 3 and 5 min are stops of the new row; hsm_clrs wins.
    CHECK(ClearGroundFromKeys(false, 0, 0) == 0 && ClearGroundFromKeys(false, 0, 2) == 120 && ClearGroundFromKeys(false, 0, 3) == 180 && ClearGroundFromKeys(false, 0, 5) == 300);
    CHECK(ClearGroundFromKeys(true, 30, 5) == 30 && ClearGroundFromKeys(true, 600, 0) == 600 && ClearGroundFromKeys(true, 0, 2) == 0);
    CHECK(ClearGroundFromKeys(true, -5, 2) == 0 && ClearGroundFromKeys(true, 999999, 2) == 65535 && ClearGroundFromKeys(false, 0, -3) == 0 && ClearGroundFromKeys(false, 0, 5000) == 60000);
    for (int m : {0, 2, 3, 5}) CHECK(ValidClearGroundS(ClearGroundFromKeys(false, 0, m)));
    CHECK(!ValidClearGroundS(ClearGroundFromKeys(false, 0, 4)) && ValidClearGroundS(ClearGroundFromKeys(false, 0, 1)));   // 4 min was no stop: Sanitize reads it as never
    // The break the match runs: 60 s Survival, 10 s Zombies, or the pick.
    for (Format f : {Format::PlayersVsBots, Format::Zombies}) {
        for (uint16_t s : {0, 10, 30, 60, 120}) {
            MatchConfig b = Cfg(f, 10); b.tier = 2; b.waveBreakS = s;
            Match m; m.Start(Sanitize(b), Two(), 0);
            m.Tick(Match::kCountdownMs);
            const uint32_t t = Match::kCountdownMs;
            for (uint8_t e = 7; m.botsLeft() > 0 && e < 200; ++e) { m.Tick(t + 1); m.AddFighter({e, kBotTeam, false}); m.OnDeath(e, 1, t + 10); }
            CHECK(m.Tick(t + 11).waveCleared);
            const uint32_t want = s ? s * 1000u : f == Format::Zombies ? Match::kZombieBreakMs : Match::kWaveBreakMs;
            CHECK(m.BreakLeftMs(t + 11) == want);
        }
    }
}

// A fallen Survival bot sheds a couple of armour pieces (LootPicks: which of its worn pieces), besides its weapons.
static void TestLootPicks() {
    CHECK(kLootArmorPieces == 2 && Match::kLootDelayMs == 2000);
    CHECK(LootPicks(0, 2, 5).empty());
    CHECK(LootPicks(1, 2, 5) == std::vector<size_t>({0}));
    for (uint32_t seed = 0; seed < 64; ++seed) {
        std::vector<size_t> p = LootPicks(7, 2, seed);
        CHECK(p.size() == 2 && p[0] < 7 && p[1] < 7 && p[0] != p[1]);
        CHECK(LootPicks(7, 2, seed) == p);                                      // the same seed, the same picks
    }
    std::set<size_t> firsts;
    for (uint32_t seed = 0; seed < 64; ++seed) firsts.insert(LootPicks(7, 2, seed)[0]);
    CHECK(firsts.size() >= 5);                                                  // not always the same piece
    CHECK(LootPicks(3, 5, 1).size() == 3);
}

// Sudden death ends on the next deciding event, as the HUD says (NEXT ROUND WINS, NEXT POINT WINS): in Duel the next
// round that leaves one leader, in the bot formats the next wave cleared. Neither waits for the score limit.
static void TestSuddenDeathEnds() {
    Match d; d.Start(Cfg(Format::Duel, 5, 60), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    d.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    d.OnDeath(2, 1, t + 100); d.OnDeath(3, 1, t + 200);                     // round 1 to fighter 1
    CHECK(d.Tick(t + 200 + 5000).roundReset);
    d.OnDeath(1, 2, t + 6000); d.OnDeath(3, 2, t + 6100);                   // round 2 to fighter 2: 1 : 1 : 0
    CHECK(d.Tick(t + 6100 + 5000).roundReset && d.round() == 3);
    auto ev = d.Tick(t + 60000);
    CHECK(d.phase() == MatchPhase::SuddenDeath && !ev.ended);                 // tied at the time limit
    d.OnDeath(1, 3, t + 61000); d.OnDeath(2, 3, t + 61100);                 // round 3 to fighter 3: 1 : 1 : 1, still tied
    CHECK(d.phase() == MatchPhase::SuddenDeath && d.Score(3) == 1 && d.RoundGapLeftMs(t + 61100) == 5000);
    CHECK(d.Tick(t + 61100 + 5000).roundReset && d.round() == 4);
    d.OnDeath(2, 1, t + 70000);
    CHECK(d.phase() == MatchPhase::SuddenDeath);                              // two still standing: no round yet
    d.OnDeath(3, 1, t + 70100);                                              // round 4 to fighter 1: 2 : 1 : 1
    CHECK(d.phase() == MatchPhase::Results && d.winner() == 1 && d.Score(1) == 2);   // far from the limit of 5
    CHECK(d.RoundGapLeftMs(t + 70100) == 0 && !d.Tick(t + 70100 + 5000).roundReset);
    Match two; two.Start(Cfg(Format::Duel, 5, 30), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    two.Tick(t);
    two.OnDeath(2, 1, t + 100);
    CHECK(two.phase() == MatchPhase::Live && two.Score(1) == 1);             // before the limit a round is just a round
    CHECK(two.Tick(t + 100 + 5000).roundReset);
    two.OnDeath(1, 2, t + 6000); two.Tick(t + 6000 + 5000);
    two.Tick(t + 30000);
    CHECK(two.phase() == MatchPhase::SuddenDeath);
    two.OnDeath(1, 2, t + 31000);
    CHECK(two.phase() == MatchPhase::Results && two.winner() == 2 && two.Score(2) == 2);

    MatchConfig c = Cfg(Format::PlayersVsBots, 10, 60); c.tier = 2;
    Match b; b.Start(c, Two(), 0);
    b.Tick(t);
    Wave w0 = WaveFor(Format::PlayersVsBots, 0, 2, 2);
    for (int i = 0; i < w0.count; ++i) { b.Tick(t + 1); b.AddFighter({uint8_t(7 + i), kBotTeam, false}); }
    ev = b.Tick(t + 60000);
    CHECK(b.phase() == MatchPhase::SuddenDeath && !ev.ended);                 // no wave cleared by the time limit
    b.OnDeath(1, 7, t + 60001);
    CHECK(b.phase() == MatchPhase::SuddenDeath);                              // one player down, one still up
    for (int i = 0; i < w0.count - 1; ++i) b.OnDeath(uint8_t(7 + i), 2, t + 60010);
    CHECK(!b.Tick(t + 60011).ended && b.phase() == MatchPhase::SuddenDeath);  // a bot still up
    b.OnDeath(uint8_t(7 + w0.count - 1), 2, t + 60020);
    ev = b.Tick(t + 60021);
    CHECK(ev.waveCleared && ev.ended && b.phase() == MatchPhase::Results && b.winner() == kHumanTeam);
    CHECK(ev.respawn.empty() && ev.regear == Regear::None && b.Score(kHumanTeam) == 1);   // over: nobody returns
    CHECK(!b.Tick(t + 60022).ended);                                          // reported once
    Match held; held.Start(c, Two(), 0);
    held.Tick(t);
    for (int i = 0; i < w0.count; ++i) { held.Tick(t + 1); held.AddFighter({uint8_t(7 + i), kBotTeam, false}); }
    for (int i = 0; i < w0.count; ++i) held.OnDeath(uint8_t(7 + i), 1, t + 10);
    ev = held.Tick(t + 11);
    CHECK(ev.waveCleared && !ev.ended && held.phase() == MatchPhase::Live);   // before the limit a wave is just a wave
    held.Tick(t + 60000);
    CHECK(held.phase() == MatchPhase::Results && held.winner() == kHumanTeam); // a wave cleared by the limit: players win
    Match lost; lost.Start(c, Two(), 0);
    lost.Tick(t); lost.Tick(t + 60000);
    CHECK(lost.phase() == MatchPhase::SuddenDeath);
    lost.OnDeath(1, 0, t + 60100); lost.OnDeath(2, 0, t + 60200);             // everyone down in sudden death: bots win
    CHECK(lost.phase() == MatchPhase::Results && lost.winner() == kBotTeam);
}

// Rounds plan 1.1: which respawns bring a new loadout. Own gear never does; the bot formats only at the run's start (TestBotFormatGear).
static void TestRegear() {
    using C = RespawnCause;
    auto R = [](Format f, Gear g, C cause) { MatchConfig c = Cfg(f, 5); c.gear = g; return RegearFor(c, cause); };
    int cells = 0;
    for (Format f : {Format::FreeForAll, Format::TwoTeams, Format::ThreeTeams, Format::Duel, Format::PlayersVsBots, Format::Zombies})
        for (C cause : {C::Individual, C::RoundReset, C::WaveCleared, C::Rematch}) {
            ++cells;
            CHECK(R(f, Gear::Own, cause) == Regear::None);
            CHECK(R(f, Gear::HostKit, cause) == (cause == C::Rematch ? Regear::Shared : Regear::None));   // handed out when everybody starts together
            if (IsBotFormat(f)) {                                               // the run's loadout lasts: only a (re)start rolls it
                CHECK(R(f, Gear::RandomTier, cause) == (cause == C::Rematch ? Regear::Each : Regear::None));
                CHECK(R(f, Gear::Mirror, cause) == (cause == C::Rematch ? Regear::Shared : Regear::None));
                continue;
            }
            CHECK(R(f, Gear::RandomTier, cause) == Regear::Each);                // every respawning fighter, every time
            bool together = cause == C::RoundReset || cause == C::Rematch;      // everybody reset at once
            CHECK(R(f, Gear::Mirror, cause) == (together ? Regear::Shared : Regear::None));
        }
    CHECK(cells == 24);
    CHECK(R(Format::Duel, Gear::Mirror, C::RoundReset) == Regear::Shared && R(Format::Duel, Gear::RandomTier, C::RoundReset) == Regear::Each);
    CHECK(R(Format::FreeForAll, Gear::RandomTier, C::Individual) == Regear::Each && R(Format::FreeForAll, Gear::Mirror, C::Individual) == Regear::None);
    CHECK(R(Format::TwoTeams, Gear::Mirror, C::Rematch) == Regear::Shared);
    CHECK(R(Format::Duel, Gear(7), C::RoundReset) == Regear::None);             // an unknown gear setting is Own
}

// Tick says when the respawns it orders bring a new loadout: once per reset or death, never for Own or bot formats.
static void TestRegearEvents() {
    std::vector<FighterInfo> two = {{1, kNoTeam, true}, {2, kNoTeam, true}};
    uint32_t t = Match::kCountdownMs;
    for (Gear g : {Gear::Own, Gear::RandomTier, Gear::Mirror}) {
        MatchConfig c = Cfg(Format::Duel, 5); c.gear = g;
        Match m; m.Start(c, two, 0);
        auto ev = m.Tick(t);
        CHECK(ev.live && ev.regear == Regear::None);                            // the match start gears everyone itself
        m.OnDeath(2, 1, t + 100);
        CHECK(m.Tick(t + 200).regear == Regear::None);
        ev = m.Tick(t + 100 + 5000);
        Regear want = g == Gear::Own ? Regear::None : g == Gear::Mirror ? Regear::Shared : Regear::Each;
        CHECK(ev.roundReset && ev.respawn.size() == 2 && ev.regear == want);
        ev = m.Tick(t + 100 + 5001);
        CHECK(ev.respawn.empty() && ev.regear == Regear::None);                 // exactly once per reset
    }
    MatchConfig f = Cfg(Format::FreeForAll, 2, 0, 5); f.gear = Gear::RandomTier;
    Match a; a.Start(f, two, 0); a.Tick(t);
    a.OnDeath(2, 1, t + 10);
    CHECK(a.Tick(t + 10 + 4999).regear == Regear::None);
    auto ev = a.Tick(t + 10 + 5000);
    CHECK(ev.respawn == std::vector<uint8_t>({2}) && ev.regear == Regear::Each);   // the victim alone, with new gear
    a.MarkRespawned(2);
    ev = a.Tick(t + 10 + 5001);
    CHECK(ev.respawn.empty() && ev.regear == Regear::None);
    f.gear = Gear::Mirror;
    Match b; b.Start(f, two, 0); b.Tick(t);
    b.OnDeath(2, 1, t + 10);
    ev = b.Tick(t + 10 + 5000);
    CHECK(ev.respawn.size() == 1 && ev.regear == Regear::None);                // keeps the shared loadout
    b.MarkRespawned(2);
    b.OnDeath(2, 1, t + 6000);
    CHECK(b.phase() == MatchPhase::Results);
    ev = b.Tick(t + 6001);
    CHECK(ev.ended && ev.regear == Regear::None);
    ev = b.Tick(t + 6000 + Match::kResultsMs);
    CHECK(ev.rematch && ev.respawn.empty() && ev.regear == Regear::Shared);     // a new shared loadout at the rematch
    CHECK(b.Tick(t + 6001 + Match::kResultsMs).regear == Regear::None);
    f.gear = Gear::Own;
    Match o; o.Start(f, two, 0); o.Tick(t);
    o.OnDeath(2, 1, t + 10); o.OnDeath(2, 1, t + 11);
    CHECK(o.Tick(t + 10 + 5000).regear == Regear::None);
    // Survival with a gear setting: the downed come back at wave clear in the loadout they started the run with.
    MatchConfig s = Cfg(Format::PlayersVsBots, 10); s.gear = Gear::RandomTier;
    Match v; v.Start(s, {{1, kHumanTeam, true}, {2, kHumanTeam, true}}, 0);
    CHECK(v.Tick(t).waveStarted);
    CHECK(v.Tick(t + 1).spawnBots == 1); v.AddFighter({7, kBotTeam, false});
    CHECK(v.Tick(t + 2).spawnBots == 1); v.AddFighter({8, kBotTeam, false});
    v.OnDeath(1, 7, t + 3);
    v.OnDeath(7, 2, t + 4); v.OnDeath(8, 2, t + 5);
    ev = v.Tick(t + 6);
    CHECK(ev.waveCleared && ev.respawn == std::vector<uint8_t>({1}) && ev.regear == Regear::None);
}

static void TestHasAndFinish() {
    Match m; m.Start(Cfg(Format::FreeForAll, 5), {{1, kNoTeam, true}}, 0);
    CHECK(m.Has(1) && !m.Has(2));
    m.Tick(Match::kCountdownMs);
    m.Finish(kHumanTeam, Match::kCountdownMs + 10);                           // e.g. Progression: every opponent is down
    CHECK(m.phase() == MatchPhase::Results && m.winner() == kHumanTeam && m.Tick(Match::kCountdownMs + 11).ended);
    m.Finish(7, Match::kCountdownMs + 20); CHECK(m.winner() == kHumanTeam);   // already over: ignored
}

static void TestSides() {
    // 8 points on a circle; 2 teams -> two contiguous half circles; 4 points per side.
    std::vector<Point3> ring;
    for (int i = 0; i < 8; ++i) { double a = i * 3.14159265358979 / 4; ring.push_back({std::cos(a) * 1000, std::sin(a) * 1000, 0}); }
    auto s2 = PartitionSides(ring, 2);
    int c0 = 0; for (int8_t s : s2) c0 += s == 0;
    CHECK(c0 == 4);
    int changes = 0; for (int i = 0; i < 8; ++i) changes += s2[i] != s2[(i + 1) % 8];
    CHECK(changes == 2);                                                      // contiguous arcs
    auto s3 = PartitionSides(ring, 3);
    std::set<int> sides(s3.begin(), s3.end()); CHECK(sides.size() == 3);
    changes = 0; for (int i = 0; i < 8; ++i) changes += s3[i] != s3[(i + 1) % 8];
    CHECK(changes == 3);
    for (int8_t s : PartitionSides(ring, 0)) CHECK(s == 0);
    auto few = PartitionSides({{0, 0, 0}}, 3); CHECK(few.size() == 1 && few[0] == 0);
    // Respawn: team 0 side, farthest from the enemy.
    size_t pick = PickRespawn(ring, s2, s2[0], {ring[0]});
    CHECK(s2[pick] == s2[0] && pick != 0);
    double best = 0; size_t bestI = 0;
    for (size_t i = 0; i < ring.size(); ++i) if (s2[i] == s2[0]) { double d = Dist2(ring[i], ring[0]); if (d > best) { best = d; bestI = i; } }
    CHECK(pick == bestI);
    CHECK(PickRespawn(ring, s2, 5, {}) == 0);                                 // no side for team 5, no enemies -> first point
    size_t ffa = PickRespawn(ring, s2, kNoTeam, {ring[2]});
    CHECK(ffa == 6);                                                          // opposite point on the whole ring
    // HSMBot 2263: near a living teammate, not where an enemy stands.
    std::vector<Point3> big;
    for (const Point3& p : ring) big.push_back({p.x * 4, p.y * 4, 0});        // 4000 cm ring, about 3060 cm between points
    auto sb = PartitionSides(big, 2);
    std::vector<size_t> own;
    for (size_t i = 0; i < big.size(); ++i) if (sb[i] == sb[0]) own.push_back(i);
    const size_t mateAt = own[own.size() / 2];
    CHECK(PickRespawnNearTeam(big, sb, sb[0], {}, {big[mateAt]}) == mateAt);
    const size_t away = PickRespawnNearTeam(big, sb, sb[0], {big[mateAt]}, {big[mateAt]});   // an enemy on the mate: the next point
    CHECK(away != mateAt && sb[away] == sb[0] && Dist2(big[away], big[mateAt]) < 3100.0 * 3100.0);
    CHECK(PickRespawnNearTeam(big, sb, sb[0], {big[own[0]]}, {}) == PickRespawn(big, sb, sb[0], {big[own[0]]}));   // no mates
    CHECK(PickRespawnNearTeam(big, sb, kNoTeam, {big[2]}, {big[3]}) == PickRespawn(big, sb, kNoTeam, {big[2]}));     // free-for-all
    std::vector<Point3> crowd;                                                // every own point near an enemy: the old rule
    for (size_t i : own) crowd.push_back(big[i]);
    CHECK(PickRespawnNearTeam(big, sb, sb[0], crowd, {big[mateAt]}) == PickRespawn(big, sb, sb[0], crowd));
}

static void TestZeroScoreBeatsNegative() {
    Match f; f.Start(Cfg(Format::FreeForAll, 5, 60), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    f.Tick(Match::kCountdownMs);
    f.OnDeath(1, 1, Match::kCountdownMs + 10);                                // player 1 suicides: -1, player 2 never scored
    f.Tick(Match::kCountdownMs + 60000);
    CHECK(f.phase() == MatchPhase::Results && f.winner() == 2);
    Match t; t.Start(Cfg(Format::TwoTeams, 5, 60), Teams2(), 0);
    t.Tick(Match::kCountdownMs);
    t.OnDeath(3, 1, Match::kCountdownMs + 10);                                // team 0 teamkill: -1, team 1 at 0
    t.Tick(Match::kCountdownMs + 60000);
    CHECK(t.phase() == MatchPhase::Results && t.winner() == 1);
}

static void TestEndedSurvivesLateTick() {
    Match m; m.Start(Cfg(Format::TwoTeams, 1), Teams2(), 0);
    m.Tick(Match::kCountdownMs);
    m.OnDeath(2, 1, Match::kCountdownMs + 10);                                // limit reached: match ends
    auto ev = m.Tick(Match::kCountdownMs + 10 + Match::kResultsMs);           // host stalled through the whole results phase
    CHECK(ev.ended && ev.rematch);
    CHECK(!m.Tick(Match::kCountdownMs + 20 + Match::kResultsMs).ended);       // not reported again in the next match
}

static void TestHitAllowed() {
    CHECK(HitAllowed(true, kNoTeam, kNoTeam, false));                         // my body, no teams: every hit counts
    CHECK(!HitAllowed(false, kNoTeam, kNoTeam, true));                        // not my body: its owner processes it
    CHECK(!HitAllowed(true, 0, 0, false) && HitAllowed(true, 0, 0, true));    // teammates: only with friendly fire
    CHECK(HitAllowed(true, 0, 1, false));                                     // enemies always
}

// Two-player test 2026-10-25: rounds with both fighters down and unable to act are drawn (hsm_draw.h): the round ends
// with no point and no death, and after the gap both respawn as for any round.
static void TestDuelDraw() {
    Match m; m.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    CHECK(!m.RoundInPlay() && !m.Draw(100));                                    // countdown
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.RoundInPlay() && m.round() == 1);
    CHECK(m.Draw(t + 10));
    CHECK(!m.RoundInPlay() && m.roundWinner() == 0 && m.Score(1) == 0 && m.Score(2) == 0 && m.Alive(1) && m.Alive(2));
    CHECK(m.Deaths(1) == 0 && m.Deaths(2) == 0 && m.RoundGapLeftMs(t + 10) == 5000 && m.phase() == MatchPhase::Live);
    CHECK(!m.Draw(t + 20) && !m.Forfeit(1, t + 20));                            // the gap: decided
    auto ev = m.Tick(t + 10 + 5000);
    CHECK(ev.roundReset && ev.respawn == std::vector<uint8_t>({1, 2}) && m.round() == 2 && m.RoundInPlay());
    m.OnDeath(2, 1, t + 6000);
    CHECK(!m.RoundInPlay() && !m.Draw(t + 6001) && m.Score(1) == 1);            // a won round is not drawn after
    Match ffa; ffa.Start(Cfg(Format::FreeForAll, 5), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    ffa.Tick(Match::kCountdownMs);
    CHECK(!ffa.RoundInPlay() && !ffa.Draw(t + 1));                              // Duel only
}

// Brawl: free-for-all with gear = Fists. Only free-for-all can be one, its tier is fixed (kBrawlTier), it never regears (the bodies are
// stripped at the spawn), and it is scored, respawned and ended like free-for-all.
static void TestBrawl() {
    MatchConfig b = Cfg(Format::FreeForAll, 3); b.gear = Gear::Fists; b.tier = 5;
    CHECK(IsBrawl(b) && IsBrawl(Format::FreeForAll, Gear::Fists) && !IsBrawl(Format::FreeForAll, Gear::Own));
    MatchConfig s = Sanitize(b);
    CHECK(s.gear == Gear::Fists && s.tier == kBrawlTier && s.format == Format::FreeForAll);   // one fixed strength
    for (Format f : {Format::Duel, Format::TwoTeams, Format::ThreeTeams, Format::PlayersVsBots, Format::Zombies}) {
        MatchConfig o = b; o.format = f; o.tier = 4;
        CHECK(Sanitize(o).gear == Gear::Own && Sanitize(o).tier == 4 && !IsBrawl(Sanitize(o)));   // only free-for-all is Brawl
    }
    MatchConfig own = Cfg(Format::FreeForAll, 3); own.tier = 5;
    CHECK(Sanitize(own).tier == 5 && Sanitize(own).gear == Gear::Own);
    for (RespawnCause cause : {RespawnCause::Individual, RespawnCause::RoundReset, RespawnCause::WaveCleared, RespawnCause::Rematch})
        CHECK(RegearFor(s, cause) == Regear::None);                                   // no generated loadout: not own gear's blob either
    CHECK(DropClearFor(s.format) == DropClear::EachMatch);                            // the free-for-all rule: the drops go at the rematch
    CHECK(ForcedWeight(s) == 0.75 && BuildWeight(2.0, ForcedWeight(s), true) == 0.75);   // Brawl: every build tier 5's

    Match m; m.Start(s, {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    m.Tick(Match::kCountdownMs);
    CHECK(m.config().gear == Gear::Fists && m.phase() == MatchPhase::Live);
    m.OnDeath(2, 1, 6000);
    CHECK(m.Score(1) == 1 && !m.Alive(2));
    auto ev = m.Tick(6000 + 5000 + 1);                                                // the respawn delay passes: back, and a fresh life
    CHECK(ev.respawn.size() == 1 && ev.respawn[0] == 2 && ev.regear == Regear::None);
    for (uint32_t t = 12000, k = 0; k < 2; ++k, t += 6000) { m.MarkRespawned(2); m.OnDeath(2, 1, t); m.Tick(t + 5001); }
    CHECK(m.phase() == MatchPhase::Results && m.winner() == 1);                       // first to the limit wins
}

// A Progression fight shows its results for 3 s (then the host travels to the Tavern); the rematch screen keeps 10 s.
static void TestResultsDuration() {
    for (uint32_t ms : {Match::kResultsMs, uint32_t(3000)}) {
        Match m; m.Start(Cfg(Format::FreeForAll, 1), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
        if (ms != Match::kResultsMs) m.SetResultsMs(ms);
        m.Tick(Match::kCountdownMs);
        uint32_t t = Match::kCountdownMs + 100;
        m.OnDeath(2, 1, t); m.Tick(t + 1);
        CHECK(m.phase() == MatchPhase::Results);
        CHECK(m.TimeLeftMs(t) == ms);
        CHECK(!m.Tick(t + ms - 1).rematch && m.phase() == MatchPhase::Results && m.TimeLeftMs(t + ms - 1) == 1);
        CHECK(m.Tick(t + ms).rematch && m.phase() == MatchPhase::Countdown);
    }
    CHECK(Match::kResultsMs == 10000);
}

// Four teams: a team's score is the sum of its kills, whoever the fighters are; the first team to the limit wins.
static void TestFourTeams() {
    MatchConfig c = Cfg(Format::TwoTeams, 2); c.teams = 4;
    Match m; m.Start(c, {{1, 0, true}, {2, 1, true}, {3, 2, true}, {4, 3, true}, {5, 3, true}}, 0);
    m.Tick(Match::kCountdownMs);
    uint32_t t = Match::kCountdownMs;
    CHECK(m.config().teams == 4 && m.TeamOf(4) == 3 && m.ScoreKeyOf(5) == 3);
    m.OnDeath(1, 4, t + 1); m.OnDeath(2, 5, t + 2);
    CHECK(m.Score(3) == 2 && m.Score(0) == 0 && m.Score(2) == 0 && m.winner() == 3 && m.phase() == MatchPhase::Results);   // the gold team wins at the limit
    Match tk; tk.Start(c, {{1, 3, true}, {2, 3, true}, {3, 0, true}}, 0);
    tk.Tick(Match::kCountdownMs);
    tk.OnDeath(1, 2, t + 1);
    CHECK(tk.Score(3) == -1 && tk.Kills(2) == 0);                                   // a teamkill on the fourth team counts against it
    Match old; old.Start(Cfg(Format::ThreeTeams, 5), {{1, 0, true}, {2, 2, true}}, 0);   // the old value starts as Teams with 3 teams
    CHECK(old.config().format == Format::TwoTeams && old.config().teams == 3);
}

// Last Man Standing: Duel's rounds for any number of fighters.
static void TestLastManStanding() {
    const MatchConfig c = Cfg(Format::LastManStanding, 2);
    Match m; m.Start(c, {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}, {4, kNoTeam, true}}, 0);
    CHECK(m.round() == 1 && m.config().format == Format::LastManStanding);
    m.Tick(Match::kCountdownMs);
    const uint32_t t = Match::kCountdownMs;
    m.OnDeath(1, 2, t + 1); m.OnDeath(2, 3, t + 2); m.OnDeath(3, 4, t + 3);       // the round goes to the last alive
    CHECK(m.roundWinner() == 4 && m.Score(4) == 1 && m.Score(2) == 0 && m.RoundInPlay() == false && m.RoundGapLeftMs(t + 3) == 5000);
    CHECK(m.Kills(4) == 1 && m.Kills(2) == 1);
    auto ev = m.Tick(t + 3 + 5000);
    CHECK(ev.roundReset && ev.respawn == std::vector<uint8_t>({1, 2, 3, 4}) && m.round() == 2 && m.RoundInPlay());
    m.OnDeath(1, 0, t + 6000); m.OnDeath(2, 0, t + 6001);
    CHECK(m.roundWinner() == 0 && m.RoundInPlay());                                // two still standing
    CHECK(m.Forfeit(3, t + 6002) && m.roundWinner() == 4 && m.Score(4) == 2);      // give-up: as a fall, no kill
    CHECK(m.phase() == MatchPhase::Results && m.winner() == 4 && m.Kills(4) == 1);   // first to 2 rounds wins the match
    CHECK(DropClearFor(Format::LastManStanding) == DropClear::EachRound);

    Match d; d.Start(c, {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    CHECK(!d.Draw(5) && !d.Forfeit(1, 5));                                          // countdown
    d.Tick(Match::kCountdownMs);
    CHECK(d.RoundInPlay() && d.Draw(t + 10) && d.roundWinner() == 0 && !d.RoundInPlay());   // a drawn round: no point
    CHECK(d.Score(1) == 0 && d.Score(2) == 0 && d.Score(3) == 0 && d.RoundGapLeftMs(t + 10) == 5000);
    CHECK(d.Tick(t + 10 + 5000).roundReset && d.round() == 2);
    d.OnDeath(1, 2, t + 6000); d.OnDeath(2, 3, t + 6001);
    CHECK(d.roundWinner() == 3 && d.Score(3) == 1 && d.phase() == MatchPhase::Live);
}

// A third player joining a fought Duel sits out until it ends; the rematch is Last Man Standing. Joining a Duel's countdown,
// or a round format with more than one other, is not benched.
static void TestDuelBench() {
    Match m; m.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    m.AddFighter({3, kNoTeam, true});                                               // in the countdown: a fighter like any
    CHECK(m.Alive(3) && !m.AwaitsRespawn(3));
    Match d; d.Start(Cfg(Format::Duel, 2), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    d.Tick(Match::kCountdownMs);
    const uint32_t t = Match::kCountdownMs;
    d.AddFighter({3, kNoTeam, true});
    CHECK(d.Has(3) && !d.Alive(3) && d.AwaitsRespawn(3) && d.Deaths(3) == 0);       // down, no body until the match respawns it
    d.OnDeath(1, 2, t + 1);                                                         // the round is the one left standing's: the third does not count
    CHECK(d.roundWinner() == 2 && d.Score(2) == 1);
    auto ev = d.Tick(t + 1 + 5000);
    CHECK(ev.roundReset && ev.respawn == std::vector<uint8_t>({1, 2}) && !d.Alive(3) && d.config().format == Format::Duel);
    d.OnDeath(1, 2, t + 6000);
    CHECK(d.phase() == MatchPhase::Results && d.winner() == 2);
    ev = d.Tick(t + 6000 + Match::kResultsMs);
    CHECK(ev.rematch && d.config().format == Format::LastManStanding && d.Alive(3) && d.Alive(1) && !d.AwaitsRespawn(3) && d.round() == 1);
    Match two; two.Start(Cfg(Format::Duel, 1), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);   // two fighters: still a Duel after the rematch
    two.Tick(Match::kCountdownMs); two.OnDeath(1, 2, t + 1);
    CHECK(two.Tick(t + 2 + Match::kResultsMs).rematch && two.config().format == Format::Duel);
    Match lms; lms.Start(Cfg(Format::LastManStanding, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}, {3, kNoTeam, true}}, 0);
    lms.Tick(Match::kCountdownMs); lms.AddFighter({4, kNoTeam, true});
    CHECK(lms.Alive(4));                                                            // Last Man Standing takes anyone in as it always did
    Match rejoin; rejoin.Start(Cfg(Format::Duel, 3), {{1, kNoTeam, true}, {2, kNoTeam, true}}, 0);
    rejoin.Tick(Match::kCountdownMs); rejoin.RemoveFighter(2); rejoin.AddFighter({2, kNoTeam, true});
    CHECK(rejoin.Alive(2));                                                         // a player back in the second seat is not a third
}

int main() {
    TestResultsDuration();
    TestHostBotCap();
    TestBrawl();
    TestWaveBreakAndClearSettings();
    TestHitAllowed();
    TestZeroScoreBeatsNegative(); TestEndedSurvivesLateTick();
    TestSanitize(); TestResolveTeams(); TestShuffleTeams(); TestColors(); TestKillLog(); TestTeamScoringAndLimit(); TestRespawnSchedule();
    TestTimeLimitAndSuddenDeath(); TestFreeForAll(); TestCarnageBots(); TestSurvivalWaves(); TestProgressionOneLife(); TestSurvivalAliveCap(); TestDuelRounds(); TestFourTeams(); TestLastManStanding(); TestDuelBench(); TestHasAndFinish(); TestWavePacing(); TestWaves(); TestSides();
    TestForcedBuild(); TestBotFormatGear(); TestRegear(); TestRegearEvents(); TestSuddenDeathEnds(); TestDuelForfeit(); TestGiveUpFight(); TestDuelDraw(); TestGiveUpHold(); TestDropClearFor(); TestDropClearWatch(); TestWaveBreakSkip(); TestLootPicks(); TestLoadoutsAhead(); TestStartLoadoutsAhead(); TestHostKit(); TestBodiesOwn(); TestGearPool();
    std::printf(g_fail ? "%d FAILED\n" : "all match tests passed\n", g_fail);
    return g_fail ? 1 : 0;
}
