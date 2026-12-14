// Half Sword 0.6.1.5 has no Crypts map, so on this line (development) the Crypts code is stubbed: nothing arms and nothing
// is read from the game. channel/0.7 holds the real code (docs/CHANNEL_0_7.md); keep the header as it is there.
#include "gameplay/crypts_character.h"

namespace hsm::game::cryptschar {
std::vector<uint8_t> Load(Adapter&) { return {}; }
bool Save(Adapter&, const std::vector<uint8_t>&) { return false; }
}  // namespace hsm::game::cryptschar
