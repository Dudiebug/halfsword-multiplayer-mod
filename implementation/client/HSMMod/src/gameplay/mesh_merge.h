// The armour vertex-paint crash at its root (combat/hsm_mesh_merge.h, public #855): every mesh the game merges at run time
// keeps the processor's copy of its vertices, so blood that lands on a dropped armour piece is painted from live memory.
// One native detour on USkeletalMergingLibrary::MergeMeshes, for the whole run and in single player too.
// armor_mesh_copy=0 in HSMMod.ini leaves the game as it is.
#pragma once

namespace hsm::game {

// False (the log says why) when this exe's function or its parameters are not the ones known here: nothing is changed then.
bool InstallMeshMergeGuard();

}  // namespace hsm::game
