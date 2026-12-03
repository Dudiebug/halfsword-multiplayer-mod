// Checks a peer's loadout blob before the engine sees it (pure, no engine types). The blob is a UE 5.4 SaveGame file
// (GVAS) of SG_GameProgress_C carrying the player's passport; LoadGameFromSlot creates whatever class the file names
// and fills it with the tagged-property serializer, which trusts the file, so a hostile blob could make every machine
// instantiate any class and feed it attacker bytes (security audit 2026-10-26, H1). Only a file shaped exactly like
// this build's own passport export passes: the header layout, the SG_GameProgress_C class path, and top-level
// properties that are SG_GameProgress_C's own with their exact types (layout read from the game's GameProgress.sav,
// Steam build 24185754; build 26568321 checked: the struct GUIDs below are unchanged in the pak and every name is still an
// SG_GameProgress property. A fresh save object writes only what differs from its defaults, so its new Abyss / Transform
// fields and the renamed Free Mode Random Equipment Tier never appear in a passport export, and are not listed), each at most once, then "None". Values inside those properties are not walked: the class
// and every top-level type are fixed, and the engine skips nested tags its structs do not have. A fresh save object
// writes only what differs from its defaults, so any subset of the list is fine.
#pragma once
#include <climits>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>

namespace hsm {

constexpr const char* kPassportSaveClass = "/Game/Blueprints/SaveGame/SG_GameProgress.SG_GameProgress_C";
constexpr const char* kPassportSaveProperty = "Free Mode Player Character 1";

struct GvasProperty { const char* name; const char* type; };
// SG_GameProgress_C's properties as the game writes them: name, then the type tree (UE 5.4 complete type names).
constexpr GvasProperty kGameProgressProperties[] = {
    {"Day Time", "ByteProperty(Enum_DayTime(/Game/Blueprints/Enumerator/Enum_DayTime))"},
    {"Day Count", "IntProperty"},
    {"Player Character", "StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b)"},
    {"Merchant Inventory", "StructProperty(Str_Inventory(/Game/Blueprints/Structure/Inventory/Str_Inventory),56ede05e-4678-b389-4f60-08b3af6d676b)"},
    {"Player Funds", "IntProperty"},
    {"Available Weapons 1H", "ArrayProperty(StructProperty(Str_Passport_Weapon1(/Game/Blueprints/Structure/Passports/Str_Passport_Weapon1),4ffe2bb5-464d-c6a5-8138-3cadd2c7eb0d))"},
    {"Available Weapons 2H", "ArrayProperty(StructProperty(Str_Passport_Weapon1(/Game/Blueprints/Structure/Passports/Str_Passport_Weapon1),4ffe2bb5-464d-c6a5-8138-3cadd2c7eb0d))"},
    {"Available Shields", "ArrayProperty(StructProperty(Str_Passport_Weapon1(/Game/Blueprints/Structure/Passports/Str_Passport_Weapon1),4ffe2bb5-464d-c6a5-8138-3cadd2c7eb0d))"},
    {"Available Custom Armor", "ArrayProperty(StructProperty(Str_Passport_Armor1(/Game/Blueprints/Structure/Passports/Str_Passport_Armor1),ad7b47e0-4889-02da-185c-209d93b75b21))"},
    {"Free Mode Player Character 1", "StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b)"},
    {"Fencer Present", "BoolProperty"},
    {"Merchant Present", "BoolProperty"},
    {"Armorsmith Present", "BoolProperty"},
    {"Jester Present", "BoolProperty"},
    {"Available Combat Events", "ArrayProperty(StructProperty(Str_Passport_CombatEvent1(/Game/Blueprints/Structure/Passports/Str_Passport_CombatEvent1),57a75596-462b-60d7-4021-35b763311a77))"},
    {"Player Tier", "ByteProperty(Enum_Ranks(/Game/Blueprints/Enumerator/Enum_Ranks))"},
    {"Player Body Condition", "StructProperty(Str_Character_Body_Condition(/Game/Blueprints/Structure/Character/Str_Character_Body_Condition),19b60ed0-4002-95c8-2e02-9c9821ade11e)"},
    {"Dead Opponents", "ArrayProperty(StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b))"},
    {"Mercenaries for Hire", "MapProperty(IntProperty,StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b))"},
    {"Last Open Level", "SoftObjectProperty"},
    {"Last Open Level Path", "NameProperty"},
    {"Rounds To WIn", "IntProperty"},
    {"Rounds Won", "IntProperty"},
    {"Spawned Combatants", "ArrayProperty(StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b))"},
    {"Current Combat Mode", "ByteProperty(Enum_CombatEvent_Modes(/Game/Blueprints/Enumerator/Enum_CombatEvent_Modes))"},
    {"Player Character In Hell", "StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b)"},
    {"Free Mode Player Character 2", "StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b)"},
    {"Nemesis Opponents", "ArrayProperty(StructProperty(Str_Passport_Character1(/Game/Blueprints/Structure/Passports/Str_Passport_Character1),186c699a-4d6a-f0e8-1522-929b3295615b))"},
    {"First Start Intro Played", "BoolProperty"},
    {"First Start Tutorial Played", "BoolProperty"},
    {"First Start Innkeeper Greeted", "BoolProperty"},
    {"Armors Refreshed", "BoolProperty"},
};
constexpr size_t kGameProgressPropertyCount = sizeof kGameProgressProperties / sizeof kGameProgressProperties[0];

namespace gvas_detail {
struct Cursor {
    const uint8_t* d; size_t n; size_t p = 0; bool ok = true;
    bool need(size_t k) { if (!ok || n - p < k) ok = false; return ok; }
    void skip(size_t k) { if (need(k)) p += k; }
    uint8_t u8() { if (!need(1)) return 0; return d[p++]; }
    uint16_t u16() { if (!need(2)) return 0; uint16_t v = uint16_t(d[p] | d[p + 1] << 8); p += 2; return v; }
    int32_t i32() { if (!need(4)) return 0; uint32_t v = uint32_t(d[p]) | uint32_t(d[p + 1]) << 8 | uint32_t(d[p + 2]) << 16 | uint32_t(d[p + 3]) << 24; p += 4; return int32_t(v); }
    // An FString of at most `max` characters: ANSI (positive length) printable ASCII only, or UTF-16 (negative) with
    // every unit below 0x80 so it reads back as the same ASCII. Lengths count the terminating NUL, which must be there.
    std::string str(size_t max) {
        int32_t len = i32();
        if (!ok) return {};
        if (len == 0) return {};
        bool wide = len < 0;
        if (len == INT32_MIN || size_t(wide ? -int64_t(len) : len) > max + 1) { ok = false; return {}; }
        size_t count = size_t(wide ? -int64_t(len) : len);
        if (!need(count * (wide ? 2 : 1))) return {};
        std::string s;
        for (size_t i = 0; i < count; ++i) {
            unsigned c = wide ? unsigned(d[p + 2 * i] | d[p + 2 * i + 1] << 8) : d[p + i];
            if (i + 1 == count) { if (c != 0) ok = false; break; }
            if (c < 0x20 || c >= 0x7F) { ok = false; break; }
            s.push_back(char(c));
        }
        p += count * (wide ? 2 : 1);
        return ok ? s : std::string();
    }
    // A complete type name: "Name" or "Name(Inner,Inner)", at most 4 levels and 8 parameters each.
    std::string typeName(int depth = 0) {
        std::string name = str(256);
        int32_t inner = i32();
        if (!ok || name.empty() || inner < 0 || inner > 8 || (inner > 0 && depth >= 4)) { ok = false; return {}; }
        if (inner == 0) return name;
        name += '(';
        for (int32_t i = 0; i < inner && ok; ++i) { if (i) name += ','; name += typeName(depth + 1); }
        return ok ? name + ")" : std::string();
    }
};

// The GVAS header of an SG_GameProgress_C save from this engine, up to its first property tag (the caller checked that
// at least 64 bytes are there). nullptr when it is one, else the first problem.
inline const char* ReadSaveHeader(Cursor& c) {
    if (std::memcmp(c.d, "GVAS", 4) != 0) return "not a save file";
    c.skip(4);
    int32_t saveVersion = c.i32();
    if (saveVersion != 3) return "save version";
    int32_t ue4 = c.i32(), ue5 = c.i32();
    if (ue4 < 500 || ue4 > 1000 || ue5 < 1000 || ue5 > 2000) return "package version";
    uint16_t major = c.u16(), minor = c.u16();
    c.u16(); c.i32();
    if (major != 5 || minor != 4) return "engine version";
    c.str(128);                                                   // branch
    if (c.i32() != 3) return "custom version format";
    int32_t customs = c.i32();
    if (!c.ok || customs < 0 || customs > 256) return "custom versions";
    c.skip(size_t(customs) * 20);                                 // FGuid + int32 each
    if (c.str(256) != kPassportSaveClass || !c.ok) return "save class";
    if (c.u8() != 0) return "serialization control";              // UE 5.4 class serialization control extension: none
    return nullptr;
}
}  // namespace gvas_detail

// true: `d` is a passport save this build would write. `why` names the first problem otherwise.
inline bool CheckPassportSave(const uint8_t* d, size_t n, std::string* why = nullptr, size_t maxBytes = 256 * 1024) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (!d || n < 64 || n > maxBytes) return fail("size");
    gvas_detail::Cursor c{d, n};
    if (const char* bad = gvas_detail::ReadSaveHeader(c)) return fail(bad);
    bool seen[kGameProgressPropertyCount] = {};
    for (int props = 0;; ++props) {
        std::string name = c.str(256);
        if (!c.ok) return fail("truncated");
        if (name == "None") break;
        if (props >= 64) return fail("too many properties");
        std::string type = c.typeName();
        int32_t size = c.i32();
        uint8_t flags = c.u8();
        if (!c.ok || size < 0) return fail("property tag");
        if (flags & ~uint8_t(0x01 | 0x02 | 0x10)) return fail("property flags");   // array index, guid, bool value only
        if (flags & 0x01) c.i32();
        if (flags & 0x02) c.skip(16);
        size_t k = 0;
        for (; k < kGameProgressPropertyCount; ++k)
            if (name == kGameProgressProperties[k].name) break;
        if (k == kGameProgressPropertyCount || type != kGameProgressProperties[k].type) return fail("unknown property");
        if (seen[k]) return fail("repeated property");
        seen[k] = true;
        if (type == "BoolProperty" ? size != 0 : (flags & 0x10) != 0) return fail("bool property");
        if (type == "IntProperty" && size != 4) return fail("int property");
        c.skip(size_t(size));
        if (!c.ok) return fail("truncated");
    }
    if (n - c.p > 8) return fail("trailing data");
    for (size_t i = c.p; i < n; ++i) if (d[i] != 0) return fail("trailing data");
    return true;
}

// The career block of an SG_GameProgress_C save: the fields GI_Settings' Save Game writes only while Current Play Mode is 0
// (build 26568321, decomp Blueprints/GameInstances/GI_Settings.cpp Save_Game: the whole block is the last else of the
// Play Mode switch; mode 1 writes just the Free Mode characters, mode 2 the Abyss fields). A save written at any other mode
// has none of them. A fresh save object writes only what differs from its defaults, so a day-0 career with no funds omits
// Day Count and Player Funds: any one of these names marks the block (Player Character, which Delete Save fills with
// non-default values, is the usual one). Free Mode's names ("Free Mode Player Character 1", ...) are different properties.
constexpr const char* kCareerBlockProperties[] = {"Player Character", "Day Count", "Player Funds", "Day Time", "Player Inventory", "Merchant Inventory"};

// Walks a save's property tags to the first career field. 1: found. 0: walked to "None" without one (a save written outside
// Play Mode 0). -1: the walk could not follow the tags (a layout this code does not know): no verdict, not a refusal.
inline int CareerBlockState(const uint8_t* d, size_t n) {
    gvas_detail::Cursor c{d, n};
    if (gvas_detail::ReadSaveHeader(c)) return -1;
    for (int props = 0; props < 512; ++props) {
        const std::string name = c.str(256);
        if (!c.ok) return -1;
        if (name == "None") return 0;
        for (const char* marker : kCareerBlockProperties) if (name == marker) return 1;
        c.typeName();
        const int32_t size = c.i32();
        const uint8_t flags = c.u8();
        if (!c.ok || size < 0 || (flags & 0x04)) return -1;     // property extensions: not written by this game
        if (flags & 0x01) c.i32();
        if (flags & 0x02) c.skip(16);
        c.skip(size_t(size));
        if (!c.ok) return -1;
    }
    return -1;
}

// The multiplayer career's file (session/hsm_mp_career.h): a whole SG_GameProgress_C save from this engine. This
// machine's own game wrote it (Save Game into the slot, copied out), so only its shape is checked: the header and save
// class, and that it ends as a save does, "None" with at most 8 zero bytes after it. That is no proof the file is whole
// (structs inside end with "None" too); the atomic write that made it sees to that. Its properties are not walked to
// check them: a career carries far more than a passport (CheckPassportSave is the one for peers' bytes). They are walked
// for one thing, the career block (CareerBlockState): a save written outside Play Mode 0 has none, and passing it would
// replace the career with a file that holds no career ("no career block"). A walk that cannot follow the tags does not refuse.
// The size cap only refuses garbage: careers grow 0.3-0.8 MB a fight (the game's own save), and 32 MB refused every save of a
// long career after it (a 0.8.3 player's 33.5 MB career: "the game's file is refused (size)" at each Tavern visit, progress lost).
constexpr size_t kMaxCareerSaveBytes = size_t(256) << 20;
inline bool CheckCareerSave(const uint8_t* d, size_t n, std::string* why = nullptr, size_t maxBytes = kMaxCareerSaveBytes) {
    auto fail = [why](const char* w) { if (why) *why = w; return false; };
    if (!d || n < 64 || n > maxBytes) return fail("size");
    gvas_detail::Cursor c{d, n};
    if (const char* bad = gvas_detail::ReadSaveHeader(c)) return fail(bad);
    static constexpr uint8_t kNone[] = {5, 0, 0, 0, 'N', 'o', 'n', 'e', 0};   // FString "None", the end of the properties
    for (size_t zeros = 0; zeros <= 8; ++zeros) {                // the tail tried: the last `zeros` bytes, all zero
        if (zeros > 0 && d[n - zeros] != 0) break;               // the byte this try adds is not zero: nothing further back
        if (n - c.p < zeros + sizeof kNone) break;               // "None" would reach into the header
        if (std::memcmp(d + n - zeros - sizeof kNone, kNone, sizeof kNone) == 0)
            return CareerBlockState(d, n) == 0 ? fail("no career block") : true;
    }
    return fail("no end of properties");
}

}  // namespace hsm
