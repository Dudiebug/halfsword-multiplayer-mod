// Unit tests for hsm_mp_career.h. Run via implementation/shared/run_tests.sh test_hsm_mp_career.
#include "session/hsm_mp_career.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm::session;

static void TestLobbyFightsNeverTouchIt() {
    MpCareer m;
    CHECK(m.Travel(false, true) == CareerStep::None);   // a lobby fight or a menu, no career held
    CHECK(m.HubLoaded() == CareerStep::None);
    CHECK(m.SessionOver() == CareerStep::None);
    CHECK(!m.Loaded());
}

static void TestEnteringProgressionLoadsOnce() {
    MpCareer m;
    CHECK(m.Travel(true, true) == CareerStep::Load);
    m.Done(CareerStep::Load, true);
    CHECK(m.Loaded());
    CHECK(m.Travel(true, true) == CareerStep::None);    // the Tavern to a fight and back: the same career, in memory
    CHECK(m.Travel(true, true) == CareerStep::None);
}

static void TestUnguardedSessionKeepsNothing() {
    MpCareer m;
    CHECK(m.Travel(true, false) == CareerStep::None);   // no backup of the player's own save: the slot is not borrowed
    CHECK(!m.Loaded());
    CHECK(m.HubLoaded() == CareerStep::None);
    CHECK(m.SessionOver() == CareerStep::None);
}

static void TestHubKeepsAndStays() {
    MpCareer m;
    m.Travel(true, true); m.Done(CareerStep::Load, true);
    CHECK(m.HubLoaded() == CareerStep::Keep);
    m.Done(CareerStep::Keep, true);
    CHECK(m.Loaded());                                   // a checkpoint is no hand-over
    m.Done(CareerStep::Keep, false);
    CHECK(m.Loaded());                                   // nor a failed one
}

static void TestLeavingProgressionSaves() {
    MpCareer m;
    m.Travel(true, true); m.Done(CareerStep::Load, true);
    CHECK(m.Travel(false, true) == CareerStep::Save);   // to a lobby fight or the menu: before its setup reaches the career
    m.Done(CareerStep::Save, true);
    CHECK(!m.Loaded());
    CHECK(m.SessionOver() == CareerStep::None);          // saved already, and the game instance holds no career
    CHECK(m.Travel(true, true) == CareerStep::Load);    // back to the Tavern: read in again
}

static void TestAFailedSaveStillLetsGo() {
    MpCareer m;
    m.Travel(true, true); m.Done(CareerStep::Load, true);
    m.Done(CareerStep::Save, false);
    CHECK(!m.Loaded());                                  // the game instance is about to hold something else
    CHECK(m.SessionOver() == CareerStep::None);
}

static void TestSessionOverSaves() {
    MpCareer m;
    m.Travel(true, true); m.Done(CareerStep::Load, true);
    CHECK(m.SessionOver() == CareerStep::Save);
    m.Done(CareerStep::Save, true);
    CHECK(!m.Loaded());
    CHECK(m.SessionOver() == CareerStep::None);
}

static void TestAFailedLoadWaitsForTheNextVisit() {
    MpCareer m;
    CHECK(m.Travel(true, true) == CareerStep::Load);
    m.Done(CareerStep::Load, false);
    CHECK(!m.Loaded());
    CHECK(m.Travel(true, true) == CareerStep::None);    // the Tavern's fights would fail the same way
    CHECK(m.HubLoaded() == CareerStep::None);
    CHECK(m.Travel(false, true) == CareerStep::None);   // Progression left
    CHECK(m.Travel(true, true) == CareerStep::Load);    // the next visit tries again
    m.Done(CareerStep::Load, false);
    CHECK(m.SessionOver() == CareerStep::None);          // disconnect directly from the Tavern
    CHECK(m.Travel(true, true) == CareerStep::Load);    // a new session can retry the same slot
}

// The report: the Tavern's DELETE SAVE did nothing in a session. It deletes the multiplayer career, and nothing saves it back.
static void TestDeleteSave() {
    MpCareer m;
    CHECK(m.DeleteAsked() == CareerStep::None);                // no career held: blocked, the player's own save stays
    m.Travel(true, true); m.Done(CareerStep::Load, true);
    CHECK(m.DeleteAsked() == CareerStep::Delete);
    m.Done(CareerStep::Delete, true);
    CHECK(!m.Loaded() && m.SessionOver() == CareerStep::None);  // gone: the session's end keeps nothing of it
    CHECK(m.Travel(false, true) == CareerStep::None);           // the confirm's trip to the menu saves nothing either
    CHECK(m.Travel(true, true) == CareerStep::Load);            // the next Progression: no file, a new career
    m.Done(CareerStep::Load, true);
    m.Done(CareerStep::Delete, false);                          // the file could not go: the career stays held, as it was
    CHECK(m.Loaded() && m.HubLoaded() == CareerStep::Keep);
}

static void TestSources() {
    CHECK(CareerSourceFor(false, false, false) == CareerSource::Refuse);   // sharing violation before the file opens
    CHECK(CareerSourceFor(false, false, true) == CareerSource::Refuse);
    CHECK(CareerSourceFor(false, true, false) == CareerSource::Fresh);      // ERROR_FILE_NOT_FOUND
    CHECK(CareerSourceFor(false, true, true) == CareerSource::Fresh);
    CHECK(CareerSourceFor(true, true, true) == CareerSource::File);
    CHECK(CareerSourceFor(true, true, false) == CareerSource::FreshSetAside);
    CHECK(CareerSourceFor(true, false, false) == CareerSource::Refuse);   // never a fresh career over a file it could not read
    CHECK(CareerSourceFor(true, false, true) == CareerSource::Refuse);
}

// Public #4660: three career slots. Slot 1 keeps the original names; the pick holds while a career is in memory.
static void TestSlotNames() {
    CHECK(CareerFileName(1, CareerFile::Main) == "HSMMP_Progression.sav");           // what every earlier build wrote
    CHECK(CareerFileName(1, CareerFile::Prev) == "HSMMP_Progression.prev.sav");
    CHECK(CareerFileName(2, CareerFile::Main) == "HSMMP_Progression_slot2.sav");
    CHECK(CareerFileName(3, CareerFile::Prev) == "HSMMP_Progression_slot3.prev.sav");
    CHECK(CareerAsidePrefix(1) == "HSMMP_Progression_bad_" && CareerAsidePrefix(3) == "HSMMP_Progression_slot3_bad_");
    for (int a = 1; a <= kCareerSlots; ++a)
        for (int b = 1; b <= kCareerSlots; ++b) {
            if (a == b) continue;                                                      // no two slots share a file
            CHECK(CareerFileName(a, CareerFile::Main) != CareerFileName(b, CareerFile::Main));
            CHECK(CareerFileName(a, CareerFile::Prev) != CareerFileName(b, CareerFile::Prev));
            CHECK(CareerFileName(a, CareerFile::Main) != CareerFileName(b, CareerFile::Prev));
            CHECK(CareerAsidePrefix(a) != CareerAsidePrefix(b));
        }
    // The player's own save is in no slot.
    for (int a = 1; a <= kCareerSlots; ++a) CHECK(CareerFileName(a, CareerFile::Main) != "GameProgress.sav");
}

static void TestSlotPick() {
    CHECK(ClampCareerSlot(0) == 1 && ClampCareerSlot(-4) == 1 && ClampCareerSlot(4) == 1 && ClampCareerSlot(99) == 1);   // a bad INI value: slot 1
    CHECK(ClampCareerSlot(1) == 1 && ClampCareerSlot(2) == 2 && ClampCareerSlot(3) == 3);
    CHECK(NextCareerSlot(1) == 2 && NextCareerSlot(2) == 3 && NextCareerSlot(3) == 1 && NextCareerSlot(9) == 2);
    MpCareer m;
    CHECK(m.Slot() == 1);                                // nothing chosen: the original career
    m.ChooseSlot(3);
    CHECK(m.Slot() == 3);
    m.ChooseSlot(7);
    CHECK(m.Slot() == 1);
    m.ChooseSlot(2);
    CHECK(m.Travel(true, true) == CareerStep::Load);
    m.Done(CareerStep::Load, true);
    m.ChooseSlot(3);                                     // picked in the Tavern: waits, the held career is slot 2's
    CHECK(m.Slot() == 2);
    CHECK(m.HubLoaded() == CareerStep::Keep);
    m.Done(CareerStep::Keep, true);
    CHECK(m.Slot() == 2);
    m.ChooseSlot(1);
    CHECK(m.Slot() == 2 && m.DeleteAsked() == CareerStep::Delete);   // Delete Save goes for the slot held
    CHECK(m.Travel(false, true) == CareerStep::Save);
    m.Done(CareerStep::Save, true);
    m.ChooseSlot(3);                                     // not held now: the pick takes
    CHECK(m.Slot() == 3 && m.Travel(true, true) == CareerStep::Load);
    // A failed load holds nothing, so a new pick takes at once.
    MpCareer f;
    f.ChooseSlot(2);
    f.Travel(true, true); f.Done(CareerStep::Load, false);
    f.ChooseSlot(3);
    CHECK(f.Slot() == 3 && f.Travel(true, true) == CareerStep::Load);   // slot 2 failed; slot 3 is tried at once
}

int main() {
    TestSlotNames();
    TestSlotPick();
    TestDeleteSave();
    TestLobbyFightsNeverTouchIt();
    TestEnteringProgressionLoadsOnce();
    TestUnguardedSessionKeepsNothing();
    TestHubKeepsAndStays();
    TestLeavingProgressionSaves();
    TestAFailedSaveStillLetsGo();
    TestSessionOverSaves();
    TestAFailedLoadWaitsForTheNextVisit();
    TestSources();
    if (g_fail) { std::printf("test_hsm_mp_career: %d failure(s)\n", g_fail); return 1; }
    std::printf("test_hsm_mp_career: ok\n");
    return 0;
}
