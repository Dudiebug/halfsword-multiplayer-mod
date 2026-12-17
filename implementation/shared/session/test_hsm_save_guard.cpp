// Unit tests for hsm_save_guard.h. Run via implementation/shared/run_tests.sh test_hsm_save_guard.
#include "session/hsm_save_guard.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::session;

static void TestOffUntilJoined() {
    SaveGuardPolicy g;
    CHECK(g.Update(false, false) == SaveAction::None);
    CHECK(g.Update(false, true) == SaveAction::None);   // a single-player fight is not guarded
    CHECK(!g.Blocking());
}

static void TestJoiningBacksUpOnce() {
    SaveGuardPolicy g;
    CHECK(g.Update(true, false) == SaveAction::Backup);
    CHECK(g.Blocking());
    CHECK(g.Update(true, false) == SaveAction::None);
    CHECK(g.Update(true, true) == SaveAction::None);
    CHECK(g.Blocking());
}

static void TestLeavingInAMenuRestores() {
    SaveGuardPolicy g;
    g.Update(true, true);
    CHECK(g.Update(false, false) == SaveAction::Restore);
    CHECK(g.Blocking() && g.RestorePending());
    CHECK(g.Update(false, false) == SaveAction::None);
    g.CompleteRestore(true);
    CHECK(!g.Blocking());
}

static void TestLeavingInAFightHoldsUntilTheMenu() {
    SaveGuardPolicy g;
    g.Update(true, true);
    CHECK(g.Update(false, true) == SaveAction::None);   // still in the session's fight level: still blocking
    CHECK(g.Blocking());
    CHECK(g.Update(false, true) == SaveAction::None);
    CHECK(g.Update(false, false) == SaveAction::Restore);
    CHECK(g.Blocking());
    g.CompleteRestore(true);
    CHECK(!g.Blocking());
}

static void TestRejoiningWhileHeldKeepsTheFirstBackup() {
    SaveGuardPolicy g;
    CHECK(g.Update(true, true) == SaveAction::Backup);
    CHECK(g.Update(false, true) == SaveAction::None);
    CHECK(g.Update(true, true) == SaveAction::None);    // the save on disk is still the original one
    CHECK(g.Update(false, false) == SaveAction::Restore);
    g.CompleteRestore(true);
}

static void TestASecondSessionBacksUpAgain() {
    SaveGuardPolicy g;
    g.Update(true, false);
    CHECK(g.Update(false, false) == SaveAction::Restore);
    g.CompleteRestore(true);
    CHECK(g.Update(true, false) == SaveAction::Backup);
}

static void TestFailedRestoreStaysGuardedAndCanBeRejoined() {
    SaveGuardPolicy g;
    CHECK(g.Update(true, false) == SaveAction::Backup);
    CHECK(g.Update(false, false) == SaveAction::Restore);
    CHECK(g.Blocking() && g.RestorePending());
    g.CompleteRestore(false);
    CHECK(g.Blocking() && g.RestorePending());
    CHECK(g.Update(false, false) == SaveAction::None);
    CHECK(g.Update(true, false) == SaveAction::None);    // no second backup while the first is still pending
    CHECK(g.Blocking() && !g.RestorePending());
    CHECK(g.Update(false, false) == SaveAction::Restore);
    g.CompleteRestore(true);
    CHECK(!g.Blocking());
}

static void TestLeftBackups() {
    CHECK(RestoreLeftBackup(true, false, false));    // its process is gone: put it back
    CHECK(!RestoreLeftBackup(true, true, false));    // another running copy of the game owns it
    CHECK(!RestoreLeftBackup(true, false, true));    // this process's own
    CHECK(!RestoreLeftBackup(false, false, false));
}

// A session that ends while this machine is in its Crypts run: the guard holds until the menu.
static void TestCryptsRunHolds() {
    CHECK(GuardHoldsLevel(true, false) && GuardHoldsLevel(false, true) && !GuardHoldsLevel(false, false));
    SaveGuardPolicy g;
    CHECK(g.Update(true, GuardHoldsLevel(false, true)) == SaveAction::Backup);
    CHECK(g.Update(false, GuardHoldsLevel(false, true)) == SaveAction::None && g.Blocking());
    CHECK(g.Update(false, GuardHoldsLevel(false, false)) == SaveAction::Restore && g.Blocking());
    g.CompleteRestore(true);
    CHECK(!g.Blocking());
}

int main() {
    TestOffUntilJoined();
    TestCryptsRunHolds();
    TestJoiningBacksUpOnce();
    TestLeavingInAMenuRestores();
    TestLeavingInAFightHoldsUntilTheMenu();
    TestRejoiningWhileHeldKeepsTheFirstBackup();
    TestASecondSessionBacksUpAgain();
    TestFailedRestoreStaysGuardedAndCanBeRejoined();
    TestLeftBackups();
    if (g_fail) { std::printf("test_hsm_save_guard: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_save_guard: ok\n");
    return 0;
}
