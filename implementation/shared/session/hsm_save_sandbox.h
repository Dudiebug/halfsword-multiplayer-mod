// The player's save files around a game started with some mods off (pure, no engine types).
//
// A lobby that needs some of the player's mods off restarts the game with those mods' files set aside
// (gameplay/mod_rules.cpp). That game loads the save without the modded weapons and armour (their classes are not
// there), and the game's own saves in it (the main menu, the Tavern, level loads) wrote the save back without them:
// the modded items were gone for good once the mods came back (a player's report, 2026-11-27). So a game with mods
// off is a sandbox for the player's saves: before the engine starts, every player save is copied to a dated backup
// folder; when that game closes, the copies go back over the slots, and a player save that game made is moved into the
// backup folder (never deleted). A game that does not close the ordinary way (a crash, a kill) leaves the copies
// marked pending, and the next start puts them back before its engine reads them.
//
// The same dated backup is made at every start (save_backup=1), kept to the newest kKeepBackups, skipped when the saves
// are unchanged since the newest one: a copy of the saves to go back to by hand.
#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

namespace hsm::session {

constexpr size_t kKeepBackups = 10;   // dated backup folders kept (a pending one is never removed)

// A file in SaveGames that is the player's: "<slot>.sav", not one of HSMMod's own (HSMMP_ prefix: temporary slots, the
// session backups, the multiplayer career, which a game with mods off must keep writing) and not a half-written
// ".hsmtmp". Case-insensitive, as Windows names are. Works on narrow and wide names.
template <class C>
bool IsPlayerSaveName(std::basic_string_view<C> name) {
    auto lower = [](C c) { return c >= C('A') && c <= C('Z') ? C(c - C('A') + C('a')) : c; };
    auto startsWith = [&](std::string_view p) {
        if (name.size() < p.size()) return false;
        for (size_t i = 0; i < p.size(); ++i) if (lower(name[i]) != C(p[i])) return false;
        return true;
    };
    auto endsWith = [&](std::string_view s) {
        if (name.size() < s.size()) return false;
        const size_t at = name.size() - s.size();
        for (size_t i = 0; i < s.size(); ++i) if (lower(name[at + i]) != C(s[i])) return false;
        return true;
    };
    if (name.size() <= 4 || !endsWith(".sav")) return false;
    for (C c : name) if (c == C('/') || c == C('\\') || c == C(':')) return false;
    return !startsWith("hsmmp_");
}
inline bool IsPlayerSaveName(const char* n) { return IsPlayerSaveName(std::string_view(n)); }
inline bool IsPlayerSaveName(const wchar_t* n) { return IsPlayerSaveName(std::wstring_view(n)); }

// Put back after a game with mods off: every player save but the settings (SG_Settings holds only toggles and numbers,
// no item, so graphics or control changes made in that game stay).
template <class C>
bool SandboxedName(std::basic_string_view<C> name) {
    if (!IsPlayerSaveName(name)) return false;
    constexpr std::string_view kSettings = "settings.sav";
    if (name.size() != kSettings.size()) return true;
    for (size_t i = 0; i < name.size(); ++i) {
        C c = name[i];
        if (c >= C('A') && c <= C('Z')) c = C(c - C('A') + C('a'));
        if (c != C(kSettings[i])) return true;
    }
    return false;
}
inline bool SandboxedName(const wchar_t* n) { return SandboxedName(std::wstring_view(n)); }

// At a start, before the engine: what happens to the saves.
struct SandboxStart {
    bool putBack = false;    // copies left pending by a game with mods off that did not close the ordinary way go back first
    bool snapshot = false;   // a dated backup is made now
    bool pending = false;    // ... and marked pending: this game has mods off and its copies go back when it closes
};
// pendingLeft: a pending backup is there from an earlier game. modsOff: this game starts with some mods off.
// backupOn / sandboxOn: save_backup / mods_off_save_restore.
inline SandboxStart DecideSandboxStart(bool pendingLeft, bool modsOff, bool backupOn, bool sandboxOn) {
    SandboxStart s;
    s.putBack = pendingLeft;                       // put back even with the key off now: those copies are the player's saves
    s.pending = modsOff && sandboxOn;
    s.snapshot = s.pending || backupOn;
    return s;
}

// A plain backup is not made when the saves are the same as in the newest backup (same names, same bytes); a pending one
// always is (its folder is the one that goes back).
inline bool SnapshotNeeded(bool pending, bool sameAsNewest) { return pending || !sameAsNewest; }

// Backup folder names: "<YYYYMMDD>T<HHMMSS>Z" (UTC), with "_<n>" when two land in one second. They sort by time.
inline std::string BackupFolderName(unsigned y, unsigned mo, unsigned d, unsigned h, unsigned mi, unsigned s, unsigned n) {
    char b[48];
    if (n == 0) std::snprintf(b, sizeof b, "%04u%02u%02uT%02u%02u%02uZ", y % 10000, mo % 100, d % 100, h % 100, mi % 100, s % 100);
    else std::snprintf(b, sizeof b, "%04u%02u%02uT%02u%02u%02uZ_%u", y % 10000, mo % 100, d % 100, h % 100, mi % 100, s % 100, n);
    return b;
}
inline bool IsBackupFolderName(std::string_view n) {
    if (n.size() < 16 || n[8] != 'T' || n[15] != 'Z') return false;
    for (size_t i = 0; i < 15; ++i) if (i != 8 && (n[i] < '0' || n[i] > '9')) return false;
    if (n.size() == 16) return true;
    if (n[16] != '_' || n.size() == 17) return false;
    for (size_t i = 17; i < n.size(); ++i) if (n[i] < '0' || n[i] > '9') return false;
    return true;
}

// The backup folders to remove: all but the newest `keep` (by name), never the pending one. Folders not named like a
// backup are not touched.
inline std::vector<std::string> BackupsToRemove(std::vector<std::string> names, size_t keep, std::string_view pending) {
    std::vector<std::string> ours;
    for (std::string& n : names) if (IsBackupFolderName(n)) ours.push_back(std::move(n));
    std::sort(ours.begin(), ours.end());
    std::vector<std::string> out;
    if (ours.size() <= keep) return out;
    const size_t drop = ours.size() - keep;
    for (size_t i = 0; i < drop; ++i) if (ours[i] != pending) out.push_back(ours[i]);
    return out;
}

}  // namespace hsm::session
