#include "gameplay/save_guard.h"
#include <windows.h>
#include "gameplay/mod_rules.h"
#include "gameplay/travel.h"
#include "log.h"
#include "paths.h"
#include "session/hsm_cmdline.h"
#include "session/hsm_gvas.h"
#include "session/hsm_save_sandbox.h"
#include "ue/script_hook.h"
#include "util/hsm_gzip.h"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <utility>

namespace hsm::game {
using namespace hsm::ue;
namespace {

constexpr const wchar_t* kSave = L"GameProgress.sav";   // GI_Settings.cpp:1219 SaveGameToSlot(Save File, "GameProgress", 0)
constexpr const char* kHookOwner = "saveguard";
// The multiplayer career's files for a slot (session/hsm_mp_career.h CareerFileName): slot 1 is HSMMP_Progression.sav, with
// HSMMP_Progression.prev.sav as the career before its last write; the others carry _slotN.
std::wstring Widen(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // the names are ASCII
std::wstring CareerName(int slot) { return Widen(session::CareerFileName(slot, session::CareerFile::Main)); }
std::wstring CareerPrevName(int slot) { return Widen(session::CareerFileName(slot, session::CareerFile::Prev)); }
// The player's own passports, which a career load leaves as they are: Free Mode's character (the lobby loadout,
// hsm_gvas.h kPassportSaveProperty) and the stock player-2 slot (the default loadout). Load Game reads both from the
// save it loads, and Delete Save resets the second; neither belongs to the career.
constexpr const char* kOwnPassports[] = {"Free Mode Player Character 1", "Free Mode Player Character 2"};

bool ReadHandle(HANDLE h, std::vector<uint8_t>& out) {
    LARGE_INTEGER size{};
    bool ok = GetFileSizeEx(h, &size) && size.QuadPart >= 0 && size.QuadPart < (1LL << 30);
    if (ok) {
        out.resize(size_t(size.QuadPart));
        DWORD got = 0;
        ok = out.empty() || (ReadFile(h, out.data(), DWORD(out.size()), &got, nullptr) && got == out.size());
    }
    return ok;
}

bool ReadAll(const std::wstring& path, std::vector<uint8_t>& out, bool& exists) {
    out.clear();
    exists = false;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    exists = true;
    const bool ok = ReadHandle(h, out);
    CloseHandle(h);
    return ok;
}

// Written beside the target and moved over it, so a crash never leaves half a file.
bool WriteAll(const std::wstring& path, const std::vector<uint8_t>& bytes, const std::wstring& previous = {}, bool replace = true) {
    const std::wstring tmp = path + L".hsmtmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD put = 0;
    bool ok = bytes.empty() || (WriteFile(h, bytes.data(), DWORD(bytes.size()), &put, nullptr) && put == bytes.size());
    ok = FlushFileBuffers(h) && ok;
    CloseHandle(h);
    // Stage the new career before rotating its archive. A short write or failed copy must leave both files intact.
    if (ok && !previous.empty()) {
        // A read lock can let the copy succeed but block the final rename. Check replacement access before rotating.
        HANDLE current = CreateFileW(path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (current == INVALID_HANDLE_VALUE) ok = GetLastError() == ERROR_FILE_NOT_FOUND;
        else {
            CloseHandle(current);
            const std::wstring copy = previous + L".hsmtmp";
            ok = CopyFileW(path.c_str(), copy.c_str(), FALSE) &&
                 MoveFileExW(copy.c_str(), previous.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
            if (!ok) DeleteFileW(copy.c_str());
        }
    }
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), (replace ? MOVEFILE_REPLACE_EXISTING : 0) | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
}

std::wstring BackupName(unsigned long pid, unsigned sequence);

std::wstring BackupName(unsigned long pid) {
    return BackupName(pid, 0);
}

// The process start time prevents a recycled PID from sharing a backup name. The per-session sequence prevents a
// completed-but-not-yet-deleted backup from being mistaken for the next session's original save.
uint64_t ProcessToken() {
    static const uint64_t token = [] {
        FILETIME created{}, exited{}, kernel{}, user{};
        if (GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) {
            ULARGE_INTEGER u;
            u.LowPart = created.dwLowDateTime;
            u.HighPart = created.dwHighDateTime;
            return u.QuadPart;
        }
        return uint64_t(GetTickCount64());
    }();
    return token;
}

std::wstring BackupName(unsigned long pid, unsigned sequence) {
    wchar_t b[96];
    if (sequence == 0)
        std::swprintf(b, 96, L"HSMMP_backup_%lu_%016llX_GameProgress.sav", pid,
                      static_cast<unsigned long long>(ProcessToken()));
    else
        std::swprintf(b, 96, L"HSMMP_backup_%lu_%016llX_%u_GameProgress.sav", pid,
                      static_cast<unsigned long long>(ProcessToken()), sequence);
    return b;
}

std::wstring DoneMarker(const std::wstring& backup) { return backup + L".done"; }
std::wstring ConflictMarker(const std::wstring& backup) { return backup + L".conflict"; }
std::wstring PendingMarker(const std::wstring& backup) { return backup + L".pending"; }

bool WriteMarker(const std::wstring& path, const char* text) {
    const size_t n = std::strlen(text);
    return WriteAll(path, std::vector<uint8_t>(text, text + n));
}

uint64_t FileTimeKey(const FILETIME& ft) {
    return (uint64_t(ft.dwHighDateTime) << 32) | uint64_t(ft.dwLowDateTime);
}

bool ReadIdentity(const std::wstring& path, SaveFileIdentity& out) {
    out.SetSlot({});
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) {
        const DWORD error = GetLastError();
        if (error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND) {
            out.known = true;
            return true;
        }
        return false;
    }
    if (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    out.known = true;
    out.exists = true;
    out.bytes = (uint64_t(d.nFileSizeHigh) << 32) | uint64_t(d.nFileSizeLow);
    out.creation = FileTimeKey(d.ftCreationTime);
    out.write = FileTimeKey(d.ftLastWriteTime);
    return true;
}

bool SameIdentity(const SaveFileIdentity& a, const SaveFileIdentity& b) {
    return a.known && b.known && a.exists == b.exists && (!a.exists || (a.bytes == b.bytes && a.creation == b.creation && a.write == b.write));
}

// A writer can preserve both timestamps and the size. Reserve zero for older metadata-only markers.
uint64_t SlotDigest(const std::vector<uint8_t>& bytes) {
    return uint64_t(util::Crc32(bytes.data(), bytes.size())) + 1;
}

bool ReadSlot(const std::wstring& path, std::vector<uint8_t>& bytes, SaveFileIdentity& out) {
    SaveFileIdentity before, after;
    bool exists = false;
    if (!ReadIdentity(path, before)) return false;
    out.SetSlot(before);   // an engine write may still be locked when the guard tries to read it
    if (!ReadAll(path, bytes, exists) || !ReadIdentity(path, after) || !SameIdentity(before, after) ||
        exists != after.exists || bytes.size() != after.bytes) return false;
    out.digest = exists ? SlotDigest(bytes) : 0;
    return true;
}

bool ReadOriginalSlot(const std::wstring& path, std::vector<uint8_t>& bytes, SaveFileIdentity& out) {
    if (!ReadSlot(path, bytes, out)) return false;
    out.original = {out.exists, out.bytes, out.exists ? out.digest : SlotDigest(bytes)};
    return true;
}

bool SlotAbsent(const std::wstring& path) {
    SaveFileIdentity current;
    return ReadIdentity(path, current) && !current.exists;
}

bool BackupMatches(const SaveFileIdentity& expected, const std::vector<uint8_t>& bytes) {
    const auto& original = expected.original;
    return original.bytes == bytes.size() && original.digest == SlotDigest(bytes);
}

bool WritePendingMarker(const std::wstring& path, const SaveFileIdentity& identity, bool clearing = false) {
    char b[256];
    const auto& original = identity.original;
    std::snprintf(b, sizeof b, "%u %u %llu %llu %llu %llu %u %llu %llu %u\n", identity.known ? 1u : 0u, identity.exists ? 1u : 0u,
                  static_cast<unsigned long long>(identity.bytes), static_cast<unsigned long long>(identity.creation),
                  static_cast<unsigned long long>(identity.write), static_cast<unsigned long long>(identity.digest),
                  original.exists ? 1u : 0u, static_cast<unsigned long long>(original.bytes),
                  static_cast<unsigned long long>(original.digest), clearing ? 1u : 0u);
    return WriteMarker(path, b);
}

struct PendingInfo {
    bool unreadable = false;
    bool present = false;
    bool valid = false;
    bool clearing = false;
    SaveFileIdentity identity;
};

PendingInfo ReadPendingMarker(const std::wstring& path) {
    PendingInfo out;
    std::vector<uint8_t> bytes;
    bool exists = false;
    if (!ReadAll(path, bytes, exists)) { out.unreadable = true; return out; }
    if (!exists) return out;
    out.present = true;
    std::string text(bytes.begin(), bytes.end());
    unsigned known = 0, fileExists = 0, originalExists = 0, clearing = 0;
    unsigned long long size = 0, creation = 0, write = 0, digest = 0, originalSize = 0, originalDigest = 0;
    char extra = 0;
    const int fields = std::sscanf(text.c_str(), "%u %u %llu %llu %llu %llu %u %llu %llu %u %c",
        &known, &fileExists, &size, &creation, &write, &digest, &originalExists, &originalSize, &originalDigest, &clearing, &extra);
    // Five or six fields are old markers. Neither can prove that an empty backup means an absent original.
    if ((fields != 5 && fields != 6 && fields != 10) || known > 1 || fileExists > 1 || originalExists > 1 || clearing > 1 ||
        (!originalExists && originalSize != 0)) return out;
    out.clearing = clearing != 0;
    out.identity.original = {originalExists != 0, originalSize, originalDigest};
    out.identity.digest = digest;
    out.valid = true;
    out.identity.known = known != 0;
    out.identity.exists = fileExists != 0;
    out.identity.bytes = size;
    out.identity.creation = creation;
    out.identity.write = write;
    return out;
}

int64_t FileTimeToUnix(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return int64_t(u.QuadPart / 10000000ULL) - 11644473600LL;
}

// Is the process that made a backup (written at backupMtimeSec) still running? A process that started after the
// backup was written is a different process on a reused pid, not its owner.
bool ProcessAlive(unsigned long pid, int64_t backupMtimeSec, uint64_t processToken = 0) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    DWORD code = 0;
    bool alive = GetExitCodeProcess(p, &code) && code == STILL_ACTIVE;
    FILETIME created{}, exited{}, kernel{}, user{};
    if (alive && GetProcessTimes(p, &created, &exited, &kernel, &user)) {
        if (processToken) {
            ULARGE_INTEGER u;
            u.LowPart = created.dwLowDateTime;
            u.HighPart = created.dwHighDateTime;
            alive = u.QuadPart == processToken;
        } else if (FileTimeToUnix(created) > backupMtimeSec + 1) {
            alive = false;
        }
    }
    CloseHandle(p);
    return alive;
}

bool FileMtime(const std::wstring& path, int64_t& mtime) {
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return false;
    mtime = FileTimeToUnix(d.ftLastWriteTime);
    return true;
}

bool ClearSlot(const std::wstring& target, const std::wstring& marker, SaveFileIdentity& expected, std::vector<uint8_t>& bytes) {
    SaveFileIdentity current;
    HANDLE h = CreateFileW(target.c_str(), GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    FILE_DISPOSITION_INFO remove{TRUE};
    const bool cleared = ReadIdentity(target, current) && SameIdentity(expected, current) && ReadHandle(h, bytes) &&
                         expected.digest == SlotDigest(bytes) && WritePendingMarker(marker, expected, true) &&
                         SetFileInformationByHandle(h, FileDispositionInfo, &remove, sizeof remove);
    CloseHandle(h);
    if (cleared) expected.SetSlot({true, false});
    return cleared;
}

bool KeepAside(const std::wstring& dir, const std::wstring& backup, const char* why);

enum class PutBackResult : uint8_t { Restored, Pending, Conflict };

// A completion marker is written before cleanup. If Windows refuses to delete the backup, a later session must see
// "already restored" rather than treating the old bytes as the next session's original save.
PutBackResult PutBack(const std::wstring& dir, const std::wstring& backup, const char* why, SaveFileIdentity& expected,
                      bool& captured, bool refill = false) {
    const std::wstring target = dir + kSave;
    const auto pending = [&] {
        if (!WritePendingMarker(dir + PendingMarker(backup), expected))
            HSM_LOG("save: recovery wait marker for %ls could not be saved (%s); backup remains protected", backup.c_str(), why);
        return PutBackResult::Pending;
    };
    SaveFileIdentity current;
    if (!ReadIdentity(target, current)) {
        if (!captured) { expected = {}; captured = true; }
        HSM_LOG("save: could not identify %ls (%s); recovery is waiting and backup kept", kSave, why);
        return pending();
    }
    if (!captured) {
        expected = current;
        captured = true;
    } else if (!SameIdentity(expected, current)) {
        HSM_LOG("save: recovery conflict (%s): %ls changed while the restore was waiting; original kept", why, kSave);
        return PutBackResult::Conflict;
    }

    std::vector<uint8_t> was, now;
    bool backupExists = false, saveExists = false;
    // Identify the target before reading the backup. A lock on either copy can delay recovery; a solo save made while
    // the backup is locked must still be detected on the next attempt.
    if (!ReadAll(dir + backup, was, backupExists) || !backupExists) {
        HSM_LOG("save: backup %ls unreadable (%s); recovery is waiting and backup kept", backup.c_str(), why);
        return pending();
    }
    if (expected.original.digest && !BackupMatches(expected, was)) {
        HSM_LOG("save: recovery conflict (%s): backup %ls has changed; the slot stays untouched", why, backup.c_str());
        return PutBackResult::Conflict;
    }
    if (!ReadAll(target, now, saveExists)) {
        HSM_LOG("save: %ls unreadable (%s); recovery is waiting and backup kept", kSave, why);
        return pending();
    }
    if (!ReadIdentity(target, current)) {
        HSM_LOG("save: could not recheck %ls (%s); recovery is waiting and backup kept", kSave, why);
        return pending();
    }
    if (!SameIdentity(expected, current) || (expected.original.digest && expected.exists && !expected.digest) ||
        (expected.digest && expected.digest != SlotDigest(now))) {
        HSM_LOG("save: recovery conflict (%s): %ls differs from the expected save; original kept", why, kSave);
        return PutBackResult::Conflict;
    }

    bool ok = true;
    if (was.empty() && !expected.original.exists) {
        if (saveExists) {
            if (!expected.original.digest || !expected.digest) return pending();
            // A delayed recovery keeps even a verified borrowed file in case another writer raced the check.
            if (refill) ok = ClearSlot(target, dir + PendingMarker(backup), expected, now);
            else if ((ok = KeepAside(dir, kSave, "borrowed slot after interrupted refill"))) expected.SetSlot({true, false});
        }
        HSM_LOG("save: %s: no save before the session; %s", why, ok ? "the slot is empty" : "could not empty the slot");
    } else if (!saveExists || now != was) {
        ok = WriteAll(target, was, {}, saveExists);
        if (ok) {
            if (!ReadIdentity(target, expected)) return pending();
            expected.digest = SlotDigest(was);
        }
        HSM_LOG("save: %s: the game had changed GameProgress (%zu -> %zu bytes); %s", why, was.size(), now.size(),
                ok ? "the backup is put back" : "putting the backup back FAILED, backup kept");
    } else {
        HSM_LOG("save: %s: GameProgress unchanged", why);
    }
    if (!ok) return pending();
    if (refill) return WritePendingMarker(dir + PendingMarker(backup), expected) ? PutBackResult::Restored : PutBackResult::Pending;
    if (!WriteMarker(dir + DoneMarker(backup), "HSMMP save recovery complete\n")) {
        HSM_LOG("save: %s: recovery was written but its completion marker could not be saved; backup kept", why);
        return pending();
    }
    return PutBackResult::Restored;
}

bool DeleteIfPresent(const std::wstring& path) {
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return GetLastError() == ERROR_FILE_NOT_FOUND;
    return DeleteFileW(path.c_str()) != 0 || GetLastError() == ERROR_FILE_NOT_FOUND;
}

// Cleanup is separate from restoration. The .done marker is durable, so failure here can never make this backup
// eligible to replace a later save.
bool CleanupCompleted(const std::wstring& dir, const std::wstring& backup) {
    const std::wstring path = dir + backup;
    const std::wstring marker = dir + DoneMarker(backup);
    if (!DeleteIfPresent(path)) return false;
    return DeleteIfPresent(marker) && DeleteIfPresent(dir + PendingMarker(backup)) && DeleteIfPresent(path + L".borrow");
}

// Renames a backup nothing should restore to HSMMP_stale_<utc>_<n>_GameProgress.sav (the backup glob does not match it).
bool KeepAside(const std::wstring& dir, const std::wstring& backup, const char* why) {
    SYSTEMTIME t;
    GetSystemTime(&t);
    for (int i = 0; i < 100; ++i) {
        wchar_t b[96];
        std::swprintf(b, 96, L"HSMMP_stale_%04u%02u%02uT%02u%02u%02uZ_%d_GameProgress.sav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, i);
        if (MoveFileExW((dir + backup).c_str(), (dir + b).c_str(), 0)) {
            if (backup != kSave) DeleteIfPresent(dir + PendingMarker(backup));
            HSM_LOG("save: %ls kept aside as %ls (%s)", backup.c_str(), b, why);
            return true;
        }
        const DWORD error = GetLastError();
        if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) break;
    }
    HSM_LOG("save: %ls could not be moved aside (%s); left as is", backup.c_str(), why);
    return false;
}

// While the slot holds a career, only that write may be replaced. Keep the expected identity even if the refill fails.
bool RefillSlot(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected) {
    bool captured = true;
    const auto result = PutBack(dir, backup, "career refill", expected, captured, true);
    if (result == PutBackResult::Conflict) WritePendingMarker(dir + PendingMarker(backup), expected);
    return result == PutBackResult::Restored;
}

// Clear only the file verified on this handle. Keep the marker through the operation so a denied clear cannot
// fall back to file age on restart. A crash after clearance may leave the target absent until the engine writes.
bool BeginBorrow(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected) {
    std::vector<uint8_t> bytes;
    bool exists = false;
    if (!ReadAll(dir + backup, bytes, exists) || !exists || !BackupMatches(expected, bytes)) return false;
    const std::wstring target = dir + kSave, marker = dir + PendingMarker(backup);
    SaveFileIdentity current;
    if (!expected.exists)
        return ReadIdentity(target, current) && SameIdentity(expected, current) && WritePendingMarker(marker, expected);
    return ClearSlot(target, marker, expected, bytes);
}

// Publish only after a durable marker identifies the staged career. Until the rename succeeds
// an absent slot is also expected, just as it is during clearance. Never replace a new solo save.
bool PublishCareer(const std::wstring& dir, const std::wstring& backup, const std::vector<uint8_t>& bytes,
                   SaveFileIdentity& expected) {
    const std::wstring target = dir + kSave, staged = dir + backup + L".borrow";
    if (!WriteAll(staged, bytes)) return false;
    SaveFileIdentity next = expected;
    const bool ready = ReadIdentity(staged, next) && next.exists && next.bytes == bytes.size();
    next.digest = SlotDigest(bytes);
    if (!ready || !WritePendingMarker(dir + PendingMarker(backup), next, true) ||
        !MoveFileExW(staged.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(staged.c_str());
        return false;
    }
    expected = next;
    return true;
}

// A career file that is no save: renamed HSMMP_Progression_bad_<utc>_<n>.sav (slot 1; _slotN_bad_ for the others), never
// overwritten. False when it could not be.
bool SetAsideCareer(const std::wstring& dir, int slot, std::wstring& to) {
    SYSTEMTIME t;
    GetSystemTime(&t);
    for (int i = 0; i < 100; ++i) {
        wchar_t b[96];
        std::swprintf(b, 96, L"%04u%02u%02uT%02u%02u%02uZ_%d.sav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, i);
        const std::wstring name = Widen(session::CareerAsidePrefix(slot)) + b;
        if (MoveFileExW((dir + CareerName(slot)).c_str(), (dir + name).c_str(), 0)) { to = name; return true; }
        if (GetLastError() != ERROR_ALREADY_EXISTS && GetLastError() != ERROR_FILE_EXISTS) break;
    }
    return false;
}

// The player's own passports from one object to another (the game instance and a blank SG_GameProgress_C have them all,
// same names and types). How many were copied.
size_t CopyPassports(UObject* from, UObject* to) {
    size_t n = 0;
    for (const char* name : kOwnPassports) {
        FProperty* s = FindProperty(ClassOf(from), name);
        FProperty* d = FindProperty(ClassOf(to), name);
        if (!s || !d || PropertySize(s) != PropertySize(d) || PropertyType(s) != PropertyType(d)) continue;
        CopyPropertyValue(d, reinterpret_cast<uint8_t*>(to) + PropertyOffset(d), reinterpret_cast<const uint8_t*>(from) + PropertyOffset(s));
        ++n;
    }
    return n;
}

std::atomic<bool> g_sweepRestored{false};   // the startup sweep put a save back: the game instance needs one Load Game

struct LeftFile {
    std::wstring name;
    unsigned long pid;
    uint64_t processToken;
    uint64_t bytes;
    int64_t mtime;
};

bool MarkConflict(const std::wstring& dir, const std::wstring& backup, const char* why) {
    const std::wstring marker = dir + ConflictMarker(backup);
    if (!WriteMarker(marker, "HSMMP save recovery conflict; original kept\n")) {
        HSM_LOG("save: %ls changed during recovery (%s), but its conflict marker could not be saved; backup kept", kSave, why);
        return false;
    }
    // A rename is a useful visible copy, but the marker is the safety boundary: even if the backup is locked and cannot
    // move, a later startup will never restore it over a newer save.
    if (KeepAside(dir, backup, "GameProgress changed during recovery")) DeleteIfPresent(marker);
    HSM_LOG("save: recovery conflict (%s): GameProgress was not overwritten; the original remains recoverable", why);
    return true;
}

// Backups left by sessions whose process is gone (a crash, a kill): restore, keep aside or ignore each (hsm_save_guard.h
// DecideLeftBackup). True when one was put back. Win32 only, so it also runs before the engine is up.
bool SweepLeftBackups(const std::wstring& dir, const char* who) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"HSMMP_backup_*_GameProgress.sav").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<LeftFile> found;
    do {
        unsigned long pid = 0;
        unsigned long long token = 0;
        const int fields = std::swscanf(fd.cFileName, L"HSMMP_backup_%lu_%llX_", &pid, &token);
        if (fields < 1 || !pid) continue;
        found.push_back({fd.cFileName, pid, fields == 2 ? uint64_t(token) : 0,
                         (uint64_t(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow, FileTimeToUnix(fd.ftLastWriteTime)});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    bool restored = false;
    for (const LeftFile& f : found) {
        // Another process may still be updating its markers. Never move its backup out from under it.
        const bool alive = ProcessAlive(f.pid, f.mtime, f.processToken);
        if (alive) continue;
        const bool completed = GetFileAttributesW((dir + DoneMarker(f.name)).c_str()) != INVALID_FILE_ATTRIBUTES;
        if (!completed && GetLastError() != ERROR_FILE_NOT_FOUND) continue;
        const bool conflict = GetFileAttributesW((dir + ConflictMarker(f.name)).c_str()) != INVALID_FILE_ATTRIBUTES;
        if (!conflict && GetLastError() != ERROR_FILE_NOT_FOUND) continue;
        if (conflict) {
            if (KeepAside(dir, f.name, "a prior recovery conflict")) DeleteIfPresent(dir + ConflictMarker(f.name));
            continue;
        }
        PendingInfo pending = ReadPendingMarker(dir + PendingMarker(f.name));
        if (pending.unreadable) {
            HSM_LOG("save: recovery marker for %ls cannot be read, leaving both files alone", f.name.c_str());
            continue;
        }
        bool pendingMatches = false;
        if (pending.present && !completed) {
            SaveFileIdentity current;
            if (pending.valid) {
                if (!ReadIdentity(dir + kSave, current)) continue;   // retry an unreadable slot on the next sweep
                if (pending.clearing && pending.identity.original.digest && !current.exists)
                    pending.identity.SetSlot(current);
                // Windows can carry the old slot's creation time across a rename. The staged
                // career still has to match the write time, size and digest checked by PutBack.
                if (pending.clearing && pending.identity.digest && pending.identity.digest != pending.identity.original.digest)
                    pending.identity.creation = current.creation;
                pendingMatches = SameIdentity(pending.identity, current);
            }
            if (!pendingMatches) {
                MarkConflict(dir, f.name, "the saved recovery target changed before restart");
                continue;
            }
        }
        int64_t smtime = 0;
        const bool saveExists = FileMtime(dir + kSave, smtime);
        session::LeftBackup decision = session::DecideLeftBackup(true, false, false, f.bytes, f.mtime, saveExists, smtime, completed);
        // An exact pending identity is stronger than the coarse 60-second fallback: if the target did not change, it is
        // safe to resume recovery even when a delayed restart crossed that age boundary.
        if (pendingMatches) decision = f.bytes == 0 && !pending.identity.original.digest ? session::LeftBackup::KeepAside : session::LeftBackup::Restore;
        switch (decision) {
        case session::LeftBackup::Ignore: break;
        case session::LeftBackup::Cleanup:
            CleanupCompleted(dir, f.name);
            break;
        case session::LeftBackup::Restore: {
            SaveFileIdentity expected = pending.identity;
            bool captured = pendingMatches;
            const PutBackResult result = PutBack(dir, f.name, who, expected, captured);
            if (result == PutBackResult::Restored) {
                restored = true;
                CleanupCompleted(dir, f.name);
            } else if (result == PutBackResult::Conflict) {
                MarkConflict(dir, f.name, who);
            }
            break;
        }
        case session::LeftBackup::KeepAside:
            KeepAside(dir, f.name, f.bytes == 0 ? "empty backup: there was no save" : "the save is newer than the backup");
            break;
        }
    }
    return restored;
}

constexpr size_t kPathMax = MAX_PATH * 2;
bool Join(wchar_t* out, const wchar_t* a, const wchar_t* b, const wchar_t* c = L"") {
    if (std::wcslen(a) + std::wcslen(b) + std::wcslen(c) + 1 > kPathMax) return false;
    std::wcscpy(out, a);
    std::wcscat(out, b);
    std::wcscat(out, c);
    return true;
}

bool IsFile(const WIN32_FIND_DATAW& fd) { return !(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY); }

// Use only stack buffers and Win32 here. DllMain also calls this during process exit.
template<class Visit>
bool VisitSaves(const wchar_t* dir, Visit visit) {
    wchar_t pattern[kPathMax];
    if (!Join(pattern, dir, L"*.sav")) return false;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pattern, &fd);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    bool ok = true;
    do {
        if (IsFile(fd) && !visit(fd.cFileName)) { ok = false; break; }
    } while (FindNextFileW(h, &fd));
    ok = ok && GetLastError() == ERROR_NO_MORE_FILES;
    FindClose(h);
    return ok;
}

// Freeze the targets before the first replacement. A retry after a partial restore must leave both
// already replaced slots and saves made during the next ordinary game alone.
struct SandboxTarget {
    wchar_t name[MAX_PATH];
    uint32_t backed;
    uint64_t file, created, written, size, digest;
};

bool ReadSandboxHandle(HANDLE h, SandboxTarget& entry) {
    BY_HANDLE_FILE_INFORMATION info{};
    bool ok = GetFileInformationByHandle(h, &info) && !(info.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    uint8_t block[16384];
    uint32_t crc = 0;
    DWORD got = 0;
    while (ok) {
        ok = ReadFile(h, block, sizeof block, &got, nullptr) != 0;
        if (!ok || !got) break;
        crc = util::Crc32(block, got, crc);
    }
    entry.digest = uint64_t(crc) + 1;
    if (!ok) return false;
    entry.file = (uint64_t(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
    entry.created = FileTimeKey(info.ftCreationTime);
    entry.written = FileTimeKey(info.ftLastWriteTime);
    entry.size = (uint64_t(info.nFileSizeHigh) << 32) | info.nFileSizeLow;
    return true;
}

bool SandboxIdentity(const wchar_t* path, SandboxTarget& entry) {
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;
    const bool ok = ReadSandboxHandle(h, entry);
    CloseHandle(h);
    return ok;
}

bool SameSandboxTarget(const SandboxTarget& a, const SandboxTarget& b) {
    return a.file == b.file && a.created == b.created && a.written == b.written &&
           a.size == b.size && a.digest == b.digest;
}

bool RetireSandboxTarget(HANDLE h, const wchar_t* dest) {
    alignas(FILE_RENAME_INFO) unsigned char bytes[sizeof(FILE_RENAME_INFO) + kPathMax * sizeof(wchar_t)]{};
    auto* rename = reinterpret_cast<FILE_RENAME_INFO*>(bytes);
    rename->FileNameLength = DWORD(std::wcslen(dest) * sizeof(wchar_t));
    std::memcpy(bytes + offsetof(FILE_RENAME_INFO, FileName), dest, rename->FileNameLength);
    return SetFileInformationByHandle(h, FileRenameInfo, rename, sizeof bytes) != 0;
}

std::string ReadSmall(const std::wstring& path) {
    std::vector<uint8_t> b;
    bool exists = false;
    if (!ReadAll(path, b, exists) || b.size() > 256) return {};
    std::string s(b.begin(), b.end());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
    return s;
}

bool ReadRecoveryNote(const std::wstring& marker, const std::wstring& recovering, const std::wstring& blocked,
                      const std::wstring& inSaves, bool& retry, std::string& left) {
    // A new install can lack the whole directory. Other lookup failures are not proof of absence.
    bool unknown = false;
    const auto present = [&](const std::wstring& path) {
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return true;
        const DWORD error = GetLastError();
        if (error != ERROR_FILE_NOT_FOUND && error != ERROR_PATH_NOT_FOUND) unknown = true;
        return false;
    };
    retry = present(recovering);
    const bool pending = present(marker);
    const bool clean = !pending && !retry && !unknown;
    if (present(blocked) || present(inSaves)) return false;
    if (clean) { left.clear(); return !unknown; }
    if (!unknown && pending != retry) {
        left = ReadSmall(retry ? recovering : marker);
        if (session::IsBackupFolderName(left)) return true;
    }
    // The game can write new progress after this failure. Never take a fresh baseline on a later launch.
    const auto block = [](const std::wstring& path) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        CloseHandle(file);
        return true;
    };
    if (!unknown && !retry && (MoveFileExW(marker.c_str(), recovering.c_str(), MOVEFILE_WRITE_THROUGH) ||
                               block(recovering))) return false;
    // SaveGames can remain writable even when neither the backup directory nor its parent is.
    if (!block(blocked)) block(inSaves);
    return false;
}

bool PlanSandboxRestore(const wchar_t* saves, const wchar_t* folder, const wchar_t* plan) {
    wchar_t tmp[kPathMax];
    if (!Join(tmp, plan, L".tmp")) return false;
    // Never truncate an interrupted scan and take newer user data as its baseline.
    // An incomplete directory listing requires manual recovery from the intact folder.
    HANDLE h = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    if (GetFileAttributesW(saves) == INVALID_FILE_ATTRIBUTES) { CloseHandle(h); return false; }
    const auto record = [&](const wchar_t* name, bool backed) {
        if (!session::SandboxedName(name)) return true;
        wchar_t path[kPathMax];
        if (!backed) {
            if (!Join(path, folder, name)) return false;
            if (GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES) return true;
            if (GetLastError() != ERROR_FILE_NOT_FOUND) return false;
        }
        SandboxTarget entry{};
        if (!Join(path, saves, name)) return false;
        std::wcscpy(entry.name, name);   // WIN32_FIND_DATAW::cFileName is MAX_PATH
        // An unreadable target has no trustworthy baseline. Keep both copies.
        entry.backed = SandboxIdentity(path, entry) ? uint32_t(backed) : 2u;
        DWORD written = 0;
        return WriteFile(h, &entry, sizeof entry, &written, nullptr) && written == sizeof entry;
    };
    bool ok = VisitSaves(folder, [&](const wchar_t* n) { return record(n, true); }) &&
              VisitSaves(saves, [&](const wchar_t* n) { return record(n, false); }) && FlushFileBuffers(h);
    ok = CloseHandle(h) && ok;
    return ok && MoveFileExW(tmp, plan, MOVEFILE_WRITE_THROUGH);
}

#ifdef HSM_SAVE_GUARD_RESTORE_TEST
void (*g_afterSandboxStage)(const wchar_t*) = nullptr;
#endif

bool RestoreSandboxEntry(const wchar_t* saves, const wchar_t* folder, const SandboxTarget& entry, int& put, int& made) {
    wchar_t target[kPathMax], parked[kPathMax], source[kPathMax], tmp[kPathMax];
    if (!Join(target, saves, entry.name) || !Join(parked, folder, entry.name, entry.backed ? L".retired" : L".new")) return false;
    if (entry.backed) {
        if (!Join(source, folder, entry.name) || !Join(tmp, target, L".hsmtmp") || !CopyFileW(source, tmp, FALSE)) return false;
#ifdef HSM_SAVE_GUARD_RESTORE_TEST
        if (g_afterSandboxStage) g_afterSandboxStage(target);
#endif
    }
    const auto finish = [&](bool ok) {
        if (entry.backed) DeleteFileW(tmp);
        return ok;
    };
    HANDLE slot = CreateFileW(target, GENERIC_READ | DELETE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (slot == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_NOT_FOUND) return finish(false);
        if (!entry.backed) return true;
        if (entry.digest) {
            // A crash after the guarded rename leaves the verified previous file here.
            SandboxTarget prior{};
            if (!SandboxIdentity(parked, prior)) return finish(false);
            if (!SameSandboxTarget(entry, prior)) return finish(true);
        }
    } else {
        SandboxTarget current{};
        const bool read = ReadSandboxHandle(slot, current);
        const bool same = read && SameSandboxTarget(entry, current);
        const bool moved = same && RetireSandboxTarget(slot, parked);
        CloseHandle(slot);
        if (!moved) return finish(read && !same);
        if (!entry.backed) { ++made; return true; }
    }
    if (!MoveFileExW(tmp, target, MOVEFILE_WRITE_THROUGH)) {
        if (entry.digest) MoveFileExW(parked, target, MOVEFILE_WRITE_THROUGH);   // rollback never replaces a new save
        return finish(false);
    }
    if (entry.digest) DeleteFileW(parked);
    ++put;
    return true;
}

// Consume the first attempt before inspecting any slots. Even if the plan cannot be
// created, a later launch must never take a newer solo save as the original target.
bool PutBackFolder(const wchar_t* saves, const wchar_t* folder, const wchar_t* pending, const wchar_t* recovering,
                   int& put, int& made, bool& manual) {
    put = made = 0;
    manual = true;
    wchar_t plan[kPathMax];
    if (!Join(plan, folder, L"restore-v1.dat")) return false;
    if (pending && !MoveFileExW(pending, recovering, MOVEFILE_WRITE_THROUGH)) {
        // If the marker itself is locked, also block a fresh scan in the backup folder.
        wchar_t tmp[kPathMax];
        if (Join(tmp, plan, L".tmp")) {
            HANDLE file = CreateFileW(tmp, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        }
        return false;
    }
    if (GetFileAttributesW(plan) == INVALID_FILE_ATTRIBUTES &&
        (GetLastError() != ERROR_FILE_NOT_FOUND || !pending || !PlanSandboxRestore(saves, folder, plan))) return false;
    HANDLE h = CreateFileW(plan, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    manual = false;
    bool ok = true;
    for (;;) {
        SandboxTarget entry{};
        DWORD got = 0;
        if (!ReadFile(h, &entry, sizeof entry, &got, nullptr)) { ok = false; break; }
        if (!got) break;
        if (got != sizeof entry || entry.name[MAX_PATH - 1] || !session::SandboxedName(entry.name) || entry.backed > 1) {
            manual = true;   // includes a slot that was unreadable during the first scan
            ok = false;
            continue;
        }
        if (!RestoreSandboxEntry(saves, folder, entry, put, made)) ok = false;
    }
    CloseHandle(h);
    return ok;
}

}  // namespace

#ifdef HSM_SAVE_GUARD_RESTORE_TEST
// The isolated Windows regression links only this file-operation surface; production builds compile the normal DLL path below.
SaveRestoreTestResult TestRestoreFiles(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected,
                                       bool& captured) {
    const PutBackResult result = PutBack(dir, backup, "restore regression test", expected, captured);
    if (result == PutBackResult::Conflict) MarkConflict(dir, backup, "restore regression test");
    switch (result) {
    case PutBackResult::Restored: return SaveRestoreTestResult::Restored;
    case PutBackResult::Conflict: return SaveRestoreTestResult::Conflict;
    case PutBackResult::Pending: return SaveRestoreTestResult::Pending;
    }
    return SaveRestoreTestResult::Pending;
}
bool TestTrackSlot(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected) {
    std::vector<uint8_t> bytes;
    return (expected.original.digest ? ReadSlot(dir + kSave, bytes, expected) : ReadOriginalSlot(dir + kSave, bytes, expected)) &&
           WritePendingMarker(dir + PendingMarker(backup), expected);
}
bool TestBeginBorrow(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected) {
    return BeginBorrow(dir, backup, expected);
}
bool TestRefillSlot(const std::wstring& dir, const std::wstring& backup, SaveFileIdentity& expected) {
    return RefillSlot(dir, backup, expected);
}
bool TestWriteCareerFiles(const std::wstring& dir, int slot, const std::vector<uint8_t>& bytes) {
    return WriteAll(dir + CareerName(slot), bytes, dir + CareerPrevName(slot));
}
bool TestCleanupRestoreFiles(const std::wstring& dir, const std::wstring& backup) { return CleanupCompleted(dir, backup); }
bool TestPublishCareer(const std::wstring& dir, const std::wstring& backup, const std::vector<uint8_t>& bytes,
                       SaveFileIdentity& expected) {
    return PublishCareer(dir, backup, bytes, expected);
}
bool TestRecoveryNote(const std::wstring& marker, const std::wstring& blocked, const std::wstring& inSaves,
                      bool& retry, std::string& left) {
    return ReadRecoveryNote(marker, marker + L".recovering", blocked, inSaves, retry, left);
}
bool TestPutBackFolder(const std::wstring& saves, const std::wstring& folder, void (*afterStage)(const wchar_t*), bool* manual) {
    const std::wstring pending = folder + L"pending.txt", recovering = folder + L"recovering.txt";
    const bool first = GetFileAttributesW(recovering.c_str()) == INVALID_FILE_ATTRIBUTES;
    if (first && !WriteMarker(pending, "test")) return false;
    int put, made;
    bool needsHelp = false;
    g_afterSandboxStage = afterStage;
    const bool ok = PutBackFolder(saves.c_str(), folder.c_str(), first ? pending.c_str() : nullptr, recovering.c_str(), put, made, needsHelp);
    g_afterSandboxStage = nullptr;
    if (manual) *manual = needsHelp;
    return ok;
}
bool TestSweepRestoreFiles(const std::wstring& dir) { return SweepLeftBackups(dir, "restore regression test"); }
#else

void SweepAtStartup() {
    wchar_t base[MAX_PATH];
    const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    const std::wstring dir = std::wstring(base) + L"\\HalfSwordUE5\\Saved\\SaveGames\\";
    if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    if (SweepLeftBackups(dir, "left by a session that did not end (startup)")) g_sweepRestored = true;
}

void SaveGuard::Hook() {
    if (hooked_ || !ScriptHookActive()) return;
    // fightOnly: blocked in a session's fight levels only. In the Progression hub the game makes a new character
    // (Reset Player Character) and dresses it (Override Player Character Equipment) for the next fight; blocking them
    // there left the character screen stuck (test 2026-10-25). The in-memory character is the session's; the backup
    // still goes back over GameProgress when the session is over, and Save Game stays blocked everywhere.
    auto block = [this](const char* what, bool fightOnly = false) {
        return [this, what, fightOnly](ScriptCall&) {
            if (own_ || !policy_.Blocking() || (fightOnly && !matchLevel_)) return false;
            if (passOne_ && std::strcmp(passOne_, what) == 0) { passOne_ = nullptr; return false; }   // that call only, not a nested one
            if (++blocked_ % 50 == 1) HSM_LOG("save: blocked the game's \"%s\" during a session (%u so far)", what, blocked_);
            return true;
        };
    };
    // Literal names, one call each: tools/check_reflection.py verifies HookScript names against the game.
    int n = HookScript(kHookOwner, "GI_Settings_C", "Save Game", block("Save Game"));
    n += HookScript(kHookOwner, "GI_Settings_C", "Reset Player Character", block("Reset Player Character", true));
    n += HookScript(kHookOwner, "GI_Settings_C", "Override Player Character Equipment", block("Override Player Character Equipment", true));
    // The Tavern's DELETE SAVE (UI_DeleteSave_Confirm) in a session: the multiplayer career goes, never the player's own save;
    // the game's call is never let through (it deletes the slot GameProgress). Logged every time: it is the player's act.
    n += HookScript(kHookOwner, "GI_Settings_C", "Delete Save", [this](ScriptCall&) {
        if (own_ || !policy_.Blocking()) return false;
        const session::CareerStep step = career_.DeleteAsked();
        if (step != session::CareerStep::Delete) {
            HSM_LOG("save: the game's Delete Save during a session is blocked: your own save is not deleted, and no multiplayer career is held to delete");
            return true;
        }
        career_.Done(step, DeleteCareer());
        return true;
    });
    // The game reloads the game instance from GameProgress on its level loads (it saved it just before, so the pair
    // kept the session's settings). With the save blocked, the load brought back the pre-session ones: test 2026-10-25,
    // every lobby fight came up in Progression (Free Mode Activated false), so Duel ran as Progression co-op, with the
    // players' own save loadouts and no spawners for the mode. While the guard is on, the game instance in memory is
    // the truth; Restore's own Load Game runs after the guard is off.
    n += HookScript(kHookOwner, "GI_Settings_C", "Load Game", block("Load Game"));
    hooked_ = n > 0;
    if (hooked_ || !hookFailLogged_) HSM_LOG("save: %d game save function(s) hooked", n);
    hookFailLogged_ = !hooked_;
}

void SaveGuard::Tick(Adapter& adapter, bool joined, bool matchLevel, bool holdLevel) {
    if (!leftChecked_) RestoreLeft(adapter);
    matchLevel_ = matchLevel; holdLevel_ = holdLevel;
    switch (policy_.Update(joined, holdLevel)) {
    case session::SaveAction::Backup: Backup(adapter); break;
    case session::SaveAction::Restore: Restore(adapter); break;
    case session::SaveAction::None: break;
    }
    // Item 9b: the stock lose screens (UI_GiveUp_C, UI_Lose_C, UI_NextFIght_C) are suppressed only while joined, and the
    // guard is on from the same tick, so their "return to tavern" never reaches Override Player Character Equipment
    // unblocked. Backup hooks once; if that found nothing, keep trying while the guard is on.
    if (policy_.Blocking() && !hooked_ && ++hookRetryTicks_ % 60 == 0) Hook();   // about once a second
    // A failed put-back keeps the guard on and the backup in place; retry only while no session/fight level can write it.
    if (policy_.RestorePending() && !joined && !holdLevel && !backup_.empty() && ++putBackTicks_ % 300 == 0)
        RetryPutBack(adapter);   // about every 5 s
    if (!cleanup_.empty() && ++cleanupTicks_ % 300 == 0) RetryCleanup(adapter);   // completed backups are safe to delete
}

void SaveGuard::RetryPutBack(Adapter& adapter) {
    const std::wstring dir = adapter.SaveGamesDir();
    if (dir.empty()) return;
    const PutBackResult result = PutBack(dir, backup_, "put-back retry", restoreTarget_, restoreTargetCaptured_);
    if (result == PutBackResult::Restored) {
        HSM_LOG("save: the backup is back after %u retr%s", putBackTries_ + 1, putBackTries_ ? "ies" : "y");
        if (!CleanupCompleted(dir, backup_)) cleanup_.push_back(backup_);
        backup_.clear();
        restoreTarget_ = {};
        restoreTargetCaptured_ = false;
        putBackTries_ = 0;
        FinishRestore(adapter, "recovered after retry");
    } else if (result == PutBackResult::Conflict) {
        if (MarkConflict(dir, backup_, "put-back retry")) {
            backup_.clear();
            restoreTarget_ = {};
            restoreTargetCaptured_ = false;
            putBackTries_ = 0;
            FinishRestore(adapter, "the newer save was kept");
        }
    } else if (++putBackTries_ >= 12) {
        // The timeout may release an unchanged solo slot. A borrowed slot still needs its backup and recovery marker.
        const auto& original = restoreTarget_.original;
        if (!restoreTarget_.known || restoreTarget_.exists != original.exists ||
            (original.exists && (restoreTarget_.bytes != original.bytes || restoreTarget_.digest != original.digest))) return;
        if (KeepAside(dir, backup_, "put-back failed 12 times")) {
            backup_.clear();
            restoreTarget_ = {};
            restoreTargetCaptured_ = false;
            putBackTries_ = 0;
            FinishRestore(adapter, "put-back gave up safely");
        }
    }
}

void SaveGuard::RetryCleanup(Adapter& adapter) {
    const std::wstring dir = adapter.SaveGamesDir();
    if (dir.empty()) return;
    for (size_t i = 0; i < cleanup_.size();) {
        if (CleanupCompleted(dir, cleanup_[i])) cleanup_.erase(cleanup_.begin() + static_cast<ptrdiff_t>(i));
        else ++i;
    }
}

void SaveGuard::Backup(Adapter& adapter) {
    Hook();
    blocked_ = 0;
    settings_ = CaptureGameSettings();
    const std::wstring dir = adapter.SaveGamesDir();
    // An active backup belongs to this session. Completed backups are tracked separately and carry a .done marker, so a
    // cleanup failure can never make obsolete bytes the source for a later session.
    if (!backup_.empty()) {
        putBackTries_ = 0;
        HSM_LOG("save: the active backup (%ls) stays the one to restore; the game's own saves are off until the session is over", backup_.c_str());
        return;
    }
    if (dir.empty()) { HSM_LOG("save: no save folder; the game's own saves are still blocked for this session"); return; }
    std::vector<uint8_t> bytes;
    SaveFileIdentity original;
    if (!ReadOriginalSlot(dir + kSave, bytes, original)) { HSM_LOG("save: could not read %ls; blocked for this session, no backup", kSave); return; }
    std::wstring name;
    for (unsigned tries = 0; tries < 100 && name.empty(); ++tries) {
        const std::wstring candidate = BackupName(GetCurrentProcessId(), ++backupSequence_);
        if (GetFileAttributesW((dir + candidate).c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW((dir + DoneMarker(candidate)).c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW((dir + PendingMarker(candidate)).c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW((dir + ConflictMarker(candidate)).c_str()) == INVALID_FILE_ATTRIBUTES)
            name = candidate;
    }
    if (name.empty() || !WritePendingMarker(dir + PendingMarker(name), original) || !WriteAll(dir + name, bytes)) {
        if (!name.empty()) DeleteIfPresent(dir + PendingMarker(name));
        HSM_LOG("save: could not write the backup; blocked for this session");
        return;
    }
    backup_ = name;
    restoreTarget_ = original;
    restoreTargetCaptured_ = false;
    putBackTicks_ = 0;
    HSM_LOG("save: GameProgress backed up (%zu bytes%s); the game's own saves are off until the session is over",
            bytes.size(), original.exists ? "" : ", no save yet");
}

void SaveGuard::Reload(Adapter& adapter) {
    UObject* gi = adapter.GameInstance();
    if (!gi) return;
    Call load(gi, "Load Game");   // GI_Settings.cpp:653: every saved field back into the game instance
    if (!load.valid() || !load.invoke()) HSM_LOG("save: Load Game could not be called");
}

void SaveGuard::FinishRestore(Adapter& adapter, const char* outcome) {
    policy_.CompleteRestore(true);
    Reload(adapter);
    const size_t n = ApplyGameSettings(settings_);
    settings_.clear();
    HSM_LOG("save: guard off (%s); %u game save call(s) were blocked, game instance reloaded, %zu setting(s) as before the session",
            outcome, blocked_, n);
}

void SaveGuard::Restore(Adapter& adapter) {
    // The career first, while the game instance still holds it and the backup the player's own save.
    if (career_.SessionOver() == session::CareerStep::Save) career_.Done(session::CareerStep::Save, SaveCareer(adapter, "session over"));
    const std::wstring dir = adapter.SaveGamesDir();
    if (!backup_.empty()) {
        restoreTargetCaptured_ = true;   // use the tracked identity even if the folder is missing until a retry
        if (dir.empty()) {
            HSM_LOG("save: putting the backup back is waiting for the save folder; the guard stays on");
            return;
        }
        const PutBackResult result = PutBack(dir, backup_, "session over", restoreTarget_, restoreTargetCaptured_);
        if (result == PutBackResult::Restored) {
            if (!CleanupCompleted(dir, backup_)) cleanup_.push_back(backup_);
            backup_.clear();
            restoreTarget_ = {};
            restoreTargetCaptured_ = false;
            putBackTries_ = 0;
            FinishRestore(adapter, "session over");
        } else if (result == PutBackResult::Conflict) {
            if (MarkConflict(dir, backup_, "session over")) {
                backup_.clear();
                restoreTarget_ = {};
                restoreTargetCaptured_ = false;
                putBackTries_ = 0;
                FinishRestore(adapter, "the newer save was kept");
            } else {
                putBackTries_ = 0;
                HSM_LOG("save: recovery conflict could not be recorded; the guard stays on and backup is kept");
            }
        } else {
            putBackTries_ = 0;
            HSM_LOG("save: putting the backup back failed; the guard stays on, backup is kept and retried");
        }
        return;
    }
    FinishRestore(adapter, "no player save backup was made");
}

void SaveGuard::RestoreLeft(Adapter& adapter) {
    const std::wstring dir = adapter.SaveGamesDir();
    if (dir.empty()) return;   // the engine is not up yet: next tick
    leftChecked_ = true;
    const bool restored = SweepLeftBackups(dir, "left by a session that did not end");
    // The startup sweep (before the engine was up) may have put a save back after the game instance read the old one.
    if (restored || g_sweepRestored.exchange(false)) Reload(adapter);
}

// ------------------------------------------------------------------ the multiplayer career (session/hsm_mp_career.h)

bool SaveGuard::BackupOnDisk(const std::wstring& dir) const {
    return !backup_.empty() && !dir.empty() && GetFileAttributesW((dir + backup_).c_str()) != INVALID_FILE_ATTRIBUTES;
}

void SaveGuard::CareerTravel(Adapter& adapter, bool progression, bool host, int slot) {
    career_.ChooseSlot(slot);   // takes only while no career is held: a held one is written back to the slot it was read from
    if (!policy_.Blocking()) Tick(adapter, true, matchLevel_, holdLevel_);   // a travel heard in the tick the session began: the backup first
    // Rejoining can turn blocking back on during a pending restore. Leave its target alone until recovery checks it.
    const bool guarded = policy_.Blocking() && !restoreTargetCaptured_ && BackupOnDisk(adapter.SaveGamesDir());
    const session::CareerStep step = career_.Travel(progression, guarded);
    if (step == session::CareerStep::Load) career_.Done(step, LoadCareer(adapter, host));
    else if (step == session::CareerStep::Save) career_.Done(step, SaveCareer(adapter, "Progression left"));
    else if (progression && !career_.Loaded() && !guarded)
        HSM_LOG("career: your own save has no backup or is awaiting recovery, so its slot is not borrowed; Progression plays on the career in memory and keeps nothing");
}

bool SaveGuard::CaptureFightEnd(Adapter& adapter) {
    UObject* gi = adapter.GameInstance();
    if (!gi) return false;
    Call capture(gi, "Override Player Character Equipment");   // GI_Settings.cpp:786
    if (!capture.valid()) return false;
    capture.set<bool>("Keep Exact Values", false);
    passOne_ = "Override Player Character Equipment";
    const bool ok = capture.invoke();
    passOne_ = nullptr;
    return ok;
}

void SaveGuard::CareerHubLoaded(Adapter& adapter) {
    if (career_.HubLoaded() == session::CareerStep::Keep) career_.Done(session::CareerStep::Keep, SaveCareer(adapter, "in the Tavern"));
}

bool SaveGuard::LoadCareer(Adapter& adapter, bool host) {
    const std::wstring dir = adapter.SaveGamesDir();
    UObject* gi = adapter.GameInstance();
    if (dir.empty() || !gi) { HSM_LOG("career: no save folder or game instance; Progression plays on the career in memory and keeps nothing"); return false; }
    std::vector<uint8_t> bytes;
    bool exists = false;
    const int slot = career_.Slot();
    const std::wstring kCareer = CareerName(slot);
    const bool readable = ReadAll(dir + kCareer, bytes, exists);
    std::string bad;
    const bool valid = exists && readable && CheckCareerSave(bytes.data(), bytes.size(), &bad);
    const session::CareerSource from = session::CareerSourceFor(exists, readable, valid);
    if (from == session::CareerSource::Refuse) {
        HSM_LOG("career: %ls could not be read; it is left as it is, and Progression plays on the career in memory and keeps nothing", kCareer.c_str());
        return false;
    }
    // What a career load leaves as it was: the travel's settings (the modes, Free Mode's choices; on the host the Day Time
    // and Day Count are the career's) and the player's own passports, held in a blank save object over the load.
    std::vector<Setting> keep = CaptureGameSettings();
    if (host) keep.erase(std::remove_if(keep.begin(), keep.end(), [](const Setting& s) { return s.name == "Day Time" || s.name == "Day Count"; }), keep.end());
    UObject* holder = adapter.NewSaveObject();
    const size_t held = holder ? CopyPassports(gi, holder) : 0;
    if (!BeginBorrow(dir, backup_, restoreTarget_)) {
        HSM_LOG("career: solo save changed or unavailable; its slot is not borrowed");
        return false;
    }
    if (from == session::CareerSource::FreshSetAside) {
        std::wstring aside;
        if (!SetAsideCareer(dir, slot, aside)) {
            RefillSlot(dir, backup_, restoreTarget_);
            HSM_LOG("career: %ls is no career save (%s) and could not be moved aside; Progression plays on the career in memory and keeps nothing", kCareer.c_str(), bad.c_str());
            return false;
        }
        HSM_LOG("career: %ls is no career save (%s); kept aside as %ls, and a new career starts", kCareer.c_str(), bad.c_str(), aside.c_str());
    }
    bool ok = false;
    own_ = true;
    if (from == session::CareerSource::File) {
        Call load(gi, "Load Game");   // GI_Settings.cpp:653: every saved field from the slot "GameProgress", the career's for this call
        if (PublishCareer(dir, backup_, bytes, restoreTarget_)) {
            SaveFileIdentity current;
            if (ReadIdentity(dir + kSave, current)) restoreTarget_.creation = current.creation;
            ok = WritePendingMarker(dir + PendingMarker(backup_), restoreTarget_) && load.valid() && load.invoke();
        }
    } else {
        // A new career: the game's own Delete Save (GI_Settings.cpp:309) resets every career field, makes a character and
        // fills the fight board. First Start stays on, so the Tavern opens with character creation (Map_Hub_Tavern_Frank);
        // the intro video is marked as played (UI_Startup_Menu.cpp:99, 173). Character creation no longer opens the Cellar
        // tutorial, and nothing reads First Start Tutorial Played any more (UI_CharacterCreation.cpp, build 26568321).
        Call reset(gi, "Delete Save");
        ok = reset.valid() && SlotAbsent(dir + kSave) && reset.invoke();
        if (ok) {
            // Delete Save also calls Reset Player Character, which can save a fresh character into the slot.
            ReadSlot(dir + kSave, bytes, restoreTarget_);
            SetBool(gi, "First Start Intro Played", true);
        }
    }
    own_ = false;
    if (held) CopyPassports(holder, gi);
    const size_t kept = ApplyGameSettings(keep);
    const bool back = RefillSlot(dir, backup_, restoreTarget_);
    if (!ok) HSM_LOG("career: the multiplayer career could not be %s; Progression plays on the career in memory and keeps nothing",
                     from == session::CareerSource::File ? "read in" : "made");
    else if (from == session::CareerSource::File) HSM_LOG("career: multiplayer career read in from %ls (%zu bytes); %zu setting(s) and %zu own passport(s) kept", kCareer.c_str(), bytes.size(), kept, held);
    else HSM_LOG("career: a new multiplayer career (character creation in the Tavern); %zu setting(s) and %zu own passport(s) kept", kept, held);
    if (!back) HSM_LOG("career: putting your own save back in its slot FAILED; the backup still holds it and goes back when the session ends");
    if (ok) careerDir_ = dir;
    return ok;
}

bool SaveGuard::DeleteCareer() {
    if (careerDir_.empty()) { HSM_LOG("career: Delete Save: no save folder known; the multiplayer career is left as it is"); return false; }
    const std::wstring kCareer = CareerName(career_.Slot()), kCareerPrev = CareerPrevName(career_.Slot());
    const std::wstring file = careerDir_ + kCareer, prev = careerDir_ + kCareerPrev;
    const bool had = GetFileAttributesW(file.c_str()) != INVALID_FILE_ATTRIBUTES;
    // One step back, as every career write keeps (HSMMP_Progression.prev.sav): a misclick is not the end of a career.
    const bool gone = had ? MoveFileExW(file.c_str(), prev.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0
                          : GetLastError() == ERROR_FILE_NOT_FOUND;
    if (!gone) {
        HSM_LOG("career: Delete Save: %ls could not be removed (Windows error %lu); the multiplayer career stays", kCareer.c_str(), GetLastError());
        return false;
    }
    const std::string kept = had ? " (the last one kept as " + session::CareerFileName(career_.Slot(), session::CareerFile::Prev) + ")" : " (it had not been saved yet)";
    HSM_LOG("career: Delete Save: the multiplayer career (slot %d) is deleted%s; your own save is untouched. The next Progression on that slot "
            "starts a new one (character creation)", career_.Slot(), kept.c_str());
    return true;
}

bool SaveGuard::SaveCareer(Adapter& adapter, const char* why) {
    const std::wstring dir = adapter.SaveGamesDir();
    const std::wstring kCareer = CareerName(career_.Slot()), kCareerPrev = CareerPrevName(career_.Slot());
    UObject* gi = adapter.GameInstance();
    if (dir.empty() || !gi || !BackupOnDisk(dir)) {
        HSM_LOG("career: NOT saved (%s): %s", why, dir.empty() || !gi ? "no save folder or game instance" : "the backup of your own save is gone, so its slot is not borrowed");
        return false;
    }
    // Save Game writes the career block (Day Time, Player Character, inventories, funds, combatants...) only while Current Play
    // Mode is 0; at 1 it writes the Free Mode characters and at 2 the Abyss fields (GI_Settings.cpp:1119-1219, build 26568321).
    // A lobby fight leaves the game instance at Play Mode 1 (PrepareFreeModeFight), and "Progression left" saves after it:
    // the file then had no career and replaced the career file. The mode is 0 for the call, and put back after it.
    uint8_t* mode = Field<uint8_t>(gi, "Current Play Mode");
    const uint8_t wasMode = mode ? *mode : uint8_t(0);
    if (!mode) { HSM_LOG("career: NOT saved (%s): Current Play Mode was not found on the game instance", why); return false; }
    // The game's own Save Game writes the career into the slot, emptied first so it makes a fresh save object and nothing
    // of the player's own save rides along into the career's file.
    if (!BeginBorrow(dir, backup_, restoreTarget_)) {
        HSM_LOG("career: NOT saved (%s): solo save changed or unavailable; its slot is not borrowed", why);
        return false;
    }
    if (wasMode != 0) { *mode = 0; HSM_LOG("career: saving (%s): Current Play Mode was %u, set to 0 for the save (the career block is written only at 0)", why, unsigned(wasMode)); }
    Call save(gi, "Save Game");   // GI_Settings.cpp:1119
    own_ = true;
    const bool called = save.valid() && SlotAbsent(dir + kSave) && save.invoke();
    own_ = false;
    *mode = wasMode;
    std::vector<uint8_t> bytes;
    std::string bad;
    const bool read = called && ReadSlot(dir + kSave, bytes, restoreTarget_) && restoreTarget_.exists;
    const bool good = read && CheckCareerSave(bytes.data(), bytes.size(), &bad);
    const bool kept = good && WritePendingMarker(dir + PendingMarker(backup_), restoreTarget_) &&
                      WriteAll(dir + kCareer, bytes, dir + kCareerPrev);
    const bool back = RefillSlot(dir, backup_, restoreTarget_);
    if (kept) HSM_LOG("career: saved (%s): %zu bytes to %ls", why, bytes.size(), kCareer.c_str());
    else if (called && read && !good) HSM_LOG("career: NOT saved (%s): the game's file is refused (%s); %ls is kept as it was", why, bad.c_str(), kCareer.c_str());
    else HSM_LOG("career: NOT saved (%s): %s", why, !called ? "Save Game could not be called" : !read ? "the game wrote no save" : "the career or its previous copy could not be written");
    if (!back) HSM_LOG("career: putting your own save back in its slot FAILED; the backup still holds it and goes back when the session ends");
    return kept;
}

// ---- The player's saves around a game with some mods off (session/hsm_save_sandbox.h) ------------------------------
// SaveSandboxEarly runs in DllMain before the engine starts and SaveSandboxAtExit at a process exit: Win32 file calls,
// no log. SaveSandboxLog writes what the start did once the log is open.
namespace {
bool g_sbRetry = false;
wchar_t g_sbRecovering[kPathMax] = {};
bool g_sbActive = false;              // this game's saves go back from g_sbFolder when it closes
wchar_t g_sbSaves[kPathMax] = {};     // ...\Saved\SaveGames\ (with the backslash)
wchar_t g_sbFolder[kPathMax] = {};    // the pending backup folder (with the backslash)
wchar_t g_sbMarker[kPathMax] = {};    // ...\Saved\HSMMP_SaveBackups\pending.txt
wchar_t g_sbStamp[kPathMax] = {};     // ...\Saved\HSMMP_SaveBackups\put-back.txt (read and logged at the next start)
wchar_t g_sbSession[kPathMax] = {};   // this process's session backup (BackupName): the put-back supersedes it
char g_sbStampText[64] = {};          // the pending folder's name, written into the stamp
std::vector<std::string> g_sbLog;     // what the start did, for SaveSandboxLog

std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }   // backup folder names are ASCII
std::string Narrow(const std::wstring& w) {
    std::string s;
    for (wchar_t c : w) s += c < 128 ? char(c) : '?';
    return s;
}

bool PlayerSaves(const std::wstring& dir, std::vector<std::wstring>& out) {
    if (!VisitSaves(dir.c_str(), [&](const wchar_t* name) {
        if (session::IsPlayerSaveName(name)) out.emplace_back(name);
        return true;
    })) return false;
    std::sort(out.begin(), out.end());
    return true;
}

std::vector<std::string> BackupFolders(const std::wstring& root) {
    std::vector<std::string> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((root + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (IsFile(fd)) continue;
        const std::string n = Narrow(fd.cFileName);
        if (session::IsBackupFolderName(n)) out.push_back(n);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(out.begin(), out.end());
    return out;
}

// The saves now are the ones in `folder`: the same player saves, byte for byte.
bool SameAs(const std::wstring& saves, const std::vector<std::wstring>& names, const std::wstring& folder) {
    std::vector<std::wstring> previous;
    if (!PlayerSaves(folder, previous) || previous != names) return false;
    for (const std::wstring& n : names) {
        std::vector<uint8_t> a, b;
        bool ea = false, eb = false;
        if (!ReadAll(saves + n, a, ea) || !ReadAll(folder + n, b, eb) || !ea || !eb || a != b) return false;
    }
    return true;
}

void RemoveFolder(const std::wstring& folder) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do { if (IsFile(fd)) DeleteFileW((folder + fd.cFileName).c_str()); } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(folder.c_str());
}

// A restart for a lobby (-hsmwaitfor): the game before this one may still be writing its saves and putting them back.
void WaitForRestartParent() {
    const std::string cl = CommandLineUtf8();
    if (CommandLineIgnoresHsmFlags(cl)) return;
    if (const int parent = CmdArgInt(cl, "hsmwaitfor", 0, 1, 0x7fffffff))
        if (HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, DWORD(parent))) { WaitForSingleObject(h, 30000); CloseHandle(h); }
}

// This game's exit puts its saves back from `folder` (and clears `marker`).
bool ArmPutBack(const std::wstring& saves, const std::wstring& folder, const std::wstring& marker, const std::wstring& stamp, const std::string& name, bool retry = false) {
    if (name.size() >= sizeof g_sbStampText || !Join(g_sbSaves, saves.c_str(), L"") || !Join(g_sbFolder, folder.c_str(), L"") ||
        !Join(g_sbRecovering, marker.c_str(), L".recovering") ||
        !Join(g_sbMarker, marker.c_str(), L"") || !Join(g_sbStamp, stamp.c_str(), L"") ||
        !Join(g_sbSession, saves.c_str(), BackupName(GetCurrentProcessId()).c_str()))
        return false;
    std::strcpy(g_sbStampText, name.c_str());
    g_sbRetry = retry;
    g_sbActive = true;
    return true;
}
}  // namespace

void SaveSandboxEarly() {
    const std::wstring ini = ModFilePath(L"HSMMod.ini");
    const bool backupOn = GetPrivateProfileIntW(L"mod", L"save_backup", 1, ini.c_str()) != 0;
    const bool sandboxOn = GetPrivateProfileIntW(L"mod", L"mods_off_save_restore", 1, ini.c_str()) != 0;
    wchar_t base[MAX_PATH];
    const DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return;
    const std::wstring saved = std::wstring(base) + L"\\HalfSwordUE5\\Saved\\";
    const std::wstring saves = saved + L"SaveGames\\", root = saved + L"HSMMP_SaveBackups\\";
    const std::wstring marker = root + L"pending.txt", stamp = root + L"put-back.txt";
    WaitForRestartParent();
    char b[512];
    if (const std::string done = ReadSmall(stamp); !done.empty()) {   // the last game with mods off closed and put them back
        g_sbLog.push_back("save: the last game with some mods off put your saves back from HSMMP_SaveBackups\\" + done + " when it closed");
        DeleteFileW(stamp.c_str());
    }
    const bool modsOff = modrules::ModsOffAtStart();   // after the wait: the game before set it
    const std::wstring recovering = marker + L".recovering";
    bool retry = false;
    std::string left;
    const wchar_t* stop = L"HSMMP_SaveBackups.blocked";
    if (!ReadRecoveryNote(marker, recovering, saved + stop, saves + stop, retry, left)) {
        g_sbLog.push_back("save: manual recovery needed. Keep both the live saves and HSMMP_SaveBackups. Check pending.txt, pending.txt.recovering and HSMMP_SaveBackups.blocked in Saved and SaveGames before retrying");
        return;
    }
    const session::SandboxStart plan = session::DecideSandboxStart(!left.empty(), modsOff, backupOn, sandboxOn);
    if (!backupOn && !plan.pending) g_sbLog.push_back("save: no backup of your saves at start (save_backup=0)");
    if (modsOff && !sandboxOn) g_sbLog.push_back("save: some mods are off for this game, and your saves are NOT put back when it closes (mods_off_save_restore=0)");
    // A session's backup left by a crash goes back first (SweepAtStartup; ModMain's call then finds nothing): what is
    // put back and copied below must be the player's own save, not a session's.
    if (plan.putBack || plan.pending) SweepAtStartup();
    if (plan.putBack) {
        const bool named = session::IsBackupFolderName(left);
        const std::wstring folder = named ? root + Wide(left) + L"\\" : std::wstring();
        int put = 0, made = 0;
        bool manual = true;
        const bool ok = named && PutBackFolder(saves.c_str(), folder.c_str(), retry ? nullptr : marker.c_str(),
                                               recovering.c_str(), put, made, manual);
        std::snprintf(b, sizeof b, "save: a game with some mods off did not close normally; %s HSMMP_SaveBackups\\%s (%d file(s) put back, %d it made moved there as .new)",
                      !named ? "its note is unreadable, nothing put back from" : ok ? "your saves are put back from" : "putting your saves back FAILED from",
                      left.c_str(), put, made);
        g_sbLog.push_back(b);
        if (manual) {
            g_sbLog.push_back("save: manual recovery needed. Keep the live saves and the original backup in HSMMP_SaveBackups\\" + left);
            return;
        }
        if (!ok) {
            if (!ArmPutBack(saves, folder, marker, stamp, left, true)) g_sbLog.push_back("save: could not prepare the put-back for this game's exit; the next start tries again");
            return;
        }
        if (!DeleteFileW(recovering.c_str())) return;
    }
    if (!plan.snapshot) return;
    std::vector<std::wstring> names;
    if (!PlayerSaves(saves, names)) {
        g_sbLog.push_back("save: could not list the player saves completely, no snapshot made");
        return;
    }
    if (names.empty()) {
        if (plan.pending) g_sbLog.push_back("save: some mods are off for this game; you have no saves yet to keep");
        return;
    }
    CreateDirectoryW(saved.c_str(), nullptr);
    CreateDirectoryW(root.c_str(), nullptr);
    std::vector<std::string> folders = BackupFolders(root);
    if (!session::SnapshotNeeded(plan.pending, !folders.empty() && SameAs(saves, names, root + Wide(folders.back()) + L"\\"))) {
        g_sbLog.push_back("save: your saves are unchanged since the backup in HSMMP_SaveBackups\\" + folders.back());
        return;
    }
    SYSTEMTIME t;
    GetSystemTime(&t);
    std::string name;
    for (unsigned n = 0; n < 100 && name.empty(); ++n) {
        const std::string candidate = session::BackupFolderName(t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond, n);
        if (CreateDirectoryW((root + Wide(candidate)).c_str(), nullptr)) name = candidate;
        else if (GetLastError() != ERROR_ALREADY_EXISTS) break;
    }
    if (name.empty()) {
        g_sbLog.push_back("save: could not make a backup folder in " + Narrow(root) + (plan.pending ? "; your saves are NOT put back after this game with some mods off" : ""));
        return;
    }
    const std::wstring folder = root + Wide(name) + L"\\";
    size_t copied = 0;
    for (const std::wstring& n : names) copied += CopyFileW((saves + n).c_str(), (folder + n).c_str(), FALSE) ? 1 : 0;
    if (copied != names.size()) {   // a partial copy never goes back: the missing slot would be moved aside
        std::snprintf(b, sizeof b, "save: the backup to HSMMP_SaveBackups\\%s copied %zu of %zu file(s)%s", name.c_str(), copied, names.size(),
                      plan.pending ? "; with one missing, your saves are NOT put back after this game with some mods off" : "");
        g_sbLog.push_back(b);
        return;
    }
    std::snprintf(b, sizeof b, "save: %zu save file(s) copied to HSMMP_SaveBackups\\%s%s", copied, name.c_str(),
                  plan.pending ? "; some mods are off for this game, so they are put back when it closes" : "");
    g_sbLog.push_back(b);
    if (plan.pending && !(WriteAll(marker, std::vector<uint8_t>(name.begin(), name.end())) && ArmPutBack(saves, folder, marker, stamp, name))) {
        DeleteFileW(marker.c_str());
        g_sbLog.push_back("save: could not note the backup to put back; your saves are NOT put back after this game with some mods off");
    }
    folders.push_back(name);
    for (const std::string& gone : session::BackupsToRemove(folders, session::kKeepBackups, plan.pending ? name : std::string()))
        RemoveFolder(root + Wide(gone) + L"\\");
}

void SaveSandboxAtExit() {
    if (!g_sbActive) return;
    g_sbActive = false;
    int put = 0, made = 0;
    bool manual;
    if (!PutBackFolder(g_sbSaves, g_sbFolder, g_sbRetry ? nullptr : g_sbMarker, g_sbRecovering, put, made, manual)) return;
    // Closed in a session: its backup holds GameProgress as this game had it (maybe already saved without the modded
    // items), and the next start's sweep would put it back over the save just put back.
    DeleteFileW(g_sbSession);
    DeleteFileW(g_sbRecovering);
    HANDLE h = CreateFileW(g_sbStamp, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD w = 0;
    WriteFile(h, g_sbStampText, DWORD(std::strlen(g_sbStampText)), &w, nullptr);
    CloseHandle(h);
}

void SaveSandboxLog() {
    for (const std::string& line : g_sbLog) HSM_LOG("%s", line.c_str());
    g_sbLog.clear();
}

#endif

}  // namespace hsm::game
