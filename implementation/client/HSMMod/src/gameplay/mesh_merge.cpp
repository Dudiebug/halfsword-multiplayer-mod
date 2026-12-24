#include "gameplay/mesh_merge.h"
#include "combat/hsm_mesh_merge.h"
#include "log.h"
#include "ue/engine.h"
#include "ue/hook.h"

namespace hsm::game {
using namespace hsm::ue;
namespace {

// USkeletalMergingLibrary::MergeMeshes(const FSkeletalMeshMergeParams&), exe+0x4518410 in Steam builds 24185754 and
// 26568321. Its one caller is the Blueprint thunk, where it is found, so no address is kept here.
constexpr uint8_t kMergeMeshesPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x57, 0x41, 0x54, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0xAC, 0x24, 0xC0, 0xFD, 0xFF, 0xFF};
constexpr uint32_t kLogFirst = 3;
using MergeMeshesFn = UObject* (*)(void*);
MergeMeshesFn g_original = nullptr;
uint32_t g_kept = 0;

UObject* Detour(void* params) {
    if (combat::KeepVertexCopy(params) && g_kept++ < kLogFirst)
        HSM_LOG("meshmerge: a merged armour mesh keeps its vertex copy (%u%s)", g_kept, g_kept == kLogFirst ? "; no more are logged" : "");
    return g_original(params);
}

}  // namespace

bool InstallMeshMergeGuard() {
    // The flag has to be where KeepVertexCopy sets it: the byte from reflection, the bit by setting it in a zeroed copy.
    const FProperty* flag = StructMember(FindStruct("SkeletalMeshMergeParams"), "bNeedsCpuAccess");
    uint8_t probe[4] = {};
    if (!flag || PropertyOffset(flag) != combat::kMergeFlagsOffset || !SetBoolValue(flag, probe, true) || probe[0] != combat::kMergeNeedsCpuAccess) {
        HSM_LOG("meshmerge: SkeletalMeshMergeParams.bNeedsCpuAccess is not where this version expects it; merged armour is left as the game makes it");
        return false;
    }
    UObject* library = FindObject("SkeletalMergingLibrary", "Class");
    UFunction* thunk = library ? FindFunction(reinterpret_cast<UClass*>(library), "MergeMeshes") : nullptr;
    void* target = CalleeOfNative(thunk, kMergeMeshesPrologue, sizeof kMergeMeshesPrologue);
    if (!target) {
        HSM_LOG("meshmerge: MergeMeshes not found in this exe; merged armour is left as the game makes it");
        return false;
    }
    return HookNative(target, reinterpret_cast<void*>(&Detour), reinterpret_cast<void**>(&g_original), "USkeletalMergingLibrary::MergeMeshes");
}

}  // namespace hsm::game
