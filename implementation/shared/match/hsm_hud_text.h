// Match HUD text, built from the wire MatchInfo so host and clients show the same thing. Game-independent.
#pragma once
#include "hsm_protocol.h"
#include "match/hsm_crypts.h"
#include "match/hsm_match.h"
#include <algorithm>
#include <cctype>
#include <string>

namespace hsm {

// The sides' names in a match of format `f`: Infection's two are Survivors and Infected, the rest are the colours.
inline std::string TeamName(Format f, int team) {
    if (IsInfection(f)) return team == kSurvivorTeam ? "SURVIVORS" : team == kInfectedTeam ? "INFECTED" : "-";
    return TeamName(team);
}

inline std::string NameOf(const MatchInfo& m, uint8_t entity) {
    for (const FighterEntry& f : m.fighters) if (f.entity == entity && !f.name.empty()) return f.name;
    return "#" + std::to_string(entity);
}

// A Tournament place: its fighter's name, or "open place" for a leaver's seat a newcomer can still take (#1429).
inline std::string PlaceName(const MatchInfo& m, uint8_t entity) {
    for (const FighterEntry& f : m.fighters) if (f.entity == entity) return NameOf(m, entity);
    return "open place";
}

inline int ScoreOf(const MatchInfo& m, int key) {
    for (const ScoreEntry& s : m.scores) if (s.key == key) return s.score;
    return 0;
}

// Who took the round, for the gap: a team round names the team of the survivor in roundWinner ("your team" when it is ours),
// else the fighter ("you").
inline std::string RoundTaker(const MatchInfo& m, uint8_t myEntity) {
    if (IsTeamRound(Format(m.format))) {
        int8_t won = kNoTeam, mine = kNoTeam;
        for (const FighterEntry& e : m.fighters) { if (e.entity == m.roundWinner) won = e.team; if (e.entity == myEntity) mine = e.team; }
        return won != kNoTeam && won == mine ? "your team" : TeamName(won);
    }
    return m.roundWinner == myEntity ? "you" : NameOf(m, m.roundWinner);
}

// ---------------------------------------------------------------- Tournament and Pit Bridge Duels, from the wire
// What a machine is in the fight: fighting (in the pairing now or next), waiting its turn on the bench, or out (knocked out of the
// bracket, or not in this tournament: a late joiner). Pit Bridge Duels have no Out.
enum class QueueRole : uint8_t { None, Fighting, Waiting, Out };

// The two fighting (the bracket's current game, the queue's front two); false when there is none.
inline bool QueuePair(const MatchInfo& m, uint8_t& a, uint8_t& b) {
    a = b = 0;
    if (m.format == uint8_t(Format::Tournament)) {
        Bracket br; Bracket::Game g;
        if (!br.Restore(m.queueOrder, m.bracketWinners) || !br.Current(g)) return false;
        a = g.a; b = g.b;
        return true;
    }
    if (m.format == uint8_t(Format::PitBridgeDuel) && m.queueOrder.size() >= 2) { a = m.queueOrder[0]; b = m.queueOrder[1]; return true; }
    return false;
}
inline QueueRole RoleInQueue(const MatchInfo& m, uint8_t e) {
    if (!IsQueueFormat(Format(m.format))) return QueueRole::None;
    if (m.format == uint8_t(Format::Tournament)) {
        Bracket br;
        if (!br.Restore(m.queueOrder, m.bracketWinners) || !br.InRunning(e)) return QueueRole::Out;
    }
    uint8_t a, b;
    return QueuePair(m, a, b) && (e == a || e == b) ? QueueRole::Fighting : QueueRole::Waiting;
}

// The stage the fight is in, "Quarter-final 2/4" (the number among the games played that round, left out when there is one), or
// "Fight 7" in the Pit. Empty when the bracket is decided.
inline std::string QueueStage(const MatchInfo& m) {
    if (m.format == uint8_t(Format::PitBridgeDuel)) return "Fight " + std::to_string(m.round);
    Bracket br; Bracket::Game g;
    if (!br.Restore(m.queueOrder, m.bracketWinners) || !br.Current(g)) return {};
    std::string s = br.StageName(g.round);
    if (br.PlayedGames(g.round) > 1) s += " " + std::to_string(br.GameNumber(g.round, g.index)) + "/" + std::to_string(br.PlayedGames(g.round));
    return s;
}
inline bool QueueFinal(const MatchInfo& m) {
    Bracket br; Bracket::Game g;
    return m.format == uint8_t(Format::Tournament) && br.Restore(m.queueOrder, m.bracketWinners) && br.Current(g) && g.round == br.Rounds() - 1;
}

// The line under the score strip. Tournament: "Quarter-final 2/4: Ann vs Bo - first to 2 (1-0)   Next: Cy vs Di". Pit Bridge Duels:
// "Ann: 3 in a row   Ann vs Bo   Up next: Cy".
inline std::string QueueLine(const MatchInfo& m) {
    if (m.phase == uint8_t(MatchPhase::Idle) || m.phase == uint8_t(MatchPhase::Results)) return {};
    if (m.format == uint8_t(Format::PitBridgeDuel)) {
        if (m.queueOrder.size() < 2) return {};
        std::string s;
        if (m.streak) s = NameOf(m, m.queueOrder[0]) + ": " + std::to_string(m.streak) + " in a row   ";
        s += NameOf(m, m.queueOrder[0]) + " vs " + NameOf(m, m.queueOrder[1]);
        if (m.queueOrder.size() > 2) s += "   Up next: " + NameOf(m, m.queueOrder[2]);
        return s;
    }
    Bracket br; Bracket::Game g, next;
    if (m.format != uint8_t(Format::Tournament) || !br.Restore(m.queueOrder, m.bracketWinners) || !br.Current(g)) return {};
    std::string s = QueueStage(m) + ": " + NameOf(m, g.a) + " vs " + NameOf(m, g.b) + " - first to " + std::to_string(m.scoreLimit);
    if (m.fightWinsA || m.fightWinsB) s += " (" + std::to_string(m.fightWinsA) + "-" + std::to_string(m.fightWinsB) + ")";
    if (br.NextGame(next)) s += "   Next: " + PlaceName(m, next.a) + " vs " + PlaceName(m, next.b);
    return s;
}

inline std::string Seconds(uint32_t ms) { return std::to_string((ms + 999) / 1000); }

inline std::string Clock(uint32_t ms) {
    uint32_t s = ms / 1000;
    std::string sec = std::to_string(s % 60);
    return std::to_string(s / 60) + ":" + (sec.size() < 2 ? "0" : "") + sec;
}

inline std::string Upper(std::string s) { for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c))); return s; }

inline std::string TeamScores(const MatchInfo& m) {
    std::string s;
    for (int t = 0; t < TeamCount(Format(m.format), m.teams); ++t) s += (t ? "   " : "") + TeamName(Format(m.format), t) + " " + std::to_string(ScoreOf(m, t));
    return s;
}

// The line under the pill sits on a small panel, so it stays short: at most kInfoMaxChars characters (code points). A longer
// line loses whole parts from the end (the parts of a line are set apart by three spaces, so "Ann vs Bo   Next: Cy vs Di"
// keeps the pairing and drops what is next); a first part that is too long on its own is cut and ends in "...".
inline constexpr size_t kInfoMaxChars = 80;
inline size_t Utf8Chars(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}
inline std::string FitInfo(const std::string& line, size_t cap = kInfoMaxChars) {
    if (Utf8Chars(line) <= cap) return line;
    std::string out;
    size_t at = 0;
    while (at < line.size()) {
        size_t end = line.find("   ", at);
        if (end == std::string::npos) end = line.size();
        const std::string part = line.substr(at, end - at);
        at = end;
        while (at < line.size() && line[at] == ' ') ++at;                 // the gap between two parts
        if (part.empty()) continue;
        const std::string next = out.empty() ? part : out + "   " + part;
        if (Utf8Chars(next) <= cap) { out = next; continue; }
        if (out.empty()) {                                               // the key part alone is too long: cut it
            const size_t keep = cap > 3 ? cap - 3 : 0;
            size_t n = 0, cut = 0;
            while (cut < part.size() && (n < keep || (static_cast<unsigned char>(part[cut]) & 0xC0) == 0x80)) {
                if ((static_cast<unsigned char>(part[cut]) & 0xC0) != 0x80) ++n;
                ++cut;
            }
            out = part.substr(0, cut);
            while (!out.empty() && out.back() == ' ') out.pop_back();
            out += cap > 3 ? "..." : "";
        }
        break;
    }
    return out;
}

// The scoreboard's column heads and the line under it that says what DOWN and DEAD mean (the board's status column).
inline constexpr const char* kBoardHeadPlayer = "PLAYER";
inline constexpr const char* kBoardHeadKills = "KILLS";
inline constexpr const char* kBoardHeadDeaths = "DEATHS";
inline constexpr const char* kBoardHeadScore = "SCORE";
inline constexpr const char* kBoardHeadPing = "PING";
inline constexpr const char* kBoardLegendDown = "DOWN: can still get up";
inline constexpr const char* kBoardLegendDead = "DEAD: out of the fight";

// MatchInfo `m` as of `nowMs`, when it arrived at `receivedAtMs` (tick counts, wrap-safe): its clocks run down by
// the time since, stopping at 0. A receive time ahead of now (a clock that stepped back) counts as no time.
inline MatchInfo Extrapolate(const MatchInfo& m, uint32_t receivedAtMs, uint32_t nowMs) {
    uint32_t elapsed = nowMs - receivedAtMs;
    if (elapsed > 0x80000000u) elapsed = 0;
    MatchInfo e = m;
    e.timeLeftMs = m.timeLeftMs > elapsed ? m.timeLeftMs - elapsed : 0;
    e.roundGapLeftMs = m.roundGapLeftMs > elapsed ? m.roundGapLeftMs - elapsed : 0;
    e.fuseLeftMs = uint16_t(m.fuseLeftMs > elapsed ? m.fuseLeftMs - elapsed : 0);
    return e;
}

inline bool InRoundGap(const MatchInfo& m) {
    return IsRoundFormat(Format(m.format)) && m.roundGapLeftMs && (m.phase == uint8_t(MatchPhase::Live) || m.phase == uint8_t(MatchPhase::SuddenDeath));
}

// The bot formats' break between waves: MatchInfo carries its time left in roundGapLeftMs and the players' votes to
// skip it in roundWinner (Duel-only fields before: older clients ignore them outside Duel).
// A Progression co-op fight won (every opponent out) and waiting for a player to hold G, as the stock game waits for its
// Talk key (UI_WIN). `oneFight`: a Progression fight, as GiveUpActionFor takes it.
inline bool CoopFightWon(Format f, MatchPhase phase, int winner, bool oneFight) {
    return oneFight && f == Format::PlayersVsBots && phase == MatchPhase::Results && winner == kHumanTeam;
}
inline bool CoopFightWon(const MatchInfo& m, bool oneFight) { return CoopFightWon(Format(m.format), MatchPhase(m.phase), m.winner, oneFight); }
// Whether blows count (hits, claims, severs): while a round or wave is fought, and in a Progression fight won and waiting for
// G, as the stock game lets the player go on hitting, stripping and killing the opponents who gave up until the Talk key is
// held (the report: after the win they were invincible).
inline bool BlowsCount(Format f, MatchPhase phase, int winner, bool oneFight) {
    return CombatPhase(phase) || CoopFightWon(f, phase, winner, oneFight);
}
inline bool InWaveBreak(const MatchInfo& m) {
    return IsBotFormat(Format(m.format)) && m.roundGapLeftMs && (m.phase == uint8_t(MatchPhase::Live) || m.phase == uint8_t(MatchPhase::SuddenDeath));
}

// Tag: who is "it" and how long its fuse has: "YOU ARE IT 12 s", "Ann is it 12 s". Empty without an "it".
inline std::string TagLine(const MatchInfo& m, uint8_t myEntity) {
    if (!m.tagIt) return {};
    const std::string fuse = " " + Seconds(m.fuseLeftMs) + " s";
    return m.tagIt == myEntity ? "YOU ARE IT" + fuse : NameOf(m, m.tagIt) + " is it" + fuse;
}

// `oneFight`: a Progression fight (HUD) - the host takes everyone back to the Tavern after the results.
inline std::string StatusLine(const MatchInfo& m, uint8_t myEntity, bool oneFight = false) {
    Format f = Format(m.format);
    if (InWaveBreak(m)) {                                  // "Wave 2 cleared   next wave in 45   hold G to skip (1/2 ready)"
        int players = 0;
        for (const FighterEntry& e : m.fighters) players += e.team == kHumanTeam;
        return "Wave " + std::to_string(ScoreOf(m, kHumanTeam)) + " cleared   next wave in " + Seconds(m.roundGapLeftMs) +
               "   hold G to skip (" + std::to_string(m.roundWinner) + "/" + std::to_string(players) + " ready)";
    }
    if (InRoundGap(m)) {                                   // "Round 2 to Ann   next round in 3"
        std::string who = !m.roundWinner ? " drawn" : " to " + RoundTaker(m, myEntity);
        return "Round " + std::to_string(m.round) + who + "   next round in " + Seconds(m.roundGapLeftMs);
    }
    std::string limit = "(first to " + std::to_string(m.scoreLimit) + ")";
    switch (MatchPhase(m.phase)) {
        case MatchPhase::Idle: return {};
        case MatchPhase::Countdown: return "Match starts in " + Seconds(m.timeLeftMs);
        case MatchPhase::Results: {
            if (CoopFightWon(m, oneFight)) return "FIGHT WON   hold G to go on (or in " + Seconds(m.timeLeftMs) + ")";
            std::string who;
            if (f == Format::Zombies) who = "OVERRUN - survived " + std::to_string(ScoreOf(m, kHumanTeam)) + " waves";
            else if (f == Format::PlayersVsBots) who = m.winner == kBotTeam ? "BOTS WIN" : "PLAYERS WIN";
            else if (ScoresPerFighter(f)) who = m.winner == int(myEntity) ? "YOU WIN" : Upper(NameOf(m, uint8_t(m.winner))) + " WINS";
            else if (IsInfection(f)) who = m.winner == kSurvivorTeam ? "SURVIVORS WIN" : "INFECTED WIN";
            else who = TeamName(m.winner) + " WINS";
            return who + (oneFight && IsBotFormat(f) ? "   back to the Tavern in " : "   rematch in ") + Seconds(m.timeLeftMs);
        }
        case MatchPhase::SuddenDeath:
            return "SUDDEN DEATH   " + (f == Format::FreeForAll ? std::string("next kill wins") : TeamScores(m));
        case MatchPhase::Live: break;
    }
    std::string s;
    if (IsBotFormat(f)) {
        int cleared = ScoreOf(m, kHumanTeam);
        s = "Wave " + std::to_string(cleared + 1) + "   " + std::to_string(cleared) + " cleared";
    } else if (ScoresPerFighter(f)) {
        int mine = ScoreOf(m, myEntity), best = 0; uint8_t rival = 0;
        for (const ScoreEntry& e : m.scores) if (e.key != myEntity && (rival == 0 || e.score > best)) { best = e.score; rival = uint8_t(e.key); }
        if (IsRoundFormat(f) && !rival)
            for (const FighterEntry& e : m.fighters) if (e.entity != myEntity) { rival = e.entity; break; }
        std::string scores = "You " + std::to_string(mine) + (rival ? "   " + NameOf(m, rival) + " " + std::to_string(best) : "");
        if (IsQueueFormat(f)) s = QueueLine(m);
        else
        s = f == Format::Duel ? "Rounds   " + scores + "   (best of " + std::to_string(2 * m.scoreLimit - 1) + ")"
          : f == Format::LastManStanding || IsChaos(f) || IsOneCrossbow(f) ? "Rounds   " + scores + "   " + limit : scores + "   " + limit;   // more than two fighters: no "best of"
    } else s = (IsTeamRound(f) ? "Rounds   " : "") + TeamScores(m) + (IsInfection(f) ? std::string() : "   " + limit);   // Infection has no score limit
    if (IsTag(f) && m.tagIt) s += "   " + TagLine(m, myEntity);
    if (m.timeLeftMs) s += "   " + Clock(m.timeLeftMs);
    return s;
}

// A drawn Duel round (Kill flags 16/32): "Ann and Bo drew the round (both down)".
inline std::string DrawnWhy(const Kill& k) { return (k.flags & 32) ? " drew the round (no hits)" : " drew the round (both down)"; }

// Lobby panel labels and cycling.
inline std::string FormatName(Format f) {
    switch (f) {
        case Format::TwoTeams: case Format::ThreeTeams: return "Teams";
        case Format::PlayersVsBots: return "Survival";
        case Format::Zombies: return "Zombies";
        case Format::Duel: return "Duel";
        case Format::LastManStanding: return "Last man standing";
        case Format::TeamDuel: return "Team duel";
        case Format::Riot: return "Riot";
        case Format::Juggernaut: return "Juggernaut";
        case Format::CaptureTheFlag: return "Capture the flag";
        case Format::Tag: return "Tag";
        case Format::Infection: return "Infection";
        case Format::CrossbowTDM: return "Crossbow TDM";
        case Format::Tournament: return "Tournament";
        case Format::PitBridgeDuel: return "Pit bridge duels";
        case Format::Chaos: return "Chaos";
        case Format::OneCrossbow: return "One crossbow";
        case Format::Roulette: return "Roulette";
        case Format::HideSeek: return "Hide and seek";
        default: return "Carnage";   // Free-for-all, by the name the players use (the internal Format name stays)
    }
}
// What a match is called to the players: FormatName, but Brawl (free-for-all with bare fists) by its own name and Crypt Royale
// with its battle ("Crypt Royale (Teams)"; ModeNameFor names Grave Robbers). `teams` (the Teams format's count, 2..4; 0 = leave it out) makes "Teams (3)".
inline std::string ModeName(Format f, Gear g, int teams = 0) {
    if (IsBrawl(f, g)) return "Brawl";
    if (IsCrypts(g)) return "Crypt Royale (" + FormatName(f) + ")";
    return PicksTeams(f) && teams > 0 ? FormatName(f) + " (" + std::to_string(TeamCount(f, teams)) + ")" : FormatName(f);
}
inline std::string ModeName(uint8_t format, uint8_t gear, int teams = 0) { return ModeName(Format(format), Gear(gear), teams); }
// The value after `cur` in `options`, wrapping; the first option when `cur` is not one of them.
inline int NextOf(const std::vector<int>& options, int cur) {
    if (options.empty()) return cur;
    auto it = std::find(options.begin(), options.end(), cur);
    return it == options.end() || it + 1 == options.end() ? options.front() : *(it + 1);
}
// Auto -> team 0 -> ... -> last team -> Auto.
inline int8_t NextTeamPick(int8_t cur, int teams) { return cur + 1 >= 0 && cur + 1 < teams ? int8_t(cur + 1) : kNoTeam; }
inline std::string TeamLabel(int team) {
    static const char* kNames[] = {"Red", "Blue", "Green", "Gold"};
    return team >= 0 && team < 4 ? kNames[team] : "Auto";
}
// The lobby's gear setting, with when it changes (RegearFor). The bot formats roll once, at the run's start.
inline std::string GearLabel(Gear g, Format f) {
    if (!GearAllowed(f, g)) return "Own kits";
    if (g == Gear::Fists) return "Bare fists";
    if (g == Gear::HostKit) return "The host's kit";
    if (IsBotFormat(f)) return g == Gear::RandomTier ? "Random by tier, kept all run" : g == Gear::Mirror ? "Everyone identical, kept all run" : "Own kits";
    if (g == Gear::RandomTier) return IsRoundFormat(f) ? "Random by tier, new each round" : "Random by tier, new each life";
    if (g == Gear::Mirror) return IsRoundFormat(f) ? "Everyone identical, new each round" : "Everyone identical";
    return "Own kits";
}
inline std::string TimeLabel(uint16_t seconds) { return seconds ? std::to_string(seconds / 60) + " min" : "off"; }
// A tier by the game's own name for it (Enum_Ranks: 0 Beggar ... 8 Lord; the mod's tiers run 0..7). Every place the player
// reads a tier uses this, never "tier N". A number past the last is Lord.
inline const char* TierName(int tier) {
    static constexpr const char* kNames[] = {"Beggar", "Peasant", "Commoner", "Militia", "Soldier", "Veteran", "Man-at-Arms", "Knight", "Lord"};
    return kNames[std::clamp(tier, 0, int(sizeof(kNames) / sizeof(kNames[0])) - 1)];
}

// Chaos: what a fighter was dealt this round, for the FIGHT banner ("TALL, HEAVY, KNIGHT GEAR"; a plain height or weight is left
// out), and what the round runs at, for the line under the pill ("Damage 150%   Dead weight 20%   Weapon weight 80%").
inline std::string ChaosRoleLine(uint8_t roleId) {
    if (!IsChaosRole(roleId)) return {};
    const ChaosBuild b = ChaosBuildOf(roleId);
    std::string s = b.height == 0 ? "SHORT, " : b.height == 2 ? "TALL, " : "";
    s += b.weight == 0 ? "LIGHT, " : b.weight == 2 ? "HEAVY, " : "";
    return s + Upper(TierName(b.tier)) + " GEAR";
}
inline std::string ChaosLine(const MatchInfo& m) {
    if (!IsChaos(Format(m.format)) || m.phase == uint8_t(MatchPhase::Idle)) return {};
    auto pct = [](float scale) { return std::to_string(int(scale * 100.f + 0.5f)) + "%"; };
    std::string s = "Damage " + (m.damagePct == kDamageStock ? std::string("stock") : std::to_string(m.damagePct) + "%");
    if (m.physics[kPinnedDeadWeight] >= 0) s += "   Dead weight " + pct(m.physics[kPinnedDeadWeight]);
    if (m.physics[kPinnedWeaponWeight] >= 0) s += "   Weapon weight " + pct(m.physics[kPinnedWeaponWeight]);
    return s;
}
// Hide and Seek: what the round pill adds. While the hiders hide (MatchInfo.fuseLeftMs runs the Hide time): "WAIT 23 s"
// for a seeker and "HIDE 23 s" for a hider; then "SEEK" and "STAY HIDDEN". Whoever only watches reads "HIDING 23 s"
// and "SEEKING".
inline std::string HideSeekLine(const MatchInfo& m, uint8_t myEntity) {
    if (!IsHideSeek(Format(m.format)) || !CombatPhase(MatchPhase(m.phase))) return {};
    uint8_t role = kRoleFighter; bool alive = false;
    for (const FighterEntry& f : m.fighters) if (f.entity == myEntity) { role = f.role; alive = f.alive; }
    const bool seeker = alive && role == kRoleSeeker, hider = alive && role == kRoleHider;
    if (m.fuseLeftMs) return std::string(seeker ? "WAIT " : hider ? "HIDE " : "HIDING ") + Seconds(m.fuseLeftMs) + " s";
    return seeker ? "SEEK" : hider ? "STAY HIDDEN" : "SEEKING";
}
// One Crossbow's Head start (#776): "WAIT 4 s" for the crossbow's holder, "RUN 4 s" for the others, while it runs.
inline std::string HeadStartLine(const MatchInfo& m, uint8_t myEntity) {
    if (!IsOneCrossbow(Format(m.format)) || !CombatPhase(MatchPhase(m.phase)) || !m.tagIt || !m.fuseLeftMs) return {};
    return std::string(m.tagIt == myEntity ? "WAIT " : "RUN ") + Seconds(m.fuseLeftMs) + " s";
}
// Crypts (#3199): the gather pill on this machine, from the host's clock and what its player is doing. Empty with no gather.
// Looting: "CRYPTS 12:34 - gather your kit"; after a death, an exit or a late join: "Kit kept, waiting 4:10"; while the
// last kits come in: "Battle starting". Together (one shared crypt): "CRYPTS 12:34 - loot together, then fight in
// what you carry", and "... - into the Crypts together" while the level loads.
// noBattle: a Grave Robbers run (Co-op Crypts included): the run ends with the results, not a battle.
inline std::string CryptsLine(GatherPhase phase, GatherSelf self, uint32_t leftMs, bool together = false, bool noBattle = false) {
    if (phase == GatherPhase::Off) return {};
    if (phase == GatherPhase::Collecting) return noBattle ? "Run over" : "Battle starting";
    if (GatherUntimed(leftMs)) {                        // Co-op Crypts: no clock
        if (self == GatherSelf::Opening) return "CRYPTS - into the Crypts together";
        if (self == GatherSelf::Gathering) return "CRYPTS - find the way out alive";
        if (self == GatherSelf::Extracted) return "You got out - waiting for the others";
        if (self == GatherSelf::Died) return "You fell - waiting for the others";
        return "Waiting for the Crypts to open";
    }
    if (together && self == GatherSelf::Opening) return "CRYPTS " + Clock(leftMs) + " - into the Crypts together";
    if (together && self == GatherSelf::Gathering) return "CRYPTS " + Clock(leftMs) + " - loot together, then fight in what you carry";
    switch (self) {
        case GatherSelf::Opening: return "CRYPTS " + Clock(leftMs) + " - opening your Crypts";
        case GatherSelf::Gathering: return "CRYPTS " + Clock(leftMs) + " - gather your kit";
        case GatherSelf::Died:
        case GatherSelf::Extracted: return "Kit kept, waiting " + Clock(leftMs);
        case GatherSelf::None:
        case GatherSelf::Waiting: return "Fresh character, waiting " + Clock(leftMs);
    }
    return {};
}

// Roulette: the line under the round pill. The holder reads the two keys, everyone the odds of the next pull (`oneIn`:
// live one time in that many); with a live round in the crossbow it says that instead.
inline std::string RouletteLine(const MatchInfo& m, uint8_t myEntity, int oneIn, bool loaded) {
    if (!IsRoulette(Format(m.format)) || !m.tagIt || !CombatPhase(MatchPhase(m.phase))) return {};
    const std::string odds = "1 in " + std::to_string(std::clamp(oneIn, 1, 6));
    if (m.tagIt == myEntity) return loaded ? std::string("LIVE ROUND: SHOOT") : "YOUR TURN   X: on yourself   C: on the fighter you face   " + odds;
    return NameOf(m, m.tagIt) + (loaded ? std::string(" has a live round") : " holds the crossbow   " + odds);
}

}  // namespace hsm
