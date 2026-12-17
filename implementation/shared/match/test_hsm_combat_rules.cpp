#include "match/hsm_match.h"
#include "protocol/hsm_protocol.h"
#include "session/hsm_progvote.h"
#include <cassert>
#include <limits>

using namespace hsm;

int main() {
    MatchConfig c;
    assert(c.boneFragilityPct == 100 && !c.progressionOneLife && !c.vanillaGrabbing);
    c.boneFragilityPct = 255;
    c.progressionOneLife = c.vanillaGrabbing = true;
    const auto run = Sanitize(ProgressionConfig(c));
    assert(run.progressionOneLife && run.vanillaGrabbing && run.boneFragilityPct == 200);
    assert(run.damagePct == c.damagePct);
    assert(WeightFromSlider(152.5f, kBoneFragilityMaxPct) == 155);
    assert(WeightFromSlider(201.f, kBoneFragilityMaxPct) == 200);
    assert(WeightFromSlider(152.5f) == 100);
    assert(WeightFromSlider(std::numeric_limits<float>::infinity(), kBoneFragilityMaxPct) == 200);
    assert(WeightFromSlider(std::numeric_limits<float>::quiet_NaN(), kBoneFragilityMaxPct) == 0);
    assert(BoneSnappingRate(0.75f, 100) == 0.75f);
    assert(BoneSnappingRate(0.75f, 0) == 0.f);
    assert(BoneSnappingRate(0.75f, 50) == 0.375f);
    assert(BoneSnappingRate(0.75f, 200) == 1.5f);
    assert(BoneSnappingRate(9.f, 200) == kPinnedPhysicsMax);
    assert(BoneSnappingRate(-1.f, 0) == -1.f);
    assert(BoneSnappingRate(std::numeric_limits<float>::quiet_NaN(), 100) == -1.f);
    return 0;
}
