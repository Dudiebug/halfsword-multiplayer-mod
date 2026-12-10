// The UI_HUD that the mod's overlay widgets (the match HUD, the notices, the chat, the build card, the pause panel) sit on.
// The game swaps UI_HUD on a respawn or a new round: the old one leaves the screen but lives until garbage collection
// (about a minute), and every widget made on it went with it. So each overlay finds the HUD once a second, follows it to
// the one on screen, and builds its widgets again when it changes. One helper does that for all of them. Game thread only.
#pragma once
#include "ue/engine.h"
#include <cstdint>

namespace hsm::ui {

class HudHost {
public:
    // `name` is the overlay's name in the log line written when the game swaps the HUD ("hud", "chat", ...).
    explicit HudHost(const char* name) : name_(name) {}

    enum class Step : uint8_t {
        None,      // there is no UI_HUD to sit on (yet)
        Same,      // sitting on the same one as the last call
        Changed,   // a different one from the last call, or none now where there was one: what the caller built on the old one is gone
    };

    // One call per tick. `wanted`: the overlay is wanted now, so a UI_HUD may be looked for (the scan walks the object table, so
    // it runs at most once a second, and not at all while nothing needs it). `built`: the overlay's widgets stand on Obj(); only
    // then is it asked whether the game moved on to another UI_HUD. `liveEveryMs`: how often that is asked.
    // On Changed the caller drops its widgets (they are on a dead tree or not made) and builds again on Obj() if there is one.
    // `tavern`: the Progression Tavern has no UI_HUD, so when none is on screen the Tavern's own screen (UI_Hub_Tavern_C, or
    // UI_CharacterCreation_C on a first visit) is used instead. A UI_HUD always wins.
    Step Follow(bool wanted, bool built, uint32_t liveEveryMs = 1000, bool tavern = false);
    // The held widget is a Tavern screen, not a UI_HUD (its root may not be a CanvasPanel).
    bool OnTavernScreen() const;

    ue::UObject* Obj() const { return obj_; }
    int32_t Index() const { return index_; }
    // The held UI_HUD is still the live object in its slot.
    bool Alive() const { return obj_ && ue::ObjectAt(index_) == obj_; }

private:
    const char* name_;
    ue::UClass* cls_ = nullptr;
    ue::UClass* tavernCls_[2] = {};   // UI_Hub_Tavern_C, UI_CharacterCreation_C: found when first asked for
    ue::UObject* obj_ = nullptr;
    int32_t index_ = -1;
    uint64_t nextScan_ = 0, nextLive_ = 0;
    uint32_t seenSwaps_ = 0;   // the swaps (by any overlay) this one has looked for itself
};

}  // namespace hsm::ui
