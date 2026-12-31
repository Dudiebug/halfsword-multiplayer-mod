// Scale fights (the Progression lobby's row, on by default): a co-op career fight brings more opponents for more players.
//
// The stock career fight is one player (and the hired mercenaries) against the event's opponents (BP_CombatEvent_Master
// Combatants Amount: Brawl, Duel, Champion, Bridge and Blossfechten 1, Doubles 2, Buhurt 3, Riot 5, Carnage 3 to 5; a Tourney
// round clamp(Rounds Won / 2 + 1, 0, 3), BP_LevelManager.cpp:16). In a co-op lobby every player fights on the same side, so a
// Duel for two was two against one. With the row on, the host keeps the stock spawn and then has the level's own spawners bring
// the rest (BP_SpawnerPoint_Willies Spawn Willies, one fighter a call, drawn from the career's Available Combatants as the stock
// ones are), until the foes are:
//   the stock side's ratio kept: ceil(stock foes x players / the stock side), never fewer than the stock foes. The stock side is
//     the player and the mercenaries the level manager hires for it: Amount - 1 of them, Riot 2, Champion none
//     (BP_LevelManager.cpp:27), so Doubles is a side of 2, Buhurt 3, Riot 3, the rest 1;
//   Carnage, everyone for himself (Team Int 0): one more for each other player;
//   Retribution (the Nemesis) is never scaled: its spawner brings the named nemesis, not a random opponent (BP_SpawnerPoint_Willies
//     .cpp:119, :166), so a second one would be the same man;
//   a Tourney is never scaled: its rounds already bring more opponents (BP_LevelManager.cpp:16), and extras would empty the
//     draw its later rounds and its champion come from;
//   at most kMaxCoopFoes (as many bots as Zombies keeps alive), and never fewer than the stock foes.
// The vote's list names a scaled Duel for what it now is: Doubles for two, Triples for three, Squads for four or more.
// Game-independent and unit-tested (test_hsm_coop_foes.cpp).
#pragma once
#include "session/hsm_career.h"
#include "session/hsm_game_line.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace hsm {

constexpr int kDuelCombatMode = 1, kChampionCombatMode = 2, kDoublesCombatMode = 4, kBuhurtCombatMode = 5, kRiotCombatMode = 6,
              kRetributionCombatMode = 7;
constexpr int kMaxCoopFoes = 10;

// The stock scan can lose an old opponent on the frame the requested one appears.
// Compare identities, even when the total remains the same or falls.
template<class Entry>
inline std::vector<Entry> AddedScaleEntries(const std::vector<Entry>& before, const std::vector<Entry>& now) {
    std::vector<Entry> added;
    for (const auto& entry : now)
        if (std::find(before.begin(), before.end(), entry) == before.end()) added.push_back(entry);
    return added;
}

// Why a requested extra opponent cannot be drawn.  A negative Available Combatants read is not an empty reserve: the
// reflected field could not be read, so the host must not describe it as a budget decision.
enum class CoopExtrasStatus : uint8_t { NoneNeeded, Available, NoReserve, ReservedForLaterRounds, Unreadable };

// The stock side in a career fight of `combatMode` with `stockFoes` opponents: the player and the mercenaries hired for it.
inline int StockSideSize(int combatMode, int stockFoes) {
    if (combatMode == kCarnageCombatMode) return 1;
    const int mercs = combatMode == kChampionCombatMode ? 0 : (combatMode == kRiotCombatMode ? 2 : stockFoes - 1);
    return 1 + std::max(mercs, 0);
}

// The opponents a co-op career fight should have: `stockFoes` the stock spawn brought, `players` the humans fighting.
inline int CoopFoesFor(bool scale, int combatMode, int stockFoes, int players) {
    if (stockFoes < 0) stockFoes = 0;
    if (!scale || players <= 1 || stockFoes == 0 || combatMode == kRetributionCombatMode || combatMode == kTourneyCombatMode) return stockFoes;
    int want;
    if (combatMode == kCarnageCombatMode) want = stockFoes + players - 1;
    else {
        const int side = StockSideSize(combatMode, stockFoes);
        want = (stockFoes * players + side - 1) / side;
    }
    return std::max(stockFoes, std::min(want, kMaxCoopFoes));
}

// BP_LevelManager schedules Combatants Amount each round. A missing body in the stock scan can
// still consume a passport this round. Keep its place as well as the full draw for later rounds.
inline bool CoopDrawKnown(int64_t won, int64_t toWin, int64_t scheduled) {
    return won >= 0 && won < toWin && toWin <= kMaxContestRounds && scheduled > 0 && scheduled <= INT32_MAX;
}

inline int64_t CoopStockRequired(int roundsWon, int roundsToWin, int stockFoes, int scheduled) {
    const int seen = std::max(stockFoes, 0), perRound = std::max(seen, scheduled);
    const int64_t laterRounds = roundsWon >= 0 ? std::max<int64_t>(int64_t(roundsToWin) - roundsWon - 1, 0) : 0;
    return laterRounds * perRound + (perRound - seen);
}

// How many of `extra` opponents the career can give without taking the ones its contest still needs: every extra is drawn from
// the career's Available Combatants (`left` after the stock spawn), and each later round of a contest (rounds won so far
// `roundsWon` of `roundsToWin`) needs its full draw. Without a schedule, count only the fighters seen.
inline int CoopExtrasAffordable(int extra, int left, int roundsWon, int roundsToWin, int stockFoes, int scheduled = 0) {
    if (extra <= 0 || left <= 0) return 0;
    const int64_t keep = CoopStockRequired(roundsWon, roundsToWin, stockFoes, scheduled);
    return int(std::clamp<int64_t>(left - keep, 0, extra));
}

// The reason the requested `extra` is or is not available.  This is kept next to CoopExtrasAffordable so callers cannot
// turn an unreadable reserve into the misleading "nobody left" message.
inline CoopExtrasStatus CoopExtrasStatusOf(int extra, int left, int roundsWon, int roundsToWin, int stockFoes, int scheduled = 0) {
    if (extra <= 0) return CoopExtrasStatus::NoneNeeded;
    if (left < 0) return CoopExtrasStatus::Unreadable;
    if (left == 0) return CoopExtrasStatus::NoReserve;
    return CoopExtrasAffordable(extra, left, roundsWon, roundsToWin, stockFoes, scheduled) > 0 ?
           CoopExtrasStatus::Available : CoopExtrasStatus::ReservedForLaterRounds;
}

// Count the host's one-second stock scans. Any opponent ends the watch for this fight.
// A retry is a request only. A body must still appear in a later scan to count as a foe.
enum class EmptyFightStep { Wait, CheckDraw, Explain };
constexpr int kEmptyFightEnd = 17;
inline EmptyFightStep EmptyFightScan(int& scans, bool sawFoe) {
    if (sawFoe) scans = kEmptyFightEnd;
    if (scans >= kEmptyFightEnd) return EmptyFightStep::Wait;
    ++scans;
    if (scans == 12) return EmptyFightStep::CheckDraw;
    return scans == kEmptyFightEnd ? EmptyFightStep::Explain : EmptyFightStep::Wait;
}

// Only explain the existing way out. An absent opponent is neither a defeat nor a new draw.
inline bool MissingFoeNotice(int& scans, bool missing, bool stillFighting) {
    if (!missing || stillFighting) { scans = 0; return false; }
    return scans < kEmptyFightEnd && ++scans == kEmptyFightEnd;
}

// Spawn Willies can be pending before Spawned Combatants changes. On 0.6.1.5 a single
// remaining passport lets only one callback draw. Keep every later round off limits.
inline bool RetryEmptyDuel(int mode, int64_t amount, int64_t won, int64_t toWin, int spawned, int left) {
    return mode == kDuelCombatMode && amount == 1 && won >= 0 && won < toWin && toWin <= kMaxContestRounds &&
           kGameLine == GameLine::V0615 && spawned == 0 && left == 1 && toWin - won == 1;
}

// The name the vote lists for an offered fight: a Duel scaled for `players` reads as what it now is. The stock name ends in its
// mode ("<prefix> Duel", BP_CombatEvent_Master.cpp:108); any other name is kept.
inline std::string CoopFightName(const std::string& stock, bool scale, int players) {
    static const std::string kDuel = " Duel";
    if (!scale || players <= 1 || stock.size() < kDuel.size() || stock.compare(stock.size() - kDuel.size(), kDuel.size(), kDuel) != 0) return stock;
    const char* now = players == 2 ? " Doubles" : players == 3 ? " Triples" : " Squads";
    return stock.substr(0, stock.size() - kDuel.size()) + now;
}

}  // namespace hsm
