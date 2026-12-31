#include "gameplay/object_sync.h"
#include "gameplay/weapon_hands.h"
#include "combat/hsm_equip.h"
#include "log.h"
#include <algorithm>
#include <cstdio>

// Stand-in hands: drop detection, the hand matching and seating (sync/hsm_handmatch.h), the drops heard of and the weapons a
// stand-in let go of. Moved unchanged out of prop_sync.cpp; the functions stay members of the prop class.

namespace hsm::game {
using namespace hsm::ue;
using namespace hsm::game::hands;

// A weapon leaves the hand of a fighter simulated here (dropped, thrown, disarmed): the hand field moves off it and
// the game takes the fighter off its "Parent Actors". Set Up Right/Left Hand Weapon does that to a weapon going into a
// slot too (Willie_BP.cpp:8932): the game's own sheathe keeps "Parent Actors" only while its scabbard pulls the weapon in,
// so a stand-in's hand also asks the slots (SlotsOf, combat::LeftHandIntoSlot).

// A fighter's five slot variables (SheathSlots_Enum order), each name written out so tools/check_reflection.py sees it.
static UClass* GripOf(UObject* weapon) {
    UClass** p = Field<UClass*>(weapon, "Grip Module");
    return p ? *p : nullptr;
}
static std::array<const void*, combat::kEquipSlots> SlotsOf(UObject* willie) {
    std::array<const void*, combat::kEquipSlots> out{};
    UObject** f[combat::kEquipSlots] = {Field<UObject*>(willie, "Weapon Slot R 1"), Field<UObject*>(willie, "Weapon Slot R 2"),
                                        Field<UObject*>(willie, "Weapon Slot Back"), Field<UObject*>(willie, "Weapon Slot L 1"),
                                        Field<UObject*>(willie, "Weapon Slot L 2")};
    for (int k = 0; k < combat::kEquipSlots; ++k) out[size_t(k)] = f[k] ? *f[k] : nullptr;
    return out;
}
void ObjectSync::DetectDrops(double nowMs, const std::vector<std::pair<uint8_t, UObject*>>& owned) {
    std::array<bool, kMaxWillies + 1> seen{};
    for (const auto& [e, w] : owned) {
        if (!ValidEntity(e) || !w) continue;
        seen[e] = true;
        Hands& h = hands_[e];
        std::array<UObject*, 2> cur{ObjectField(w, 1), ObjectField(w, 2)};
        if (cur[1] == cur[0]) cur[1] = nullptr;   // one weapon in both hands: the right hand has it (as the rig counts it)
        if (h.willie == w) {
            for (int hand = 0; hand < 2; ++hand) {
                UObject* prev = h.weapon[hand];
                if (!prev || prev == cur[0] || prev == cur[1]) continue;   // still held, maybe in the other hand
                if (!adapter_->StillValid(prev, h.index[hand]) || !adapter_->IsWeapon(prev) || adapter_->IsBodyWeapon(prev) ||
                    ObjectField(prev, 0))
                    continue;
                ++n_.drops;
                uint64_t id = 0;
                if (auto known = byActor_.find(prev); known != byActor_.end()) id = known->second;
                else {
                    id = MintDropPropId(e, uint8_t(hand), dropSeq_[e], dropEpoch_[e], [&](uint64_t c) { return InUse(c, nowMs); });
                    if (!id) { ++n_.mintFailed; continue; }
                    ++n_.minted;
                    if (!Track(id, prev)) continue;
                }
                if (auto p = props_.find(id); p != props_.end()) {
                    Prop& dropped = p->second;
                    dropped.lastContactMs = nowMs;   // Touch now
                    // 0.8.0-pre18: the owner's drop falls whatever policy the weapon still carries (the stand-in paths below
                    // re-arm theirs; a weapon left with gravity off hung in the air, rested there and was released FREE).
                    // Only a weapon with gravity off is re-armed: the full restore also blocks Pawn and PhysicsBody, which
                    // would undo the game's own ignore of the last holder right after a normal drop.
                    bool gravity = true;
                    if (adapter_->StillValid(dropped.root, dropped.rootIndex)) {
                        Call g(dropped.root, "IsGravityEnabled");
                        if (g.valid() && g.invoke()) gravity = g.get<bool>("ReturnValue");
                    }
                    if (!gravity) {
                        dropped.restoreTicks = kRestoreTicks;
                        RestorePhysics(dropped.actor, dropped.root, dropped.rootIndex);
                        ++n_.dropRestored;
                        HSM_LOG("props: dropped %s had no gravity; physics restored", ObjectName(dropped.actor).c_str());
                    }
                }
            }
        }
        h = Hands{};   // a new fighter (respawn) starts clean: nothing it never held is a drop
        h.willie = w;
        for (int hand = 0; hand < 2; ++hand) {
            h.weapon[hand] = cur[hand];
            h.index[hand] = cur[hand] ? ObjectIndex(cur[hand]) : -1;
        }
    }
    for (uint8_t e = 1; e <= kMaxWillies; ++e)
        if (!seen[e] && hands_[e].willie) hands_[e] = Hands{};
}

// Drops heard of (a Touch Grant on an id this machine does not know, from the machine that owns the id's fighter). The
// weapon in that hand of the stand-in when the drop was heard is its witness (OnGrant): the drop's copy, let go of once
// the owner's pose shows that hand empty or another class, or at the deadline whatever the pose shows (no pose, or one
// that never caught up; DeadlineRelease). A witness the stand-in let go of already (it left by itself, or the hand
// matching was quicker) is adopted from loose_; with no witness (the hand was empty when the drop was heard) only a
// weapon let go of from that hand before can be the drop's (sync::AdoptCandidate). Anything else in that hand is never
// the drop's (test 5: a drop heard while the hand was empty forced out the secondary drawn 4 s later): at the deadline
// the drop is given up (GiveUp).
void ObjectSync::ResolvePending(double nowMs) {
    for (auto it = pending_.begin(); it != pending_.end();) {
        const uint64_t id = it->first;
        const PendingDrop& d = it->second;
        bool done = props_.count(id) != 0;
        const uint8_t owner = PropOwnerEntity(id);
        const int hand = PropHand(id);
        if (!done) {
            UObject* standIn = standIns_->ActorOf(owner);
            UObject* copy = UntrackedInHand(standIn, hand);
            sync::DropFacts f;
            f.witnessed = d.witness != nullptr;
            f.holdsWitness = f.witnessed && copy == d.witness && adapter_->StillValid(copy, d.witnessIndex);
            f.deadline = nowMs >= d.deadlineMs;
            if (f.holdsWitness) {
                uint32_t poseClass = 0;
                const bool havePose = standIns_->PoseHand(owner, hand, poseClass);
                f.poseShowsLetGo = ResolveDropNow(havePose, poseClass, ClassHashOf(copy));
            }
            if (!f.holdsWitness && Adopt(id, owner, hand, d, nowMs)) {
                done = true;
            } else {
                switch (sync::StepDrop(f)) {
                case sync::DropAct::Wait: break;
                case sync::DropAct::Release:
                    done = true;
                    if (!f.poseShowsLetGo) DeadlineRelease(id, owner, hand, standIn, copy);
                    else if (ReleaseFromStandIn(id, standIn, hand, copy)) ++n_.resolved;
                    break;
                case sync::DropAct::GiveUp:
                    done = true;
                    GiveUp(id, owner, hand, d, copy, nowMs);
                    break;
                }
            }
        }
        it = done ? pending_.erase(it) : std::next(it);
    }
}

// A real weapon in that hand of the stand-in (its "Parent Actors" lists the stand-in) that no prop names; nullptr if none.
UObject* ObjectSync::UntrackedInHand(UObject* standIn, int hand) {
    UObject* w = standIn ? ObjectField(standIn, hand == 0 ? 1 : 2) : nullptr;
    if (!w || byActor_.count(w) || !adapter_->IsWeapon(w) || adapter_->IsBodyWeapon(w) || !Adapter::WeaponHeldBy(w, standIn)) return nullptr;
    return w;
}

// A drop with no copy here: its witness is gone, or there was none and nothing that hand let go of before is the drop's.
// The weapon stays wherever it is here, and a later Grant of the id opens no other window (givenUp_).
void ObjectSync::GiveUp(uint64_t id, uint8_t owner, int hand, const PendingDrop& d, UObject* copy, double nowMs) {
    ++n_.unresolved;
    for (auto g = givenUp_.begin(); g != givenUp_.end();) g = nowMs - g->second >= kLooseKeepMs ? givenUp_.erase(g) : std::next(g);
    givenUp_[id] = nowMs;
    std::string heard = "that hand empty";
    if (d.witness)
        heard = adapter_->StillValid(d.witness, d.witnessIndex) ? ObjectName(d.witness) + " in it, not in that hand since"
                                                                 : std::string("a weapon in it, destroyed since");
    const std::string holds = copy ? ObjectName(copy) : std::string("nothing untracked");
    HSM_LOG("props: drop %016llx (entity %u, hand %d) not found on its stand-in (heard with %s; that hand holds %s now); that "
            "weapon stays local here until its stream places it", static_cast<unsigned long long>(id), owner, hand, heard.c_str(), holds.c_str());
    // 0.8.0-pre18: its stream will say where the weapon is (TickLate); the class the owner's hand showed narrows the match.
    for (auto l = late_.begin(); l != late_.end();) l = sync::LateDropExpired(l->second.givenUpMs, nowMs) ? late_.erase(l) : std::next(l);
    uint32_t cls = d.heardClass;
    StandIns::PoseHandView pose;
    if ((cls == sync::kHandEmpty || cls == sync::kHandUnknown) && standIns_->PoseHandInfo(owner, hand, pose)) cls = pose.prevClassHash;
    LateDrop& l = late_[id];
    l = LateDrop{};
    l.givenUpMs = nowMs;
    l.classHint = cls;
}

// Given-up drops (late_): once the owner's stream has said where the dropped weapon is, the loose weapon here nearest to
// that place (sync::PickLateMatch) becomes the drop's prop: streamed, driven to the stream, despawned when idle. A weapon
// that is a prop here under another id is not taken (aliased, logged once). Tried every kLateTryMs, from the cached weapon list.
void ObjectSync::TickLate(double nowMs) {
    constexpr double kLateTryMs = 500.0;
    for (auto it = late_.begin(); it != late_.end();) {
        const uint64_t id = it->first;
        LateDrop& l = it->second;
        if (props_.count(id)) { it = late_.erase(it); continue; }   // tracked by another path since
        if (sync::LateDropExpired(l.givenUpMs, nowMs)) {
            ++n_.lateExpired;
            HSM_LOG("props: drop %016llx never matched a weapon here (%s)", static_cast<unsigned long long>(id),
                    view_.Find(id) ? "its stream placed it, nothing of its class lay there" : "no stream was heard");
            it = late_.erase(it);
            continue;
        }
        const BodyStateMsg* st = view_.Find(id);
        if (!st || nowMs - l.triedMs < kLateTryMs) { ++it; continue; }
        l.triedMs = nowMs;
        if (nowMs - weaponsMs_ >= kWeaponsRefreshMs) {
            weaponsMs_ = nowMs;
            weapons_.clear();
            for (UObject* w : adapter_->WeaponActors())
                if (!adapter_->IsBodyWeapon(w)) weapons_.push_back(Candidate{w, ObjectIndex(w), ClassHashOf(w)});
        }
        std::vector<sync::LateCandidate> cands;
        std::vector<UObject*> actors;
        for (const Candidate& c : weapons_) {
            if (!adapter_->StillValid(c.actor, c.index) || ObjectField(c.actor, 0)) continue;   // gone, held or sheathed
            const FVector at = adapter_->ActorLocation(c.actor);
            sync::LateCandidate lc;
            lc.pos = sync::V3{at.x, at.y, at.z};
            lc.classHash = c.classHash;
            lc.propElsewhere = byActor_.count(c.actor) != 0;
            cands.push_back(lc);
            actors.push_back(c.actor);
        }
        const sync::LatePick pick = sync::PickLateMatch(cands, l.classHint, sync::V3{st->px, st->py, st->pz});
        if (pick.index < 0) { ++it; continue; }
        UObject* w = actors[size_t(pick.index)];
        if (pick.aliased) {
            ++n_.lateAliased;
            HSM_LOG("props: drop %016llx streams %.0f cm from %s, which is prop %016llx here already; not bound",
                    static_cast<unsigned long long>(id), pick.distUu, ObjectName(w).c_str(),
                    static_cast<unsigned long long>(byActor_[w]));
            it = late_.erase(it);
            continue;
        }
        Prop* p = Track(id, w);
        if (!p) { it = late_.erase(it); continue; }   // no physics body (Track logged it)
        p->restoreTicks = kRestoreTicks;
        RestorePhysics(p->actor, p->root, p->rootIndex);
        p->dirty = true;              // Drive it to the stream's place now
        ++n_.lateRecovered;
        HSM_LOG("props: drop %016llx matched late to %s (%.0f cm from its stream)", static_cast<unsigned long long>(id),
                ObjectName(w).c_str(), pick.distUu);
        it = late_.erase(it);
    }
}

// A drop whose deadline passed while the stand-in still holds its witness. Let go of (forced), unless the owner holds
// that prop again (a Hold Grant to the owner's slot), when the copy in hand is that weapon, held, and becomes the prop
// where it is (kept).
void ObjectSync::DeadlineRelease(uint64_t id, uint8_t owner, int hand, UObject* standIn, UObject* copy) {
    if (view_.Level(id) == LeaseLevel::Hold && view_.Streamer(id) == OwnerSlotOf(owner)) {
        Prop* p = Track(id, copy);
        if (!p) return;
        p->dirty = view_.Find(id) != nullptr;
        if (++n_.kept <= kLogFirst)
            HSM_LOG("props: drop %016llx (entity %u, hand %d): the owner holds it again; %s in that hand of its stand-in is that prop",
                    static_cast<unsigned long long>(id), owner, hand, ObjectName(copy).c_str());
        return;
    }
    const std::string name = ObjectName(copy);
    if (ReleaseFromStandIn(id, standIn, hand, copy) && ++n_.forced <= kLogFirst)
        HSM_LOG("props: drop %016llx (entity %u, hand %d): the owner's pose never showed that hand let go; %s let go of at the deadline",
                static_cast<unsigned long long>(id), owner, hand, name.c_str());
}

// The game's own drop on the stand-in: "Set Up ... Hand Weapon" with no class detaches the weapon in that hand
// ("Dropped With no Damage": no blow), clears the hand and takes the stand-in off the weapon's "Parent Actors". With the grip type at 0 the
// same function destroys the weapon instead, so that case is left alone. Not under ScriptHookBypass: the claims
// hooks keep guarding anything it might reach.
bool ObjectSync::ReleaseFromStandIn(uint64_t propId, UObject* standIn, int hand, UObject* copy) {
    char what[24];
    std::snprintf(what, sizeof what, "%016llx", static_cast<unsigned long long>(propId));
    const DropResult r = DropFromHands(standIn, hand, copy, what);
    ForgetHeld(PropOwnerEntity(propId), standIn);
    if (r != DropResult::Dropped) return false;
    if (env_.handsChanged) env_.handsChanged(PropOwnerEntity(propId));
    Prop* p = Track(propId, copy);
    if (!p) return false;
    p->restoreTicks = kRestoreTicks;
    RestorePhysics(p->actor, p->root, p->rootIndex);
    p->dirty = view_.Find(propId) != nullptr;
    return true;
}

// The drop itself, for ReleaseFromStandIn and the hand matching: both hands when the stand-in holds copy in both.
// Dropped once neither hand holds it and its "Parent Actors" is empty; what names it in the log.
ObjectSync::DropResult ObjectSync::DropFromHands(UObject* standIn, int hand, UObject* copy, const std::string& what) {
    const int32_t copyIndex = ObjectIndex(copy);
    for (int pass = 0; pass < 2; ++pass) {
        const int h = pass == 0 ? hand : 1 - hand;
        if (pass == 1 && ObjectField(standIn, h == 0 ? 1 : 2) != copy) break;   // held in both hands: let the other go too
        uint8_t* grip = h == 0 ? Field<uint8_t>(standIn, "R_GripType_Current") : Field<uint8_t>(standIn, "L_GripType_Current");
        if (!grip || *grip == 0) {
            ++n_.releaseSkipped;
            HSM_LOG("props: %s hand %d grip type unreadable or 0: not dropping %s there (the game would destroy it)",
                    ObjectName(standIn).c_str(), h, what.c_str());
            return DropResult::Skipped;
        }
        bool ok = false;
        if (h == 0) {
            Call c(standIn, "Set Up Right Hand Weapon");
            c.set<bool>("Dropped With no Damage", true);
            ok = c.invoke();
        } else {
            Call c(standIn, "Set Up Left Hand Weapon");
            c.set<bool>("Dropped with No Damage", true);
            ok = c.invoke();
        }
        if (!ok) break;
    }
    if (!adapter_->StillValid(copy, copyIndex) || ObjectField(standIn, 1) == copy || ObjectField(standIn, 2) == copy ||
        ObjectField(copy, 0)) {
        ++n_.releaseFailed;
        HSM_LOG("props: %s did not let go of %s; that weapon stays with the stand-in here", ObjectName(standIn).c_str(), what.c_str());
        return DropResult::Failed;
    }
    return DropResult::Dropped;
}

// ---------------------------------------------------------------- stand-in hands (sync/hsm_handmatch.h)

uint32_t ObjectSync::ClassHashOf(UObject* actor) {
    if (!actor) return 0;
    const std::string name = ObjectName(reinterpret_cast<UObject*>(ClassOf(actor)));
    const uint32_t h = sync::WeaponClassHash(name.c_str());
    classNames_.Note(name);   // so a log line can name the class later
    return h;
}

// What a stand-in holds as the pose counts it: real weapons only (no fists or feet), one weapon in both hands as the right's.
std::array<UObject*, 2> ObjectSync::HandsOf(UObject* standIn) {
    std::array<UObject*, 2> cur{ObjectField(standIn, 1), ObjectField(standIn, 2)};
    if (cur[1] == cur[0]) cur[1] = nullptr;
    for (UObject*& w : cur)
        if (w && (!adapter_->IsWeapon(w) || adapter_->IsBodyWeapon(w))) w = nullptr;
    return cur;
}

void ObjectSync::SetHeld(StandInHand& sh, UObject* weapon) {
    if (sh.held == weapon) return;
    sh.held = weapon;
    sh.heldIndex = weapon ? ObjectIndex(weapon) : -1;
    sh.heldClass = ClassHashOf(weapon);
    sh.match.Reset();   // a mismatch clock belongs to the weapon it was started for
}

// This code changed the stand-in's hands: what they hold now is the matcher's starting point, not a weapon that left.
void ObjectSync::ForgetHeld(uint8_t entity, UObject* standIn) {
    if (!ValidEntity(entity)) return;
    StandInHands& s = standInHands_[entity];
    if (s.willie != standIn) return;
    const std::array<UObject*, 2> cur = HandsOf(standIn);
    for (int h = 0; h < 2; ++h) SetHeld(s.hand[size_t(h)], cur[size_t(h)]);
}

// Every stand-in's hands against its owner's pose.
void ObjectSync::MatchStandIns(double nowMs) {
    if (!env_.equipToken || !env_.mayBeDraw || !env_.mayBeSheathe || !env_.deadBones) return;
    for (uint8_t e = 1; e <= kMaxWillies; ++e) {
        StandInHands& s = standInHands_[e];
        UObject* standIn = standIns_->ActorOf(e);
        if (!standIn) { if (s.willie) s = StandInHands{}; continue; }
        const int32_t index = ObjectIndex(standIn);
        std::array<UObject*, 2> cur = HandsOf(standIn);
        if (s.willie != standIn || s.index != index) {   // a new stand-in (bound, respawned): what it holds now is its start
            s = StandInHands{};
            s.willie = standIn;
            s.index = index;
            s.boundMs = nowMs;
            for (int h = 0; h < 2; ++h) SetHeld(s.hand[size_t(h)], cur[size_t(h)]);
            // Test 5: a respawned stand-in's hand went empty 330 ms after its weapon was given, with nothing logged.
            HSM_LOG("props: stand-in of e%u is %s; hand 0 holds %s, hand 1 %s", e, ObjectName(standIn).c_str(),
                    cur[0] ? ObjectName(cur[0]).c_str() : "nothing", cur[1] ? ObjectName(cur[1]).c_str() : "nothing");
        }
        for (int h = 0; h < 2; ++h) MatchHand(e, standIn, h, cur, nowMs);
    }
}

void ObjectSync::MatchHand(uint8_t e, UObject* standIn, int h, std::array<UObject*, 2>& cur, double nowMs) {
    StandInHand& sh = standInHands_[e].hand[size_t(h)];
    UObject* prev = sh.held;
    // Left both hands with nothing here letting it go (this code and Equip update or keep what they change; a sheathed
    // weapon keeps its "Parent Actors"): the stand-in dropped it by itself.
    if (prev && prev != cur[0] && prev != cur[1]) {
        if (!adapter_->StillValid(prev, sh.heldIndex)) {
            if (!sh.selfDropLogged)
                HSM_LOG("props: stand-in of e%u: the weapon in hand %d is gone, %.0f ms after the stand-in was bound", e, h,
                        nowMs - standInHands_[e].boundMs);
            sh.selfDropLogged = true;
        } else if (g_sheatheKept && combat::LeftHandIntoSlot(prev, SlotsOf(standIn))) {
            // Sheathed (EquipSync or the game): the slot holds it. Set Up ... Hand Weapon took the stand-in off its "Parent
            // Actors" all the same, so that test alone would make it fall out of the slot.
        } else if (!ObjectField(prev, 0)) {
            SelfDropped(e, standIn, h, sh, cur, nowMs);
            if (env_.handsChanged) env_.handsChanged(e);
        }
    }
    SetHeld(sh, cur[size_t(h)]);

    StandIns::PoseHandView pose;
    sync::HandFacts f;
    f.havePose = standIns_->PoseHandInfo(e, h, pose);
    f.poseClass = pose.classHash;
    f.poseSinceMs = pose.sinceMs;
    f.tokenKnown = env_.equipToken(e, h, f.token);
    if (f.tokenKnown && f.token >= 1 && f.token <= combat::kEquipSlots) f.tokenSlotEmpty = !SlotsOf(standIn)[size_t(f.token - 1)];
    f.holding = sh.held != nullptr;
    f.boundMs = standInHands_[e].boundMs;
    f.heldClass = sh.heldClass;
    // A prop is let go of quickly (its stream carries it on), unless Equip may be about to sheathe it: the owner shows a
    // slot this hand reaches holding a weapon the stand-in's slot does not have yet (EquipSync's stale-sheathe re-plan
    // needs the pose settled first). Then it waits as long as any other weapon.
    f.heldIsProp = sh.held && byActor_.count(sh.held) && !env_.mayBeSheathe(e, h);
    for (const auto& kv : pending_)
        if (PropOwnerEntity(kv.first) == e && PropHand(kv.first) == h) { f.dropPending = true; break; }
    if (!f.holding && f.havePose && f.poseClass != sync::kHandEmpty && f.poseClass != sync::kHandUnknown) {
        const double age = nowMs - pose.sinceMs;   // only between the two graces does the answer change anything
        if (age >= sync::kAttachGraceMs && age < sync::kDrawGraceMs) f.mayBeDraw = env_.mayBeDraw(e, f.poseClass);
    }
    const sync::HandAct act = sh.match.Step(f, nowMs);
    if (act == sync::HandAct::None && SwapToNamed(e, standIn, h, sh, pose, f.havePose, nowMs)) {
        cur = HandsOf(standIn);
        ForgetHeld(e, standIn);
        return;
    }
    if (sh.leaseLetGoId && (!f.havePose || pose.sinceMs != sh.leaseLetGoPoseMs)) sh.leaseLetGoId = 0;
    if (act == sync::HandAct::None) return;
    if (pose.sinceMs != sh.episodeMs) { sh.episodeMs = pose.sinceMs; sh.backoffMs = kRetryMs; sh.retryMs = 0; }
    if (nowMs < sh.retryMs) return;
    UObject* replacement = nullptr;
    if (act == sync::HandAct::Attach && sh.leaseLetGoId) {
        const uint64_t id = g_weaponPropId ? pose.objectId : 0;
        const bool ownerHolds = ValidObjectId(id) && view_.Level(id) == LeaseLevel::Hold && view_.Streamer(id) == OwnerSlotOf(e);
        replacement = ownerHolds ? ActorOf(id) : nullptr;
        const auto named = sync::DecideIdAttach(id, replacement && IdOf(replacement) == id, replacement != nullptr,
                                                replacement && ClassHashOf(replacement) == pose.classHash,
                                                replacement && !ObjectField(replacement, 0));
        if (!sync::MayTakeAfterDrop(sh.leaseLetGoId, id, ownerHolds, named, pose.sampleMs != sh.leaseLetGoSampleMs)) return;
    }
    sh.retryMs = nowMs + sh.backoffMs;   // also after a success: a hand that keeps undoing it is not redone every frame
    sh.backoffMs = std::min(sh.backoffMs * 2, kRetryMaxMs);
    if (act == sync::HandAct::Attach) {
        if (env_.deadBones(e) & (1u << (h == 0 ? sync::kBoneHandR : sync::kBoneHandL))) return;   // that hand is cut off here
        if (replacement) {
            if (!TakeLoose(e, standIn, h, replacement)) { ++n_.attachMiss; return; }
            HSM_LOG("props: stand-in of e%u hand %d took %016llx after the late release of %016llx", e, h,
                    static_cast<unsigned long long>(pose.objectId), static_cast<unsigned long long>(sh.leaseLetGoId));
            sh.leaseLetGoId = 0;
            ++n_.byId;
        } else if (!Attach(e, standIn, h, pose, nowMs)) { ++n_.attachMiss; return; }
        ++n_.attached;
        if (env_.handsChanged) env_.handsChanged(e);
    } else {
        UObject* w = sh.held;
        const DropResult r = DropFromHands(standIn, h, w, ObjectName(w));
        if (r == DropResult::Dropped) {
            if (++n_.matchReleased <= kLogFirst)
                HSM_LOG("props: stand-in of e%u let go of %s from hand %d: the owner's pose no longer shows it there", e,
                        ObjectName(w).c_str(), h);
            LetLoose(e, h, w, nowMs);
            if (env_.handsChanged) env_.handsChanged(e);
        }
    }
    cur = HandsOf(standIn);
    ForgetHeld(e, standIn);
}

// Rev 52 (feat/weapon-prop-id): the hand holds a copy of the pose's class, but the pose names another weapon by id, and that one is
// here and free (sync::SwapToNamed): an earlier class pick took the wrong copy (two lay together), or the named weapon's announce
// reached this machine after the pick (a late join). The copy in hand is let go of as any released weapon, the named one taken.
bool ObjectSync::SwapToNamed(uint8_t e, UObject* standIn, int h, StandInHand& sh, const StandIns::PoseHandView& pose, bool havePose, double nowMs) {
    if (!g_weaponPropId || !havePose || !pose.objectId || !sh.held || nowMs - sh.swapMs < kSwapMinMs) return false;
    UObject* named = ValidObjectId(pose.objectId) ? ActorOf(pose.objectId) : nullptr;
    if (named == sh.held) return false;
    const sync::IdAttach ia = sync::DecideIdAttach(pose.objectId, ValidObjectId(pose.objectId), named != nullptr,
                                                   named && ClassHashOf(named) == pose.classHash, named && !ObjectField(named, 0));
    if (!sync::SwapToNamed(true, sh.heldClass, pose.classHash, named == sh.held, ia)) return false;
    if (env_.deadBones(e) & (1u << (h == 0 ? sync::kBoneHandR : sync::kBoneHandL))) return false;   // that hand is cut off here
    sh.swapMs = nowMs;
    UObject* w = sh.held;
    const std::string was = ObjectName(w);
    if (DropFromHands(standIn, h, w, was) != DropResult::Dropped) {
        HSM_LOG("props: stand-in of e%u hand %d: could not let go of %s to take the weapon its owner holds (id %016llx)", e, h, was.c_str(),
                (unsigned long long)pose.objectId);
        return false;
    }
    LetLoose(e, h, w, nowMs);
    const bool ok = TakeIntoHand(standIn, h, named);
    if (ok) ++n_.swappedToId;
    HSM_LOG("props: stand-in of e%u hand %d: %s %s for %s, the weapon its owner holds (id %016llx)%s", e, h, ok ? "swapped" : "let go of", was.c_str(),
            ObjectName(named).c_str(), (unsigned long long)pose.objectId, ok ? "" : "; taking it failed, the hand retries");
    if (env_.handsChanged) env_.handsChanged(e);
    return true;
}

// A weapon left the stand-in's hand by itself. While the owner's pose still shows its class in that hand, the hand takes
// it back (at most every sync::kReattachMinMs, never a cut-off hand); otherwise it falls like a dropped weapon.
void ObjectSync::SelfDropped(uint8_t e, UObject* standIn, int h, StandInHand& sh, std::array<UObject*, 2>& cur, double nowMs) {
    UObject* w = sh.held;
    // The first of every stand-in hand is logged, with how long after its binding (test 5: the respawn's empty hand).
    const bool firstOfHand = !sh.selfDropLogged;
    sh.selfDropLogged = true;
    const bool first = ++n_.selfDrops <= kLogFirst || firstOfHand;
    if (firstOfHand)
        HSM_LOG("props: stand-in of e%u: first weapon to leave hand %d by itself, %.0f ms after the stand-in was bound", e, h,
                nowMs - standInHands_[e].boundMs);
    StandIns::PoseHandView pose;
    const bool shown = sh.heldClass != 0 && standIns_->PoseHandInfo(e, h, pose) && pose.classHash == sh.heldClass;
    const bool handDead = env_.deadBones(e) & (1u << (h == 0 ? sync::kBoneHandR : sync::kBoneHandL));
    if (shown && !cur[size_t(h)] && !handDead && nowMs - sh.reattachMs >= sync::kReattachMinMs) {
        sh.reattachMs = nowMs;
        if (TakeIntoHand(standIn, h, w)) {
            ++n_.reattached;
            if (first) HSM_LOG("props: stand-in of e%u dropped %s from hand %d by itself; taken back", e, ObjectName(w).c_str(), h);
            cur = HandsOf(standIn);
            return;
        }
    }
    if (first)
        HSM_LOG("props: stand-in of e%u dropped %s from hand %d by itself; %s", e, ObjectName(w).c_str(), h,
                shown ? "not taken back: it falls" : "the owner no longer shows it there: it falls");
    LetLoose(e, h, w, nowMs);
}

// Whether the stand-in's hand is torn off: the game's Set Up Right/Left Hand Weapon then attaches nothing (Willie_BP.cpp:9180
// / :8544, "if (!Hand R/L Torn Off)"), so a weapon refused there is the game's answer. Logged for the first few, then silent.
bool ObjectSync::HandTornOff(UObject* standIn, int h) {
    bool torn = false;
    GetBool(standIn, h == 0 ? "Hand R Torn Off" : "Hand L Torn Off", torn);
    static uint64_t logged = 0;
    if (torn && ++logged <= kLogFirst)
        HSM_LOG("props: %s hand %d is torn off: it takes no weapon (the game attaches nothing to a missing hand)", ObjectName(standIn).c_str(), h);
    return torn;
}

// "Set Up Right/Left Hand Weapon" with that weapon, as the game's own pick-up does (Willie_BP.cpp:17357): the hand grips
// it and the grip constraint pulls it in; the rig drives it from the next pose on. 26568321 no longer switches the weapon's
// physics around the attach (the old SetSimulatePhysics(false) ... (true), Willie_BP_C__Set_Up_Right_Hand_Weapon.diff), so a
// copy the mod froze (a held prop, adapter.cpp's thaw) is switched on here first; "Don't Save" keeps the stand-in's own
// passport out of it (:8714 / :9372).
bool ObjectSync::TakeIntoHand(UObject* standIn, int h, UObject* weapon) {
    if (HandTornOff(standIn, h)) return false;
    Call rc(weapon, "K2_GetRootComponent");
    EnableSimulation(rc.invoke() ? rc.get<UObject*>("ReturnValue") : nullptr);
    bool ok = false;
    if (h == 0) {
        Call c(standIn, "Set Up Right Hand Weapon");
        c.set<UObject*>("Weapon R", weapon);
        ok = c.valid() && c.invoke();
    } else {
        Call c(standIn, "Set Up Left Hand Weapon");
        c.set<UObject*>("Weapon L", weapon);
        ok = c.valid() && c.invoke();
    }
    return ok && ObjectField(standIn, h == 0 ? 1 : 2) == weapon && Adapter::WeaponHeldBy(weapon, standIn);
}

// The owner picked a weapon up: the loose weapon of that class nearest the owner's (sync::PickAttach) goes into the
// stand-in's hand. Loose: an empty "Parent Actors" (held and sheathed weapons list their fighter), not a body weapon, not being destroyed.
bool ObjectSync::Attach(uint8_t e, UObject* standIn, int h, const StandIns::PoseHandView& pose, double nowMs) {
    // #3910, the crossbow. Its Spawn gave it (sync::GiftBook): the stand-in builds the copy now, whatever lies loose here (a
    // last life's copy, a copy another machine streamed). Waiting for "no copy of the class anywhere" left the first
    // crossbow replay with no crossbow to act on, and a stale copy taken from 600 uu away was let go again by its lease.
    if (gift_.Due(e, pose.classHash, nowMs) && WeaponClassByHash(pose.classHash, nowMs)) {
        const double sinceSpawnMs = gift_.AgeMs(e, nowMs);
        if (SpawnIntoHand(e, standIn, h, pose.classHash)) {
            gift_.Done(e);
            if (++n_.giftCopies <= kLogFirst * 4)
                HSM_LOG("props: stand-in of e%u hand %d: the crossbow its Spawn gave got its own copy %.0f ms after the Spawn (pose %.0f ms old); no loose crossbow was looked for",
                        e, h, sinceSpawnMs, nowMs - pose.sinceMs);
            return true;
        }
    }
    // #3910: the owner moved the class from the other hand (the string is pulled with the left): that hand's copy goes
    // over, a second one is not built (the first was let go as a dropped weapon, streamed, and picked up by the others).
    if (ValidEntity(e)) {
        const int o = 1 - h;
        StandInHand& oh = standInHands_[e].hand[size_t(o)];
        StandIns::PoseHandView other;
        if (oh.held && standIns_->PoseHandInfo(e, o, other) &&
            sync::MoveHeldCopy(pose.classHash, true, oh.heldClass, byActor_.count(oh.held) != 0, other.classHash)) {
            UObject* w = oh.held;
            const std::string name = ObjectName(w);
            if (HandTornOff(standIn, h)) return false;
            bool moved = false;
            if (DropFromHands(standIn, o, w, name) == DropResult::Dropped) {
                moved = TakeIntoHand(standIn, h, w);
                if (!moved) LetLoose(e, o, w, nowMs);
            }
            ForgetHeld(e, standIn);
            if (moved && ++n_.copiesMoved <= kLogFirst * 4)
                HSM_LOG("props: stand-in of e%u moved %s from hand %d to hand %d: the owner's pose moved the class over; no second copy built", e,
                        name.c_str(), o, h);
            if (!moved) HSM_LOG("props: stand-in of e%u could not move %s from hand %d to hand %d", e, name.c_str(), o, h);
            return moved;
        }
    }
    // Rev 52: the pose names the weapon by object id. The actor under that id here, when it is free and of the pose's class, is
    // the owner's weapon exactly; any other answer falls back to the class pick below, with the reason logged (rate limited).
    if (g_weaponPropId && pose.objectId) {
        UObject* a = ValidObjectId(pose.objectId) ? ActorOf(pose.objectId) : nullptr;
        const bool free = a && !ObjectField(a, 0);
        const sync::IdAttach ia = sync::DecideIdAttach(pose.objectId, ValidObjectId(pose.objectId), a != nullptr,
                                                       a && ClassHashOf(a) == pose.classHash, free);
        StandInHand scratchId;
        StandInHand& ih = ValidEntity(e) ? standInHands_[e].hand[size_t(h)] : scratchId;
        if (ia == sync::IdAttach::Take) {
            ++n_.byId;
            HSM_LOG("props: stand-in of e%u hand %d: weapon by id %016llx (class %08x), %s", e, h, (unsigned long long)pose.objectId, pose.classHash,
                    ObjectName(a).c_str());
            return TakeLoose(e, standIn, h, a);
        } else if (++n_.idFallback, nowMs - ih.pickLogMs >= kPickLogMs) {
            ih.pickLogMs = nowMs;
            HSM_LOG("props: stand-in of e%u hand %d: id %016llx (class %08x) not used, %s; picking by class", e, h, (unsigned long long)pose.objectId, pose.classHash,
                    ia == sync::IdAttach::NoActor ? "no such actor here" : ia == sync::IdAttach::WrongClass ? "that actor is of another class" : "that actor is held");
        }
    }
    if (nowMs - weaponsMs_ >= kWeaponsRefreshMs) {
        weaponsMs_ = nowMs;
        weapons_.clear();
        for (UObject* w : adapter_->WeaponActors())
            if (!adapter_->IsBodyWeapon(w)) weapons_.push_back(Candidate{w, ObjectIndex(w), ClassHashOf(w)});
    }
    std::vector<sync::LooseWeapon> loose;
    std::vector<UObject*> actors;
    // cls 0: not known yet, read once the actor is known to be live
    auto consider = [&](UObject* a, int32_t index, uint32_t cls) {
        if (!a || (cls && cls != pose.classHash) || std::find(actors.begin(), actors.end(), a) != actors.end()) return;
        if (!adapter_->StillValid(a, index) || (!cls && ClassHashOf(a) != pose.classHash) || ObjectField(a, 0)) return;
        const FVector at = adapter_->ActorLocation(a);
        loose.push_back(sync::LooseWeapon{sync::V3{at.x, at.y, at.z}, pose.classHash});
        actors.push_back(a);
    };
    for (const Loose& l : loose_) consider(l.actor, l.index, 0);
    for (const auto& kv : props_) consider(kv.second.actor, kv.second.index, 0);
    for (const Candidate& c : weapons_) consider(c.actor, c.index, c.classHash);
    // A level object that was at rest when the census walked (not a census prop, not a weapon): the owner may have
    // picked it up, and this machine's copy of it still lies there (0.8.0-pre7, #88 "holding an invisible rock").
    for (const Candidate& c : idle_) consider(c.actor, c.index, c.classHash);
    int pick = -1;
    bool spawnRefused = false;   // weapon_refused_spawn: the guard's refusal has held for kRefusedSpawnMs
    bool refused = false;   // the guard refused an ambiguous pick: waits, and says so (the hand-spawn below is not for it)
    if (g_weaponPickGuard) {
        const sync::GuardedPick gp = sync::PickGuarded(loose, pose.classHash, pose.pos, pose.firstPos);
        pick = gp.index;
        StandInHand scratch;   // an entity out of range keeps no log clock
        StandInHand& sh = ValidEntity(e) ? standInHands_[e].hand[size_t(h)] : scratch;
        if (pick >= 0 && gp.why == sync::PickWhy::FarOnly)
            HSM_LOG("props: stand-in of e%u hand %d: pick class %08x: %.0f uu away, the only copy of its class within %.0f uu (drifted), %zu loose of the class", e, h,
                    pose.classHash, gp.distUu, sync::kAttachFarRadiusUu, loose.size());
        else if (pick >= 0)
            HSM_LOG("props: stand-in of e%u hand %d: pick class %08x: %.0f uu away, %d within %.0f uu, %zu loose of the class", e, h, pose.classHash,
                    gp.distUu, gp.inRange, sync::kAttachRadiusUu, loose.size());
        else if (gp.why == sync::PickWhy::AmbiguousNear || gp.why == sync::PickWhy::AmbiguousFar) {
            refused = true;
            spawnRefused = g_weaponRefusedSpawn && sync::SpawnAfterRefusal(gp.why, nowMs - pose.sinceMs);
            if (sync::TakeNearTie(gp.why, nowMs - pose.sinceMs)) {
                refused = false;
                pick = gp.nearest;
                HSM_LOG("props: stand-in of e%u hand %d: %d alike of class %08x lie together; took the nearest (%.0f uu)", e, h, gp.inRange, pose.classHash, gp.distUu);
            } else if (nowMs - sh.pickLogMs >= kPickLogMs) {
                sh.pickLogMs = nowMs;
                HSM_LOG("props: stand-in of e%u hand %d: pick refused, class %08x: %d copies within %.0f uu, nearest %.0f uu, %s; waits", e, h, pose.classHash,
                        gp.inRange, gp.why == sync::PickWhy::AmbiguousNear ? sync::kAttachRadiusUu : sync::kAttachFarRadiusUu, gp.distUu,
                        gp.why == sync::PickWhy::AmbiguousNear ? "the two nearest are too close to tell apart" : "none is near enough to be the owner's alone");
            }
        } else if (gp.why == sync::PickWhy::None && !loose.empty())   // every copy lies farther off
            spawnRefused = g_weaponRefusedSpawn && sync::SpawnAfterRefusal(gp.why, nowMs - pose.sinceMs);
    } else {
        pick = sync::PickAttach(loose, pose.classHash, pose.pos, pose.firstPos);
        if (pick < 0 && (pick = sync::PickAttachFar(loose, pose.classHash, pose.pos, pose.firstPos)) >= 0)
            HSM_LOG("props: stand-in of e%u hand %d: the owner's weapon matched one of its class within %.0f uu here (drifted)", e, h,
                    sync::kAttachFarRadiusUu);
    }
    // No copy of that class lies anywhere here (a prop the levels disagree on, a weapon this machine never spawned): once
    // the pose has shown it long enough that it is no round-start loadout still on its way, the hand gets one of its own.
    if (pick < 0 && !refused && loose.empty() && nowMs - pose.sinceMs >= kSpawnAfterMs && WeaponClassByHash(pose.classHash, nowMs))
        return SpawnIntoHand(e, standIn, h, pose.classHash);
    if (spawnRefused && WeaponClassByHash(pose.classHash, nowMs)) {
        HSM_LOG("props: stand-in of e%u hand %d: pick of class %08x refused for %.0f ms (no copy near the owner's weapon, %zu loose of the class); it gets one of its own",
                e, h, pose.classHash, nowMs - pose.sinceMs, loose.size());
        return SpawnIntoHand(e, standIn, h, pose.classHash);
    }
    if (pick < 0) {
        if (!refused && n_.attachMiss < kLogFirst)
            HSM_LOG("props: stand-in of e%u hand %d: no loose weapon of the owner's class %s within %.0f uu here (%zu of that class loose)",
                    e, h, classNames_.Describe(pose.classHash).c_str(), sync::kAttachRadiusUu, loose.size());
        return false;
    }
    return TakeLoose(e, standIn, h, actors[size_t(pick)]);
}

bool ObjectSync::TakeLoose(uint8_t e, UObject* standIn, int h, UObject* w) {
    if (!TakeIntoHand(standIn, h, w)) {
        if (HandTornOff(standIn, h)) return false;   // the game's answer for a missing hand, said by HandTornOff
        HSM_LOG("props: stand-in of e%u did not take %s into hand %d", e, ObjectName(w).c_str(), h);
        return false;
    }
    loose_.erase(std::remove_if(loose_.begin(), loose_.end(), [&](const Loose& l) { return l.actor == w; }), loose_.end());
    if (n_.attached < kLogFirst)
        HSM_LOG("props: stand-in of e%u took %s%s into hand %d: the owner's pose shows it picked one up", e, ObjectName(w).c_str(),
                byActor_.count(w) ? " (a prop)" : "", h);
    return true;
}

// Every loaded weapon class has a default object, so a walk over the object array's default objects finds them all
// (ue::IsDefaultObject, then the class chain; no names are made but the weapon classes'). Walked again on a miss at most
// every kClassWalkMs; an entry whose slot no longer holds its class (a level change unloaded it) counts as a miss.
UClass* ObjectSync::WeaponClassByHash(uint32_t classHash, double nowMs) {
    auto known = weaponClasses_.find(classHash);
    if (known != weaponClasses_.end() && ObjectAt(known->second.second) == reinterpret_cast<UObject*>(known->second.first))
        return known->second.first;
    if (nowMs - weaponClassesMs_ < kClassWalkMs) return nullptr;
    weaponClassesMs_ = nowMs;
    weaponClasses_.clear();
    UClass* base = FindClass("ModularWeaponBP_C");
    if (!base) return nullptr;
    for (int32_t i = 0, n = ObjectCount(); i < n; ++i) {
        UObject* o = ObjectAt(i);
        if (!o || !IsDefaultObject(o)) continue;
        UClass* c = ClassOf(o);
        if (c == base || !IsChildOf(c, base)) continue;   // the bare base has no look of its own (its passport gives it one)
        const std::string cname = ObjectName(reinterpret_cast<UObject*>(c));
        classNames_.Note(cname);
        weaponClasses_[sync::WeaponClassHash(cname.c_str())] = {c, ObjectIndex(reinterpret_cast<UObject*>(c))};
    }
    known = weaponClasses_.find(classHash);
    return known != weaponClasses_.end() ? known->second.first : nullptr;
}

// The game's own spawn: "Set Up Right/Left Hand Weapon" with no weapon and a class spawns one of that class at the hand's
// socket, gives it the Weapon Passport and takes it into the hand (Willie_BP.cpp:6044). The weapon's BeginPlay takes its blade,
// guard, grip and pommel from that passport and stops at one without a grip (ModularWeaponBP.cpp:1239), so an empty one leaves
// nothing to see: the passport of another weapon of this class here is given, when there is one.
bool ObjectSync::SpawnIntoHand(uint8_t e, UObject* standIn, int h, uint32_t classHash) {
    UClass* cls = weaponClasses_.count(classHash) ? weaponClasses_[classHash].first : nullptr;
    bool ok = false;
    UObject* model = nullptr;
    if (cls) {
        // A torn-off hand takes nothing (Willie_BP.cpp:9180 / :8544); the weapon the game spawns is born simulating, nothing
        // of the mod's has frozen it, so no EnableSimulation here (unlike TakeIntoHand).
        if (HandTornOff(standIn, h)) return false;
        Call c(standIn, h == 0 ? "Set Up Right Hand Weapon" : "Set Up Left Hand Weapon");
        c.set<UClass*>("Weapon Class", cls);
        FProperty* passport = FindProperty(cls, "Weapon Passport");
        for (UObject* o : adapter_->WeaponActors()) {
            if (ClassHashOf(o) != classHash || !GripOf(o)) continue;
            model = o;
            break;
        }
        if (model && passport) c.setFrom(h == 0 ? "Str Weapon Passport" : "Weapon Passport", reinterpret_cast<uint8_t*>(model) + PropertyOffset(passport));
        ok = c.valid() && c.invoke();
    }
    UObject* w = ok ? ObjectField(standIn, h == 0 ? 1 : 2) : nullptr;
    ok = w && ClassHashOf(w) == classHash && Adapter::WeaponHeldBy(w, standIn);
    if (!ok) {
        if (++n_.spawnFailed <= kLogFirst) HSM_LOG("props: stand-in of e%u hand %d: spawning its own %s failed", e, h,
                                                    cls ? ObjectName(reinterpret_cast<UObject*>(cls)).c_str() : "weapon");
        return false;
    }
    if (++n_.spawned <= kLogFirst)
        HSM_LOG("props: stand-in of e%u hand %d: no %s lies here, so it got one of its own (%s), %s%s; grip %s", e, h,
                ObjectName(reinterpret_cast<UObject*>(cls)).c_str(), ObjectName(w).c_str(), model ? "with the passport of " : "with no passport",
                model ? ObjectName(model).c_str() : "", GripOf(w) ? "there" : "MISSING: nothing to see");
    return true;
}

// A weapon a stand-in let go of here: it falls and lands (RestorePhysics, re-asserted for kRestoreTicks). A prop goes
// back to its stream; any other weapon waits in loose_ for a drop of that hand to be heard of (Adopt).
void ObjectSync::LetLoose(uint8_t e, int h, UObject* w, double nowMs) {
    if (auto known = byActor_.find(w); known != byActor_.end()) {
        if (auto p = props_.find(known->second); p != props_.end()) {
            p->second.restoreTicks = kRestoreTicks;
            RestorePhysics(p->second.actor, p->second.root, p->second.rootIndex);
            p->second.dirty = view_.Find(known->second) != nullptr;
        }
        return;
    }
    Call rc(w, "K2_GetRootComponent");
    UObject* root = rc.invoke() ? rc.get<UObject*>("ReturnValue") : nullptr;
    loose_.erase(std::remove_if(loose_.begin(), loose_.end(), [&](const Loose& l) { return l.actor == w; }), loose_.end());
    Loose l;
    l.actor = w;
    l.index = ObjectIndex(w);
    l.root = root;
    l.rootIndex = root ? ObjectIndex(root) : -1;
    l.entity = e;
    l.hand = h;
    l.classHash = ClassHashOf(w);
    l.atMs = nowMs;
    l.restoreTicks = kRestoreTicks;
    RestorePhysics(l.actor, l.root, l.rootIndex);
    loose_.push_back(l);
}

void ObjectSync::TickLoose(double nowMs) {
    for (auto it = loose_.begin(); it != loose_.end();) {
        Loose& l = *it;
        if (!adapter_->StillValid(l.actor, l.index) || nowMs - l.atMs >= kLooseKeepMs || byActor_.count(l.actor) || ObjectField(l.actor, 0)) {
            it = loose_.erase(it);   // gone, too old to be a drop on its way, a prop now, or held again
            continue;
        }
        if (l.restoreTicks > 0) { --l.restoreTicks; RestorePhysics(l.actor, l.root, l.rootIndex); }
        ++it;
    }
}

// A drop whose copy the stand-in here let go of already. With a witness, that weapon if it is loose; without, the one
// let go of from that hand most recently before the drop was heard (and still loose), if it is of the class the
// owner's pose showed in that hand before it changed (a weapon this stand-in let go of earlier is not some other weapon
// the owner dropped since).
bool ObjectSync::Adopt(uint64_t propId, uint8_t owner, int hand, const PendingDrop& d, double nowMs) {
    const bool witnessed = d.witness != nullptr;
    StandIns::PoseHandView pose;
    if (!witnessed && !standIns_->PoseHandInfo(owner, hand, pose)) return false;
    auto best = loose_.end();
    for (auto it = loose_.begin(); it != loose_.end(); ++it)
        if (it->entity == owner && (witnessed || it->hand == hand) && nowMs - it->atMs < kLooseKeepMs &&
            sync::AdoptCandidate(witnessed, it->actor == d.witness && it->index == d.witnessIndex, it->atMs, d.heardMs) &&
            (best == loose_.end() || it->atMs > best->atMs))
            best = it;
    if (best == loose_.end()) return false;
    if (!witnessed && (best->classHash == 0 || best->classHash != pose.prevClassHash || best->classHash == pose.classHash))
        return false;
    if (!adapter_->StillValid(best->actor, best->index) || ObjectField(best->actor, 0)) return false;
    UObject* w = best->actor;
    const int restoreTicks = best->restoreTicks;
    Prop* p = Track(propId, w);
    if (!p) return false;
    loose_.erase(best);
    p->restoreTicks = restoreTicks;
    p->dirty = view_.Find(propId) != nullptr;
    if (++n_.adopted <= kLogFirst)
        HSM_LOG("props: drop %016llx (entity %u, hand %d) is %s, which the stand-in here had let go of already",
                static_cast<unsigned long long>(propId), owner, hand, ObjectName(w).c_str());
    return true;
}

}  // namespace hsm::game
