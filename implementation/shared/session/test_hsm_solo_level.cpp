// Unit tests for hsm_solo_level.h. Run via implementation/shared/run_tests.sh test_hsm_solo_level.
#include "session/hsm_solo_level.h"
#include "session/hsm_stock_maps.h"
#include <cstdio>
#include <cstring>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

using namespace hsm;

// The map the Seer and the start menu open, as a full path (the travel hook's name) and as the world's short name.
static void TestDungeonIsSolo() {
    CHECK(IsSoloLevel("/Game/Maps/Test/ProceduralBlocksTest/Map_Procedural_Block_Test_Main"));
    CHECK(IsSoloLevel("Map_Procedural_Block_Test_Main"));
    CHECK(IsSoloLevel("/Game/Maps/Test/ProceduralBlocksTest/Dungeon_Probe"));   // the folder alone is enough
    CHECK(IsSoloLevel("/Game/Maps/Test/ProceduralBlocksTest/Logic/Map_Procedural_Block_Test_Module_Hall_1_Arena_Logic"));
}

// Every arena a lobby can play, and the menus and the Tavern, stay multiplayer levels.
static void TestOtherLevelsAreNot() {
    CHECK(!IsSoloLevel(""));
    CHECK(!IsSoloLevel("/Game/Maps/Map_Hub_Tavern_Frank"));
    CHECK(!IsSoloLevel("/Game/Maps/Menus/Map_Menu_Startup"));
    CHECK(!IsSoloLevel("Arena_Cutting_Map"));
    CHECK(!IsSoloLevel("Abyss_Map_Open_EA"));
}

// The stock pak: only the procedural block test maps are solo, and every one of those is.
static void TestStockMaps() {
    for (const char* p : kStockMapPaths) {
        const bool procedural = std::strstr(p, "ProceduralBlocksTest") != nullptr;
        CHECK(IsSoloLevel(p) == procedural);
    }
    // The stock list is generated per build: 0.7.0.x's pak has the procedural block maps, 0.6.1.5's has none.
}

// A Crypts gather (#3199) opens the dungeon's main map on purpose, and only that one, only while its run is opening.
static void TestGatherRun() {
    CHECK(IsSoloLevel(kCryptsLevel));
    CHECK(SoloLevelAllowed(kCryptsLevel, true) && !SoloLevelAllowed(kCryptsLevel, false));
    CHECK(SoloLevelAllowed("Map_Procedural_Block_Test_Main", true));                     // the world's short name
    CHECK(!SoloLevelAllowed("/Game/Maps/Test/ProceduralBlocksTest/Dungeon_Probe", true));   // another solo level: never
    CHECK(!SoloLevelAllowed("/Game/Maps/Test/ProceduralBlocksTest/Logic/Map_Procedural_Block_Test_Module_Hall_1_Arena_Logic", true));
    for (bool run : {false, true}) {                                                      // the rest: always
        CHECK(SoloLevelAllowed("/Game/Maps/Abyss/Abyss_Map_Open_EA", run));
        CHECK(SoloLevelAllowed("/Game/Maps/Menus/Map_Menu_Startup", run));
        CHECK(SoloLevelAllowed("", run));
    }
    int opened = 0;
    for (const char* p : kStockMapPaths) opened += SoloLevelAllowed(p, true) && IsSoloLevel(p);
    int procedural = 0;
    for (const char* p : kStockMapPaths) procedural += std::strstr(p, "ProceduralBlocksTest") != nullptr;
    CHECK(opened == (procedural > 0 ? 1 : 0));                                            // one stock solo map opens for a gather
}

// The bare Crypts level is both things now: Crypt Royale Apart opens it as each machine's own run, and Grave Robbers (or a Together
// run) opens it as the one shared dungeon. The name says "dungeon level" either way; the run decides whether it may open.
static void TestSoloVersusShared() {
    const std::string level = "/Game/Maps/Test/ProceduralBlocksTest/Map_Procedural_Block_Test_Main";
    CHECK(IsSoloLevel(level) && std::string(kCryptsLevel) == level);                    // still the dungeon level by name
    CHECK(!SoloLevelAllowed(level, false, false));                                      // a menu or a lobby fight: never
    CHECK(SoloLevelAllowed(level, true, false));                                        // Apart: this machine's own run
    CHECK(SoloLevelAllowed(level, false, true));                                        // shared: the host's dungeon for everyone
    CHECK(SoloLevelAllowed(level, true, true));
    CHECK(SoloLevelAllowed(level, true) == SoloLevelAllowed(level, true, false));       // the old two-argument call is the Apart one
    for (bool g : {false, true})
        for (bool sh : {false, true}) {
            CHECK(!SoloLevelAllowed("/Game/Maps/Test/ProceduralBlocksTest/Dungeon_Probe", g, sh));   // another solo level: never
            CHECK(SoloLevelAllowed("/Game/Maps/Abyss/Abyss_Map_Open_EA", g, sh));
        }
    // The old layout tags are not a thing any more: the dungeon level with a tag is still the dungeon level, and nothing opens it by tag.
    CHECK(IsSoloLevel(level + "#Descent") && IsSoloLevel(level + "#Kitchen"));
}

int main() {
    TestDungeonIsSolo();
    TestSoloVersusShared();
    TestGatherRun();
    TestOtherLevelsAreNot();
    TestStockMaps();
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("hsm_solo_level: all tests passed\n");
    return 0;
}
