// The actor class a fighter of a format is spawned as (the look half of the stand-in's shape, #561, #298). The Zombies
// format's bots are the game's zombie Willie (Willie_BP_Zombie_C, a child of Willie_BP_C with the rotten look baked
// into its component templates and no new variables), so a stand-in spawned as it is pose-sync-safe; everything else
// is the stock class. Infection's infected players are zombies too (pre24 tester feedback): their next body is one.
// The host decides and says so in Spawn.flags kSpawnZombie (rev 38), so a client never guesses from a MatchInfo that
// may not have arrived yet (Abyss clients saw human bots).
#pragma once

namespace hsm {

inline const char* FighterClassFor(bool zombiesFormat, bool botTeam, bool infectedPlayer = false) {
    return ((zombiesFormat && botTeam) || infectedPlayer) ? "Willie_BP_Zombie_C" : "Willie_BP_C";
}
inline bool IsZombieClass(const char* cls) {
    const char* z = "Willie_BP_Zombie_C";
    for (; *cls && *cls == *z; ++cls, ++z) {}
    return *cls == 0 && *z == 0;
}
// A player's class Body row (#3780; match/hsm_class.h ClassBody as its number: 1 Zombie, 2 Skeleton), which only an Unrestricted
// lobby honours (BodyInLobby). The format's own zombies stay zombies. The skeleton is the game's Willie_BP_Skeletron_C, a child of
// Willie_BP_C like the zombie: Skeletron set, no head mesh and no hair (Willie_BP_Skeletron.cpp), so it is pose-sync-safe too.
inline const char* FighterClassWithBody(const char* cls, int body) {
    if (cls && IsZombieClass(cls)) return cls;
    return body == 1 ? "Willie_BP_Zombie_C" : body == 2 ? "Willie_BP_Skeletron_C" : cls;
}
// Where the game keeps each body's class, for a level that has not loaded it yet (an arena map has no zombie or skeleton).
inline const char* FighterClassPath(const char* cls) {
    if (!cls) return nullptr;
    if (IsZombieClass(cls)) return "/Game/Character/Blueprints/Willie_BP_Zombie.Willie_BP_Zombie_C";
    const char* s = "Willie_BP_Skeletron_C"; const char* c = cls;
    for (; *c && *c == *s; ++c, ++s) {}
    return *c == 0 && *s == 0 ? "/Game/Character/Blueprints/Willie_BP_Skeletron.Willie_BP_Skeletron_C" : nullptr;
}

}  // namespace hsm
