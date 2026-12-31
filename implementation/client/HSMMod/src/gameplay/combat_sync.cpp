#include "gameplay/combat_sync.h"
#include <windows.h>
#include "combat/hsm_ue_map.h"
#include "log.h"

namespace hsm::game {
using namespace hsm::ue;
namespace {

constexpr const char* kSeveredMap = "Dismembered Parts Map";     // Willie_BP.cpp:1016, Map<Byte<Enum_DismembermentPart>,Bool>

bool Readable(const void* p, size_t n) { return p && n && !IsBadReadPtr(p, n); }

}  // namespace

// The map's layout lives in shared/combat/hsm_ue_map.h (unit-tested); every read is pointer-checked and any surprise
// makes this fail closed. The reflected property size must match the layout the reader assumes.
uint32_t ReadSeveredMask(UObject* willie) {
    auto fail = [](const char* why) -> uint32_t {
        static bool logged = false;
        if (!logged) { HSM_LOG("combat: cannot read %s (%s)", kSeveredMap, why); logged = true; }
        return 0;
    };
    if (!willie) return 0;
    static int32_t propSize = -1;
    if (propSize < 0) {
        const FProperty* p = FindProperty(ClassOf(willie), kSeveredMap);
        propSize = p ? PropertySize(p) : 0;
    }
    if (propSize != int32_t(combat::kUeMapSize)) return fail("property missing or not a UE 5.4 TMap");
    const uint8_t* map = static_cast<const uint8_t*>(FieldPtr(willie, kSeveredMap));
    uint32_t mask = 0;
    switch (combat::ReadByteBoolMap(map, Readable, kCombatPartBits, mask)) {
        case combat::MapRead::Ok: return mask & kCombatPartMask;
        case combat::MapRead::Unreadable: return fail("TMap storage unreadable");
        case combat::MapRead::BadLayout: return fail("unexpected TMap layout");
        case combat::MapRead::BadEntry: return fail("unexpected key or value");
    }
    return fail("unknown result");
}

}  // namespace hsm::game
