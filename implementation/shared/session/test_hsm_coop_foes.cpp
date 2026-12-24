// Scale fights: the opponents a co-op career fight brings for its players, and the vote's name for a scaled Duel.
#include "session/hsm_coop_foes.h"
#include <cstdio>

using namespace hsm;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

int main() {
    CHECK(AddedScaleEntries<int>({1, 2}, {2, 3}) == std::vector<int>{3});
    CHECK(AddedScaleEntries<int>({1, 2, 3}, {4, 2}) == std::vector<int>{4});
    CHECK(AddedScaleEntries<int>({1, 2}, {2, 1}).empty());
    CHECK(AddedScaleEntries<int>({1, 2}, {2}).empty());
    CHECK(CoopExtrasAffordable(1, 5, 0, INT32_MAX, 10) == 0);
    CHECK(CoopExtrasAffordable(1, 5, INT32_MAX, INT32_MAX, 10) == 1);
    // One player, or the row off: the stock fight.
    CHECK(CoopFoesFor(true, kDuelCombatMode, 1, 1) == 1);
    CHECK(CoopFoesFor(false, kDuelCombatMode, 1, 4) == 1);
    CHECK(CoopFoesFor(true, kDuelCombatMode, 0, 4) == 0);                      // nothing spawned: nothing to scale
    CHECK(CoopFoesFor(true, kDuelCombatMode, -1, 4) == 0);

    // A Duel: one foe for each player (Doubles, Triples, Squads).
    CHECK(CoopFoesFor(true, kDuelCombatMode, 1, 2) == 2);
    CHECK(CoopFoesFor(true, kDuelCombatMode, 1, 3) == 3);
    CHECK(CoopFoesFor(true, kDuelCombatMode, 1, 4) == 4);
    CHECK(CoopFoesFor(true, kFistingCombatMode, 1, 2) == 2 && CoopFoesFor(true, kBlossfechtenCombatMode, 1, 3) == 3);
    CHECK(CoopFoesFor(true, kChampionCombatMode, 1, 2) == 2);                  // Champion hires nobody: a side of one
    CHECK(CoopFoesFor(true, kTourneyCombatMode, 1, 3) == 1);                   // a Tourney's rounds scale it already
    CHECK(CoopFoesFor(true, kTourneyCombatMode, 3, 4) == 3);

    // The team fights keep the stock side's ratio: Doubles 2 v 2, Buhurt 3 v 3, Riot 3 v 5.
    CHECK(StockSideSize(kDoublesCombatMode, 2) == 2 && StockSideSize(kBuhurtCombatMode, 3) == 3 && StockSideSize(kRiotCombatMode, 5) == 3);
    CHECK(CoopFoesFor(true, kDoublesCombatMode, 2, 2) == 2);                   // two players are the stock side
    CHECK(CoopFoesFor(true, kDoublesCombatMode, 2, 3) == 3);
    CHECK(CoopFoesFor(true, kDoublesCombatMode, 2, 4) == 4);
    CHECK(CoopFoesFor(true, kBuhurtCombatMode, 3, 2) == 3);                    // never fewer than the stock foes
    CHECK(CoopFoesFor(true, kBuhurtCombatMode, 3, 4) == 4);
    CHECK(CoopFoesFor(true, kRiotCombatMode, 5, 4) == 7);                      // ceil(5 * 4 / 3)
    CHECK(CoopFoesFor(true, kRiotCombatMode, 5, 8) == kMaxCoopFoes);           // capped

    // Carnage: everyone for himself, one more for each other player.
    CHECK(CoopFoesFor(true, kCarnageCombatMode, 3, 2) == 4 && CoopFoesFor(true, kCarnageCombatMode, 5, 4) == 8);
    CHECK(CoopFoesFor(true, kCarnageCombatMode, 5, 20) == kMaxCoopFoes);

    // Retribution's nemesis is one named man: never scaled.
    CHECK(CoopFoesFor(true, kRetributionCombatMode, 1, 4) == 1);

    // The cap never takes away stock foes, and the count only grows.
    CHECK(CoopFoesFor(true, 99, 12, 3) == 12);
    for (int mode = 0; mode <= 10; ++mode)
        for (int foes = 0; foes <= 6; ++foes)
            for (int players = 0; players <= 8; ++players) {
                const int n = CoopFoesFor(true, mode, foes, players);
                CHECK(n >= foes && (n <= kMaxCoopFoes || n == foes));
                if (players >= 1) CHECK(CoopFoesFor(true, mode, foes, players + 1) >= n);
            }

    // Never the opponents a contest's later rounds still need.
    CHECK(CoopExtrasAffordable(1, 10, -1, -1, 1) == 1);                        // rounds unread: no later round
    CHECK(CoopExtrasAffordable(3, 2, 0, 1, 1) == 2);                           // a one-round fight: only what is left
    CHECK(CoopExtrasAffordable(1, 3, 0, 3, 1) == 1);                           // two more rounds keep 2 of the 3
    CHECK(CoopExtrasAffordable(2, 3, 0, 3, 1) == 1);
    CHECK(CoopExtrasAffordable(1, 2, 0, 3, 1) == 0);
    CHECK(CoopExtrasAffordable(2, 4, 2, 3, 1) == 2);                           // the last round: nothing to keep
    CHECK(CoopExtrasAffordable(0, 9, 0, 1, 1) == 0 && CoopExtrasAffordable(2, 0, 0, 1, 1) == 0 && CoopExtrasAffordable(2, -1, 0, 1, 1) == 0);

    // The host's feedback distinguishes an empty reserve, later-round reservations and an unreadable field.
    CHECK(CoopExtrasStatusOf(0, 0, 0, 1, 1) == CoopExtrasStatus::NoneNeeded);
    CHECK(CoopExtrasStatusOf(2, 3, -1, -1, 1) == CoopExtrasStatus::Available);
    CHECK(CoopExtrasStatusOf(2, 0, 0, 1, 1) == CoopExtrasStatus::NoReserve);
    CHECK(CoopExtrasStatusOf(2, 2, 0, 3, 1) == CoopExtrasStatus::ReservedForLaterRounds);
    CHECK(CoopExtrasStatusOf(2, -1, 0, 1, 1) == CoopExtrasStatus::Unreadable);

    // The vote's name.
    CHECK(CoopFightName("Muddy Duel", true, 2) == "Muddy Doubles");
    CHECK(CoopFightName("Muddy Duel", true, 3) == "Muddy Triples");
    CHECK(CoopFightName("Muddy Duel", true, 4) == "Muddy Squads" && CoopFightName("Muddy Duel", true, 8) == "Muddy Squads");
    CHECK(CoopFightName("Muddy Duel", true, 1) == "Muddy Duel");
    CHECK(CoopFightName("Muddy Duel", false, 3) == "Muddy Duel");
    CHECK(CoopFightName("Muddy Doubles", true, 3) == "Muddy Doubles");        // only a Duel is renamed
    CHECK(CoopFightName("Duelling Pit Brawl", true, 2) == "Duelling Pit Brawl");
    CHECK(CoopFightName("Duel", true, 2) == "Duel" && CoopFightName("", true, 2).empty());   // no prefix: not the stock form

    if (g_fail) { std::printf("test_hsm_coop_foes: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_coop_foes: all passed\n");
    return 0;
}
