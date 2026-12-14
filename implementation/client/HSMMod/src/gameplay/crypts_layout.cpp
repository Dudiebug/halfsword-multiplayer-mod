// Half Sword 0.6.1.5 has no Crypts map, so on this line (development) the Crypts code is stubbed: nothing arms and nothing
// is read from the game. channel/0.7 holds the real code (docs/CHANNEL_0_7.md); keep the header as it is there.
#include "gameplay/crypts_layout.h"

namespace hsm::game::cryptslayout {
void InstallRule() {}
void SetNameForm(const std::string&) {}
void Arm(const crypts::Layout*) {}
const crypts::Layout* Armed() { return nullptr; }
void ArmCoop(bool) {}
bool CoopArmed() { return false; }
const crypts::Layout* OnLevel(ue::UObject*, Adapter&, uint32_t) { return nullptr; }
void Tick(Adapter&, uint32_t) {}
void CoopTick(Adapter&, uint32_t, const crypt::RoomList&, const std::function<void(uint16_t)>&) {}
bool CoopLive() { return false; }
bool Active() { return false; }
int Pending() { return 0; }
bool Loading() { return false; }
bool InLayout(const ue::UObject*) { return false; }
const crypts::Layout* Current() { return nullptr; }
int RowOfLevel(const ue::UObject*) { return -1; }
}  // namespace hsm::game::cryptslayout
