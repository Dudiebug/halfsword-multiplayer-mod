// The Abyss in a session (sync audit 36, 37). Game-independent, unit-tested.
// The level script (Abyss_Map_Open_EA ReceiveTick) builds everything round GetPlayerCharacter(0) only:
// - floor tiles on a 2000 uu grid, the 3x3 round player 0's cell (Round(x / 2000)), each spawned at z 0 and dropped
//   at 4000 uu or more from player 0. A remote fighter a tile away has no floor on this machine and falls.
// - its own enemies, whenever player 0 is at least 250 + 250 x (enemies) from "Last Spawn Location" (xy). In a session
//   the host spawns every enemy, so each machine pins that location to its player 0 every frame and the level never
//   spawns one.
// - a career's souls (public #6029): BeginPlay lists "Number of Souls in Hell" of them in the level's "Current Opponents", and
//   its spawner takes them off that list one by one. With the spawner shut nobody came, and the fight never ended. The host
//   brings them in itself, through the level's own Spawn NPC, which takes each passport off the list: a soul comes once.
// PlanAbyssFloor says which tiles of the mod's own to add and drop so every fighter but player 0 stands on floor.
#pragma once
#include <algorithm>
#include <cmath>
#include <compare>
#include <cstdint>
#include <optional>
#include <set>
#include <vector>

namespace hsm {

constexpr double kAbyssTileCm = 2000;
constexpr double kAbyssOwnTileCm = 3000;    // a level tile this far from player 0 gets one of ours under it too: the level
                                            // drops its own at 4000, and a fighter must never stand on a gap
constexpr double kAbyssOwnTileDropCm = 2500;   // ours go again when a level tile is there and player 0 this close

constexpr uint32_t kSoulGapMs = 3000;       // the level's own wait after a spawn is 3 to 7 s
constexpr int32_t kMaxSouls = 1000;         // a travelled "Number of Souls in Hell" above this is no career's: the level loops over it

// Does the host bring the next soul in? soulsLeft: the level's Current Opponents (-1 unreadable: Spawn NPC would then make a
// blank one); alive: souls in the fight; any/sinceLastMs: the last one brought in. The level's own count at once
// (ReceiveTick): Clamp(left / 2, 1, 6).
inline bool SoulDue(int soulsLeft, int alive, bool any, uint32_t sinceLastMs) {
    return soulsLeft > 0 && alive < std::clamp(soulsLeft / 2, 1, 6) && (!any || sinceLastMs >= kSoulGapMs);
}
// Is a career's Abyss won? Nobody left on the list and every soul that came is out (foesDown, CoopFoesDown). An empty list with
// nobody ever in is won too, as the level ends it. Unreadable: the souls that came decide.
inline bool AbyssWon(int soulsLeft, int came, bool foesDown) {
    if (soulsLeft < 0) return foesDown;
    return soulsLeft == 0 && (came == 0 || foesDown);
}
inline int32_t ClampSouls(int32_t n) { return std::clamp<int32_t>(n, 0, kMaxSouls); }

struct TileCell {
    int x = 0, y = 0;
    auto operator<=>(const TileCell&) const = default;
};
struct FloorPoint { double x = 0, y = 0; };

// The level's Round (FMath::RoundToInt: half up).
inline TileCell AbyssCellOf(double x, double y) { return {int(std::floor(x / kAbyssTileCm + 0.5)), int(std::floor(y / kAbyssTileCm + 0.5))}; }
inline FloorPoint AbyssCellCenter(TileCell c) { return {c.x * kAbyssTileCm, c.y * kAbyssTileCm}; }

struct FloorPlan { std::vector<TileCell> add, drop; };

// me: player 0 here (none: no level tile can be relied on). others: every other fighter. level: cells with a tile the
// level spawned; ours: cells with one of ours. Every cell of the 3x3 round each other fighter gets one of ours unless a
// level tile is there and player 0 is near enough that the level keeps it (hysteresis between kAbyssOwnTileDropCm and
// kAbyssOwnTileCm); ours no fighter needs are dropped.
inline FloorPlan PlanAbyssFloor(std::optional<FloorPoint> me, const std::vector<FloorPoint>& others, const std::set<TileCell>& level,
                                const std::set<TileCell>& ours) {
    std::set<TileCell> needed;
    for (const FloorPoint& p : others) {
        const TileCell c = AbyssCellOf(p.x, p.y);
        for (int dx = -1; dx <= 1; ++dx)
            for (int dy = -1; dy <= 1; ++dy) needed.insert({c.x + dx, c.y + dy});
    }
    auto fromMe = [&](TileCell c) {
        if (!me) return HUGE_VAL;
        const FloorPoint o = AbyssCellCenter(c);
        return std::hypot(o.x - me->x, o.y - me->y);
    };
    FloorPlan plan;
    for (TileCell c : needed) {
        const bool levelHas = level.count(c) != 0;
        if (ours.count(c)) { if (levelHas && fromMe(c) < kAbyssOwnTileDropCm) plan.drop.push_back(c); }
        else if (!levelHas || fromMe(c) >= kAbyssOwnTileCm) plan.add.push_back(c);
    }
    for (TileCell c : ours) if (!needed.count(c)) plan.drop.push_back(c);
    return plan;
}

}  // namespace hsm
