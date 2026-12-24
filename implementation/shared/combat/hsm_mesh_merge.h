// The armour vertex-paint crash at its root (public #855). Half Sword 0.6.1.5 builds a loose armour piece of several parts
// as one mesh, merged when the piece appears (BP_Armor_Master and BP_Armor_Modular_Core_Master, BeginPlay:
// SkeletalMergingLibrary.MergeMeshes with bNeedsCpuAccess = false). The engine frees the processor's copy of such a mesh's
// vertices once the graphics card has them, but the mesh's buffers keep the old pointers. Blood that lands on a loose piece
// paints it (Blood_BP_P4), and the paint plugin's worker reads tangents, positions and skin weights through those pointers
// without asking whether the copy is still there: exe+0x4A33C5A, +0x4A38A4B/4F/58 and +0x3EE7D2F all read freed memory.
// A merged mesh that keeps its copy is read like any other. (Half Sword 0.7 still merges, but only the old BP_ArmorActor pieces.)
#pragma once
#include <cstdint>

namespace hsm::combat {

// FSkeletalMeshMergeParams (UE 5.4): the byte after StripTopLODS holds bNeedsCpuAccess (bit 0) and bSkeletonBefore (bit 1).
constexpr int kMergeFlagsOffset = 0x34;
constexpr uint8_t kMergeNeedsCpuAccess = 1;

// Asks the merge about to run to keep the processor's copy. True when the game had not asked for it.
inline bool KeepVertexCopy(void* mergeParams) {
    uint8_t& flags = static_cast<uint8_t*>(mergeParams)[kMergeFlagsOffset];
    const bool asked = (flags & kMergeNeedsCpuAccess) != 0;
    flags = uint8_t(flags | kMergeNeedsCpuAccess);
    return !asked;
}

}  // namespace hsm::combat
