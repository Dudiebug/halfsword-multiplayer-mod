// Keeps a multiplayer session out of the player's own game save (session/hsm_save_guard.h has the rule).
//
// While the guard is on: GameProgress.sav is backed up (a unique HSMMP_backup_*_GameProgress.sav next to it), and the
// game instance's own Save Game, Reset Player Character, Override Player Character Equipment, Delete Save and Load
// Game are blocked in the script VM. When it goes off: the backup is put back if the game wrote the save anyway, the game
// instance is reloaded from it (Load Game) and the settings it had before the session (play mode, Free Mode, ...) are
// written back, so the tavern after a session is the one before it. A backup whose process is gone (a crash) is put
// back at the next start. Game thread only.
//
// A session's Progression plays on the multiplayer career instead (session/hsm_mp_career.h): HSMMP_Progression.sav (or the
// _slotN file of the slot the player picked),
// read in through the game's own Load Game and written out through its own Save Game, each time with the player's own
// save put straight back into the GameProgress slot.
#pragma once
#include "gameplay/adapter.h"
#include "hsm_protocol.h"
#include "session/hsm_mp_career.h"
#include "session/hsm_save_guard.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hsm::game {

// Win32 file identity captured before a recovery attempt. It intentionally uses metadata available even when another
// process has the save open; a retry must prove this is still the same target before replacing it.
struct SaveFileIdentity {
    bool known = false;
    bool exists = false;
    uint64_t bytes = 0;
    uint64_t creation = 0;
    uint64_t write = 0;
    uint64_t digest = 0;   // zero for older markers with timestamps only
    // The backup never changes when a career borrows the slot. A missing original differs from an empty file.
    struct Origin { bool exists = false; uint64_t bytes = 0, digest = 0; } original{};
    void SetSlot(SaveFileIdentity next) { next.original = original; *this = next; }
};

// Startup sweep (S1): backups left by sessions that did not end are restored, kept aside or ignored before anything
// else, even with role=off. Win32 only (resolves %LOCALAPPDATA%\HalfSwordUE5\Saved\SaveGames itself).
void SweepAtStartup();

// A game with some mods off is a sandbox for the player's saves (session/hsm_save_sandbox.h). SaveSandboxEarly: DllMain,
// after ApplySwitchEarly and before the engine runs: waits for the game that restarted this one (-hsmwaitfor), puts back
// saves left pending by a game with mods off that did not close, then copies the saves to a dated folder in
// Saved\HSMMP_SaveBackups (save_backup=1, or always for a game with mods off: mods_off_save_restore=1, marked pending).
// SaveSandboxAtExit: DllMain at a process exit: the pending copies go back over the slots. Both Win32 only, no log;
// SaveSandboxLog (the worker thread, once the log is open) writes what the start did.
void SaveSandboxEarly();
void SaveSandboxAtExit();
void SaveSandboxLog();

#ifdef HSM_SAVE_GUARD_RESTORE_TEST
// Test-only entry points for tests/test_restore.cpp; the normal DLL has no additional exports.
enum class SaveRestoreTestResult : uint8_t { Restored, Pending, Conflict };
SaveRestoreTestResult TestRestoreFiles(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected,
                                      bool& captured);
bool TestTrackSlot(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected);
bool TestBeginBorrow(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected);
bool TestRefillSlot(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected);
bool TestWriteCareerFiles(const std::wstring& dir, int slot, const std::vector<uint8_t>& bytes);
bool TestCleanupRestoreFiles(const std::wstring& dir, const std::wstring& backup);
bool TestPublishCareer(const std::wstring& dir, const std::wstring& backup, const std::vector<uint8_t>& bytes,
                       SaveFileIdentity& expected);
bool TestRecoveryNote(const std::wstring& marker, const std::wstring& blocked, const std::wstring& inSaves,
                      bool& retry, std::string& left);
bool TestPutBackFolder(const std::wstring& saves, const std::wstring& folder, void (*afterStage)(const wchar_t*) = nullptr, bool* manual = nullptr);
bool TestSweepRestoreFiles(const std::wstring& dir);
#endif

class SaveGuard {
public:
    // Every tick. joined: in a session (lobby joined or hosting); matchLevel: this machine is in a session fight level (the
    // fight-only blocks); holdLevel: a level that holds the guard after the session ends (session::GuardHoldsLevel).
    void Tick(Adapter& adapter, bool joined, bool matchLevel, bool holdLevel);
    bool Blocking() const { return policy_.Blocking(); }

    // The multiplayer career. In a session, this machine is about to open a level: progression = a career level (Free
    // Mode off, not a menu). Entering Progression reads the career in (a new one the first time), leaving it writes the
    // career out. host: the career's Day Time stays; a client keeps the one the host's travel brings, so every machine
    // lights the level alike. Call it before the travel's settings are set on the game instance.
    // slot: the career slot (1..session::kCareerSlots) the next load reads; a career held keeps its own until it is written back.
    void CareerTravel(Adapter& adapter, bool progression, bool host, int slot = 1);
    void CareerHubLoaded(Adapter& adapter);    // the Tavern of a session loaded: the career is written as it is now
    bool CareerLoaded() const { return career_.Loaded(); }
    // A Progression fight's end (session/hsm_career.h): the game's own capture, Override Player Character Equipment with Keep
    // Exact Values false (the body, the kit of a clean win, the bolts). Only that call goes through the guard; the Save Game it
    // ends with stays blocked (the career is written in the Tavern). False when it could not be called.
    bool CaptureFightEnd(Adapter& adapter);

private:
    void Hook();
    bool LoadCareer(Adapter& adapter, bool host);
    bool SaveCareer(Adapter& adapter, const char* why);
    bool DeleteCareer();                  // the Tavern's DELETE SAVE in a session: the career's file goes (kept one step back)
    bool BackupOnDisk(const std::wstring& dir) const;
    void Backup(Adapter& adapter);
    void Restore(Adapter& adapter);
    void RestoreLeft(Adapter& adapter);   // once per process: backups of sessions whose process is gone
    void RetryPutBack(Adapter& adapter);   // a failed put-back keeps the backup; tried again every few seconds
    void RetryCleanup(Adapter& adapter);   // a completed restore's marker makes backup deletion safe to retry
    void FinishRestore(Adapter& adapter, const char* outcome);
    static void Reload(Adapter& adapter);

    session::SaveGuardPolicy policy_;
    session::MpCareer career_;
    bool own_ = false;                    // the guard's own call of a blocked function (the career's load and save) goes through
    const char* passOne_ = nullptr;       // the one blocked function let through for this call (the fight end's capture), not what it calls
    bool hooked_ = false, leftChecked_ = false, hookFailLogged_ = false;
    bool matchLevel_ = false;             // this tick's matchLevel (the fight-only blocks)
    bool holdLevel_ = false;              // this tick's holdLevel
    std::wstring backup_;                 // this session's active backup file (empty: none made or recovery complete)
    std::vector<std::wstring> cleanup_;   // backups already restored; their durable .done markers make deletion safe
    SaveFileIdentity restoreTarget_{};    // observed at Backup, advanced only by a slot borrow or refill
    bool restoreTargetCaptured_ = false;  // final restore started, so a rejoin must not borrow the slot
    unsigned backupSequence_ = 0;         // makes every session in this process use a fresh backup name
    std::wstring careerDir_;              // the SaveGames folder of the career held (set by its load)
    std::vector<Setting> settings_;       // the game instance's settings before the session
    unsigned blocked_ = 0;                // calls blocked this session
    unsigned hookRetryTicks_ = 0, putBackTicks_ = 0, putBackTries_ = 0, cleanupTicks_ = 0;
};

}  // namespace hsm::game
