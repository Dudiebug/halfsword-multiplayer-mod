// Map picker catalog: lookup by path and short name, format filtering, cycling.
#include "match/hsm_maps.h"
#include <cstdio>
#include <cstring>
#include <set>
#include <string>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

static size_t IndexOf(const MapInfo* m) { return m ? size_t(m - &kMaps[0]) : MapCount(); }
static size_t IndexOfName(const char* name) { return IndexOf(FindMap(name)); }

static void TestCatalog() {
    CHECK(MapCount() == (kGameLine == GameLine::V07 ? 13 : 12));   // 0.6.1.5 has no Crypts map
    std::set<std::string> paths, shorts;
    for (size_t i = 0; i < MapCount(); ++i) {
        const MapInfo& m = MapAt(i);
        std::string p = m.path;
        CHECK(p.rfind("/Game/Maps/", 0) == 0);                       // package path form OpenLevel takes
        CHECK(p.find("Menu") == std::string::npos);                   // menus are not picker maps
        CHECK(p.find("Test_Empty") == std::string::npos);
        CHECK(p.find('.') == std::string::npos);                      // no object suffix
        CHECK(m.display[0] != '\0');
        CHECK(m.arena || m.bigArena || m.abyss || m.crypts);         // every map supports something
        CHECK(paths.insert(p).second);
        CHECK(shorts.insert(std::string(p.substr(p.rfind('/') + 1))).second);
    }
}

static void TestFindByPath() {
    const MapInfo* yard = FindMap("/Game/Maps/Arenas/Map_Arena_Yard");
    CHECK(yard && std::strcmp(yard->path, "/Game/Maps/Arenas/Map_Arena_Yard") == 0);
    CHECK(yard && std::strcmp(yard->display, "Yard") == 0 && yard->arena && !yard->bigArena && !yard->abyss);
    CHECK(FindMap("/game/maps/arenas/map_arena_YARD") == yard);   // case-insensitive
    CHECK(FindMap("/Game/Maps/Arenas/Map_Arena_Yard.Map_Arena_Yard") == yard);   // soft object path
    CHECK(FindMap("/Game/Maps/Abyss/Abyss_Map_Open_EA") == FindMap("Abyss_Map_Open_EA"));
    CHECK(FindMap("/Game/Maps/Map_Hub_Tavern_Frank") == FindMap("Map_Hub_Tavern_Frank"));
    CHECK(FindMap("/Game/Maps/Arena_Cutting_Map") == FindMap("arena_cutting_map"));
}

static void TestFindByShortName() {
    const MapInfo* yard = FindMap("Map_Arena_Yard");
    CHECK(yard && std::strcmp(yard->path, "/Game/Maps/Arenas/Map_Arena_Yard") == 0);
    CHECK(FindMap("map_arena_yard") == yard);
    CHECK(FindMap("MAP_ARENA_YARD") == yard);
    CHECK(FindMap("Map_Arena_Yard.Map_Arena_Yard") == yard);
    CHECK(FindMap("Workshop_Smithery_Map") && std::strcmp(FindMap("Workshop_Smithery_Map")->display, "Smithery") == 0);
    // The Ambush map is the arena "Forest" (see TestForestEverywhere).
    CHECK(FindMap("Map_Arena_Ambush_Test") != nullptr && std::strcmp(FindMap("Map_Arena_Ambush_Test")->display, "Forest") == 0);
}

static void TestFindUnknown() {
    CHECK(FindMap("") == nullptr);
    CHECK(FindMap("Map_Arena_Nowhere") == nullptr);
    CHECK(FindMap("/Game/Maps/Arenas/Map_Arena_Nowhere") == nullptr);
    CHECK(FindMap("Map_Arena_Yar") == nullptr);                       // prefix is not a match
    CHECK(FindMap("Map_Arena_Yard/") == nullptr);
    CHECK(FindMap("Maps/Arenas/Map_Arena_Yard") == nullptr);          // must be the full package path
    CHECK(FindMap("Map_Menu_Startup") == nullptr);                    // menus are not in the catalog
    CHECK(FindMap("Map_Test_Empty") == nullptr);
    CHECK(FindMap("Map_Arena_Yard.umap") == nullptr);
}

static void TestFormatFilter() {
    const MapInfo& yard = *FindMap("Map_Arena_Yard");
    const MapInfo& hub = *FindMap("Map_Hub_Tavern_Frank");
    const MapInfo& abyss = *FindMap("Abyss_Map_Open_EA");
    const MapInfo& cutting = *FindMap("Arena_Cutting_Map");

    // Arenas: everything, Duel included.
    for (Format f : {Format::FreeForAll, Format::TwoTeams, Format::ThreeTeams, Format::PlayersVsBots, Format::Duel, Format::LastManStanding})
        CHECK(MapAllowsFormat(yard, f));
    CHECK(MapAllowsFormat(yard, Format::Zombies));   // Zombies on any arena (#1349)
    CHECK(MapAllowsFormat(cutting, Format::Duel));

    // Big non-menu levels: every format (Duel is the Last man standing card with two players since 0.9.0, so it follows Last Man Standing,
    // which is free-for-all's), Zombies too (#1349).
    for (Format f : {Format::FreeForAll, Format::TwoTeams, Format::ThreeTeams, Format::PlayersVsBots, Format::LastManStanding, Format::Duel})
        CHECK(MapAllowsFormat(hub, f));
    CHECK(MapAllowsFormat(hub, Format::Zombies));

    // Abyss: Zombies and Infection; not Duel.
    CHECK(MapAllowsFormat(abyss, Format::Zombies));
    CHECK(MapAllowsFormat(abyss, Format::Infection));
    CHECK(!MapAllowsFormat(abyss, Format::PlayersVsBots));
    CHECK(!MapAllowsFormat(abyss, Format::FreeForAll));
    CHECK(!MapAllowsFormat(abyss, Format::Duel) && !MapAllowsFormat(abyss, Format::LastManStanding));

    // Every catalog entry supports at least one format, and Zombies takes the abyss and every stock arena.
    size_t zombie = 0;
    for (size_t i = 0; i < MapCount(); ++i) {
        const MapInfo& m = MapAt(i);
        if (MapAllowsFormat(m, Format::Zombies)) ++zombie;
        CHECK(MapAllowsFormat(m, Format::Zombies) == (m.abyss || m.arena || m.bigArena));
        CHECK(MapAllowsFormat(m, Format::FreeForAll) == (m.arena || m.bigArena));
        CHECK(MapAllowsFormat(m, Format::LastManStanding) == (m.arena || m.bigArena) && MapAllowsFormat(m, Format::Duel) == MapAllowsFormat(m, Format::LastManStanding));
    }
    CHECK(zombie > 1);                                                 // the Abyss and every stock arena (#1349)
    CHECK(!MapAllowsFormat(MapAt(0), Format(200)));                   // out-of-range enum allows nothing
}

static void TestForestEverywhere() {
    // Forest (the Ambush map) is an arena like the others: every arena format, Duel and Tournament included, offers it.
    // Capture the flag, its old only format, was removed: no map allows it.
    const MapInfo& forest = *FindMap("/Game/Maps/Arenas/Map_Arena_Ambush_Test");
    CHECK(forest.arena && forest.pick && !forest.bigArena && !forest.abyss);
    for (Format f : {Format::FreeForAll, Format::TwoTeams, Format::ThreeTeams, Format::PlayersVsBots, Format::Duel, Format::LastManStanding,
                     Format::TeamDuel, Format::Riot, Format::Juggernaut, Format::Tag, Format::Infection, Format::CrossbowTDM, Format::Tournament})
        CHECK(MapAllowsFormat(forest, f));
    CHECK(MapAllowsFormat(forest, Format::Zombies) && !MapAllowsFormat(forest, Format::PitBridgeDuel));
    for (size_t i = 0; i < MapCount(); ++i) CHECK(!MapAllowsFormat(MapAt(i), Format::CaptureTheFlag));
    CHECK(NextMap(0, Format::CaptureTheFlag) == MapCount());
    // The Duel picker reaches Forest.
    const size_t fo = size_t(&forest - kMaps);
    bool reached = false;
    size_t at = 0;
    for (size_t step = 0; step < MapCount() && !reached; ++step) { at = NextMap(at, Format::Duel); reached = at == fo; }
    CHECK(reached);
}

static void TestNextMapCycles() {
    // Walking every map in the catalog cycles back to the start, and the allowed set is visited in order.
    const size_t n = MapCount();
    size_t cur = 0;
    size_t pickable = 0;
    for (size_t i = 0; i < n; ++i) if (MapAt(i).pick && MapAllowsFormat(MapAt(i), Format::FreeForAll)) ++pickable;
    for (size_t step = 0; step < pickable; ++step) cur = NextMap(cur, Format::FreeForAll);
    CHECK(cur == 0);                                                  // wraps back to the start
    const size_t lastIdx = n - 1;
    CHECK(NextMap(lastIdx, Format::FreeForAll) == 0);                 // wrap-around at the end

    // Cycle with Duel from a non-arena map: the first arena after it.
    const size_t hub = IndexOfName("Map_Hub_Tavern_Frank");
    const size_t duelNext = NextMap(hub, Format::Duel);
    CHECK(duelNext < n && MapAllowsFormat(MapAt(duelNext), Format::Duel));
    CHECK(duelNext == IndexOfName("Map_Arena_Ambush_Test"));          // past the big levels to the Forest arena

    // Duel skips the menu-only maps and the abyss; the full Duel cycle is every pickable Last man standing map once.
    std::set<size_t> seen;
    cur = 0;
    for (size_t step = 0; step < n; ++step) {
        cur = NextMap(cur, Format::Duel);
        CHECK(cur < n && MapAllowsFormat(MapAt(cur), Format::Duel));
        seen.insert(cur);
    }
    size_t arenas = 0;
    for (size_t i = 0; i < n; ++i) if (MapAt(i).pick && MapAllowsFormat(MapAt(i), Format::Duel)) ++arenas;
    CHECK(seen.size() == arenas);

    // Zombies: the Abyss and the arenas (#1349); the cycle never leaves them.
    const size_t abyss = IndexOfName("Abyss_Map_Open_EA");
    CHECK(MapAllowsFormat(MapAt(NextMap(abyss, Format::Zombies)), Format::Zombies) && NextMap(abyss, Format::Zombies) != abyss);
    for (size_t i = 0; i < n; ++i) CHECK(MapAllowsFormat(MapAt(NextMap(i, Format::Zombies)), Format::Zombies));

    // Skips disallowed and unpickable maps going forward: from Cutting the next team-capable pickable map is Forest.
    CHECK(NextMap(IndexOfName("Arena_Cutting_Map"), Format::TwoTeams) == IndexOfName("Map_Arena_Ambush_Test"));
    CHECK(NextMap(IndexOfName("Abyss_Map_Open_EA"), Format::Duel) == IndexOfName("Map_Arena_Alley"));   // past the Crypts map (no format's) and round to the first arena

    // Out-of-range current index still lands on a valid allowed map.
    CHECK(NextMap(n + 3, Format::Duel) < n);
    CHECK(MapAllowsFormat(MapAt(NextMap(n + 3, Format::Duel)), Format::Duel));
}

// The Crypts map: one catalog entry, the game's whole dungeon. No format may pick it; the Crypts modes (Gear::Crypts) play on it and
// nowhere else. The four mod-built layout maps are gone.
static void TestCryptsMap() {
    size_t cryptsMaps = 0;
    for (const MapInfo& m : kMaps) {
        if (!m.crypts) continue;
        ++cryptsMaps;
        CHECK(std::string(m.display) == "Crypts" && std::string(m.path) == "/Game/Maps/Test/ProceduralBlocksTest/Map_Procedural_Block_Test_Main");
        CHECK(m.pick && !m.arena && !m.bigArena && !m.abyss);
        CHECK(FindMap(m.path) == &m && FindMap("Map_Procedural_Block_Test_Main") == &m);
        for (uint8_t i = 0; i < kFormatCount; ++i) CHECK(!MapAllowsFormat(m, Format(i)));   // no format's own map
        CHECK(MapAllowsMatch(m, Format::LastManStanding, Gear::Crypts) && MapAllowsMatch(m, Format::PlayersVsBots, Gear::Crypts));
        CHECK(!MapAllowsMatch(m, Format::LastManStanding, Gear::Own) && !MapAllowsMatch(m, Format::Zombies, Gear::Crypts));
    }
    if constexpr (kGameLine == GameLine::V07) CHECK(cryptsMaps == 1 && CryptsMapIndex() < MapCount() && kMaps[CryptsMapIndex()].crypts);
    else CHECK(cryptsMaps == 0 && CryptsMapIndex() == MapCount() && !FindMap("Map_Procedural_Block_Test_Main"));
    CHECK(!FindMap("Map_Procedural_Block_Test_Main#Purgatory") && !FindMap("Map_Procedural_Block_Test_Main#Catacombs") && !FindMap("Map_Procedural_Block_Test_Main#Kitchen"));
    for (const char* gone : {"Purgatory", "Boss Hall", "Descent", "Catacombs"})
        for (const MapInfo& m : kMaps) CHECK(std::string(m.display) != gone);
    // The Crypts modes never play on another map; the fight after a Crypt Royale run is on the Fight map, which is never the Crypts.
    for (const MapInfo& m : kMaps) {
        if (m.crypts) { CHECK(!MapAllowsFight(m, Format::LastManStanding)); continue; }
        CHECK(!MapAllowsMatch(m, Format::LastManStanding, Gear::Crypts) && !MapAllowsMatch(m, Format::FreeForAll, Gear::Crypts));
    }
    // the Fight map still opens on the Abyss
    for (Format f : {Format::LastManStanding, Format::FreeForAll, Format::TwoTeams, Format::PlayersVsBots})
        CHECK(CryptsDefaultMap(f) == IndexOfName("Abyss_Map_Open_EA"));
}

int main() {
    TestCatalog();
    TestCryptsMap();
    TestFindByPath();
    TestFindByShortName();
    TestFindUnknown();
    TestFormatFilter();
    TestForestEverywhere();
    TestNextMapCycles();
    if (g_fail) { std::printf("test_hsm_maps: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_maps: all passed\n");
    return 0;
}
