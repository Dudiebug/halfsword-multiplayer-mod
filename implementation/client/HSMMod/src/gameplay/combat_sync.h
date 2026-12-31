// Game-thread read of the replicated sever mask.
#pragma once
#include "session/hsm_combat.h"
#include "ue/engine.h"
#include <cstdint>

namespace hsm::game {

// Host: severed-parts bitmask (bit per Enum_DismembermentPart value, 0..14) read from the Willie's
// "Dismembered Parts Map". Returns 0 when the property is missing or does not look like the expected TMap.
uint32_t ReadSeveredMask(ue::UObject* willie);

}  // namespace hsm::game
