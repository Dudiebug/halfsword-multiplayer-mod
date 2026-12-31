// Stock Willie voice loops that can outlive the fighter's native death tick.
// The death handler's transient death cue is a separate PlaySoundAtLocation call and is intentionally not listed here.
#pragma once
#include "util/hsm_names.h"
#include <cstdint>
#include <string_view>

namespace hsm::death {

inline bool IsStockLoop(std::string_view soundName) {
    return SameNameAscii(soundName, "Throat_Gurgling_Cue") || SameNameAscii(soundName, "heavy_exertion_Cue");
}

inline bool SkipReplicaLoop(std::string_view soundName, uint8_t ownerFlags) {
    return (ownerFlags & 1u) && IsStockLoop(soundName);
}

}  // namespace hsm::death
