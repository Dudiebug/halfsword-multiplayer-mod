// Unit tests for hsm_save_sandbox.h. Run via implementation/shared/run_tests.sh test_hsm_save_sandbox.
#include "session/hsm_save_sandbox.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::session;

static void TestPlayerSaveNames() {
    // The game's own slots (GI_Settings, UI_MainMenuSNF, BP_PlayerInventory, Abyss_Map_Open_EA).
    for (const char* n : {"GameProgress.sav", "SG Player Equipment.sav", "SG Gauntlet Progress.sav", "Settings.sav", "Save_Crash.sav",
                          "gameprogress.SAV"})
        CHECK(IsPlayerSaveName(n));
    // HSMMod's own files: temporary slots, session backups, the multiplayer career, a half-written file.
    for (const char* n : {"HSMMP_tmp_42_1.sav", "HSMMP_backup_7_GameProgress.sav", "HSMMP_Progression.sav", "hsmmp_progression.prev.sav",
                          "GameProgress.sav.hsmtmp", "GameProgress", ".sav", "", "notes.txt", "a/b.sav", "..\\x.sav", "C:x.sav"})
        CHECK(!IsPlayerSaveName(n));
    CHECK(IsPlayerSaveName(L"SG Player Equipment.sav"));
    CHECK(!IsPlayerSaveName(L"HSMMP_Progression.sav"));
}

static void TestSettingsStayOutOfTheSandbox() {
    CHECK(!SandboxedName(L"Settings.sav") && !SandboxedName(L"SETTINGS.sav"));
    CHECK(SandboxedName(L"GameProgress.sav") && SandboxedName(L"SG Player Equipment.sav") && SandboxedName(L"MySettings.sav"));
    CHECK(SandboxedName(L"Settings2.sav"));
    CHECK(!SandboxedName(L"HSMMP_Progression.sav"));
}

static void TestStart() {
    // The reported failure: a game with mods off. Its saves are copied and marked pending.
    SandboxStart s = DecideSandboxStart(false, true, true, true);
    CHECK(!s.putBack && s.snapshot && s.pending);
    // With save_backup=0 the game with mods off still gets its pending copy.
    s = DecideSandboxStart(false, true, false, true);
    CHECK(s.snapshot && s.pending);
    // mods_off_save_restore=0: a plain backup only (or none).
    s = DecideSandboxStart(false, true, true, false);
    CHECK(s.snapshot && !s.pending);
    s = DecideSandboxStart(false, true, false, false);
    CHECK(!s.snapshot && !s.pending);
    // An ordinary start: a plain backup.
    s = DecideSandboxStart(false, false, true, true);
    CHECK(!s.putBack && s.snapshot && !s.pending);
    // A game with mods off that crashed: its copies go back first, whatever the keys say now.
    s = DecideSandboxStart(true, false, false, false);
    CHECK(s.putBack && !s.snapshot && !s.pending);
    // ... and when this game has mods off again, a fresh pending copy is made after the put-back.
    s = DecideSandboxStart(true, true, true, true);
    CHECK(s.putBack && s.snapshot && s.pending);
}

static void TestSnapshotNeeded() {
    CHECK(SnapshotNeeded(true, true));    // pending: always its own folder
    CHECK(SnapshotNeeded(false, false));  // changed saves
    CHECK(!SnapshotNeeded(false, true));  // unchanged: no new folder
}

static void TestFolderNames() {
    CHECK(BackupFolderName(2026, 11, 28, 9, 5, 7, 0) == "20261128T090507Z");
    CHECK(BackupFolderName(2026, 11, 28, 9, 5, 7, 3) == "20261128T090507Z_3");
    CHECK(IsBackupFolderName("20261128T090507Z") && IsBackupFolderName("20261128T090507Z_12"));
    for (const char* n : {"", "20261128T090507", "20261128X090507Z", "2026112aT090507Z", "20261128T090507Z_", "20261128T090507Z_x", ".", "..",
                          "keep me"})
        CHECK(!IsBackupFolderName(n));
    CHECK(BackupFolderName(2026, 1, 2, 3, 4, 5, 0) < BackupFolderName(2026, 1, 2, 3, 4, 6, 0));
}

static void TestRetention() {
    std::vector<std::string> names;
    for (unsigned i = 0; i < 13; ++i) names.push_back(BackupFolderName(2026, 11, 1 + i, 0, 0, 0, 0));
    names.push_back("my own folder");
    std::vector<std::string> gone = BackupsToRemove(names, 10, "");
    CHECK(gone.size() == 3 && gone[0] == "20261101T000000Z" && gone[2] == "20261103T000000Z");
    // A pending folder is never removed, even when it is among the oldest.
    gone = BackupsToRemove(names, 10, "20261102T000000Z");
    CHECK(gone.size() == 2 && gone[0] == "20261101T000000Z" && gone[1] == "20261103T000000Z");
    CHECK(BackupsToRemove({"20261101T000000Z", "x"}, 10, "").empty());
    CHECK(BackupsToRemove(names, 0, "").size() == 13);
}

int main() {
    TestPlayerSaveNames();
    TestSettingsStayOutOfTheSandbox();
    TestStart();
    TestSnapshotNeeded();
    TestFolderNames();
    TestRetention();
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("hsm_save_sandbox: all tests passed\n");
    return 0;
}
