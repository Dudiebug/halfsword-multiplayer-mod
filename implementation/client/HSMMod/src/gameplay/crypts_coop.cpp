// Half Sword 0.6.1.5 has no Crypts map, so on this line (development) the Crypts code is stubbed: nothing arms and nothing
// is read from the game. channel/0.7 holds the real code (docs/CHANNEL_0_7.md); keep the header as it is there.
#include "gameplay/crypts_coop.h"

namespace hsm::game::cryptscoop {
void InstallRule() {}
void InstallScripts() {}
void RemoveScripts() {}
void SetModFighterTest(std::function<bool(const ue::UObject*)>) {}
void SetHostSpawns(bool) {}
void SetSpawnsLikeGame(bool) {}
void OnLevel(bool, uint32_t) {}
void Tick(uint32_t, const Env&) {}
bool Armed() { return false; }
bool InEntranceRoom(double, double, double) { return false; }
uint16_t RoomSeqAt(double, double, double) { return 0; }
int Live() { return 0; }
int ForgetEnemy(ue::UObject*) { return 0; }
int SpawnedWillies() { return -1; }
int CatalogOfClass(const std::string&) { return -1; }
}  // namespace hsm::game::cryptscoop
