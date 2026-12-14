// Half Sword 0.6.1.5 has no Crypts map, so on this line (development) the Crypts code is stubbed: nothing arms and nothing
// is read from the game. channel/0.7 holds the real code (docs/CHANNEL_0_7.md); keep the header as it is there.
#include "gameplay/crypts_loot.h"

namespace hsm::game::cryptsloot {
namespace {
bool g_lockedGates = true;   // [mod] crypts_locked_gates: kept so the setting reads back the same
}
void InstallRule() {}
void SetLockedGates(bool on) { g_lockedGates = on; }
bool LockedGates() { return g_lockedGates; }
void Reset() {}
void Tick(uint32_t, const Env&) {}
void OnLoot(const crypt::CryptLootMsg&, bool) {}
void OnDoor(const crypt::CryptDoorMsg&, bool) {}
void ForEachRecord(const std::function<void(const std::vector<uint8_t>&)>&) {}
}  // namespace hsm::game::cryptsloot
