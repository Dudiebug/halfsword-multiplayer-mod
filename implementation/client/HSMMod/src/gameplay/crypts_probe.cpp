// Half Sword 0.6.1.5 has no Crypts map, so on this line (development) the Crypts code is stubbed: nothing arms and nothing
// is read from the game. channel/0.7 holds the real code (docs/CHANNEL_0_7.md); keep the header as it is there.
#include "gameplay/crypts_probe.h"

namespace hsm::game {
void CryptsProbeLevel(bool, bool, ue::UObject*, uint32_t) {}
void CryptsProbeTick(uint32_t) {}
}  // namespace hsm::game
