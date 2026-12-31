// Session orchestration on the game thread, pumped from BP_HalfSwordGameMode_C::ReceiveTick (menus included).
// Steam mode: the Steam lobby decides roles (owner hosts) and membership; the host's level changes pull every
//   member along (Travel), and clients may not leave the menu on their own while joined.
// Gameplay (Phase 2): the host is the authority for up to 20 fighters. Slot 0 is the host's stock fighter; every
//   client gets a mod-spawned Willie on the host wearing the client's own passport (relayed as a SaveGame blob),
//   driven by the client's input and aim. Clients fight as their own stock player 0, mirror host poses, and
//   show every other fighter as a brainless puppet with the right loadout. Decisions live in hsm_director.h.
// Matches (Phase 3): in fight levels (not the Tavern hub) with 2+ players, or players-vs-bots, the host runs
//   hsm::Match: team picks from the lobby, kill credit from weapon hit delegates, friendly-fire filtering,
//   respawns on team sides, bot waves, and a MatchInfo/Kill feed every client renders in the same HUD. Stock
//   NPCs that are not part of the match are removed so every machine sees the same fight.
// Owner sync (protocol rev 9, the default; session/hsm_authority.h): instead of the host simulating everyone, every
//   machine simulates its own fighter natively (the host also its bots) and streams it (game::OwnerStreams); every
//   fighter owned elsewhere is a neutralised stand-in servoed to that stream (game::StandIns). Blows on a stand-in
//   become hit claims replayed by the victim's owner through the game's own damage code (game::Claims). The host
//   relays the streams, routes the claims and referees the match. It is the only mode: the host-simulates-all flow
//   (sync_mode=host) was removed in 0.8.0, and a machine without the script VM hook refuses to start a session.
#include "config.h"
#include "util/hsm_cadence.h"
#include "util/hsm_names.h"
#include "util/hsm_sanitize.h"
#include "gameplay/adapter.h"
#include "gameplay/abyss_coop.h"
#include "gameplay/chest_lids.h"
#include "gameplay/fighter_boxes.h"
#include "gameplay/game_check.h"
#include "gameplay/claims.h"
#include "gameplay/crypts_layout.h"
#include "gameplay/crypts_character.h"
#include "gameplay/crypts_coop.h"
#include "gameplay/crypts_loot.h"
#include "gameplay/crypts_probe.h"
#include "gameplay/hit_probe.h"
#include "gameplay/combat_sync.h"
#include "gameplay/equip_sync.h"
#include "gameplay/fetch_link.h"
#include "gameplay/fx_sync.h"
#include "gameplay/gear.h"
#include "gameplay/grab_sync.h"
#include "gameplay/mesh_merge.h"
#include "gameplay/mirror.h"
#include "gameplay/twin.h"
#include "gameplay/mod_maps.h"
#include "gameplay/mod_pack.h"
#include "gameplay/owner_sync.h"
#include "gameplay/object_sync.h"
#include "gameplay/damage_pin.h"
#include "gameplay/paint_defer.h"
#include "gameplay/recorder.h"
#include "gameplay/save_guard.h"
#include "gameplay/shared_dice.h"
#include "gameplay/severs.h"
#include "gameplay/standin_gore.h"
#include "gameplay/spectate.h"
#include "gameplay/lobby.h"
#include "gameplay/mod_rules.h"
#include "gameplay/session.h"
#include "gameplay/travel.h"
#include "gameplay/voice.h"
#include "gameplay/world_context.h"
#include "hsm_chat.h"
#include "hsm_owner.h"
#include "hsm_pose_link.h"
#include "hsm_protocol.h"
#include "hsm_drivelean.h"
#include "hsm_input.h"
#include "hsm_inputdelay.h"
#include "session/hsm_map_reset.h"
#include "net/global_bans.h"
#include "match/hsm_chaos_stats.h"
#include "session/hsm_version_refusal.h"
#include "sync/hsm_deflect_seen.h"
#include "sync/hsm_inputline.h"
#include "sync/hsm_remote.h"
#include "log.h"
#include "ue4ss_load.h"
#include "ue/profiler.h"
#include "match/hsm_draw.h"
#include "match/hsm_emoji.h"
#include "match/hsm_fighter_class.h"
#include "match/hsm_bench_pawn.h"
#include "session/hsm_presence.h"
#include "match/hsm_bot_watchdog.h"
#include "match/hsm_foreign_purge.h"
#include "match/hsm_giveup_action.h"
#include "match/hsm_match_won.h"
#include "match/hsm_hud_scene.h"
#include "match/hsm_input_mode.h"
#include "match/hsm_pause_panel.h"
#include "match/hsm_lobby_chat.h"
#include "match/hsm_maps.h"
#include "match/hsm_map_list.h"
#include "match/hsm_occlusion.h"
#include "match/hsm_pitbridge.h"
#include "match/hsm_match.h"
#include "match/hsm_modes.h"
#include "match/hsm_respawn_retry.h"
#include "match/hsm_scenarios.h"
#include "match/hsm_start_gate.h"
#include "match/hsm_freecam.h"
#include "match/hsm_spectate.h"
#include "match/hsm_win_by.h"
#include "match/hsm_bite.h"
#include "match/hsm_strip.h"
#include "match/hsm_kept_kit.h"
#include "net/report_client.h"
#include "net/discord_presence.h"
#include "net/update_check.h"
#include "net/steam_transport.h"
#include "net/transport.h"
#include "session/hsm_authority.h"
#include "session/hsm_mesh.h"
#include "session/hsm_peer_ping.h"
#include "session/hsm_route.h"
#include "session/hsm_detour.h"
#include "session/hsm_dice.h"
#include <random>
#include "session/hsm_migration.h"
#include "session/hsm_autoflow.h"
#include "session/hsm_blob.h"
#include "session/hsm_budget.h"
#include "sync/hsm_handoff.h"
#include <thread>
#include <mutex>
#include "sync/hsm_lockon.h"
#include <tuple>
#include "session/hsm_build.h"
#include "session/hsm_career.h"
#include "session/hsm_coop_foes.h"
#include "session/hsm_combat.h"
#include "session/hsm_gvas.h"
#include "session/hsm_director.h"
#include "session/hsm_level_gate.h"
#include "session/hsm_solo_level.h"
#include "session/hsm_gather.h"
#include "session/hsm_bench.h"
#include "session/hsm_crypt_rooms.h"
#include "session/hsm_crypt_character.h"
#include "session/hsm_crypt_run.h"
#include "session/hsm_crypt_enemies.h"
#include "session/hsm_crypt_walk.h"
#include "match/hsm_crypts.h"
#include "match/hsm_crypts_marker.h"
#include "match/hsm_crypts_start.h"
#include "match/hsm_hud_text.h"
#include "session/hsm_ground_clear.h"
#include "session/hsm_loadout_change.h"
#include "session/hsm_moderation.h"
#include "session/hsm_reconnect.h"
#include "match/hsm_notice_text.h"
#include "session/hsm_report.h"
#include "session/hsm_roster.h"
#include "session/hsm_password.h"
#include "session/hsm_player_names.h"
#include "session/hsm_region.h"
#include "session/hsm_player_limit.h"
#include "session/hsm_progvote.h"
#include "session/hsm_spawn_anchor.h"
#include "session/hsm_spawn.h"
#include "session/hsm_spawn_pace.h"
#include "session/hsm_travel_gate.h"
#include "agent/bridge.h"
#include "agent/vmhook.h"
#include "paths.h"
#include "test/harness.h"
#include "ui/build_card.h"
#include "match/hsm_online_rules.h"
#include "gameplay/claw_mirror.h"
#include "enhancer.h"
#include "hse_hold.h"
#include <cstdio>
#include <set>
#include "util/hsm_sha256.h"
#include "ui/chat.h"
#include "ui/dropdown.h"
#include "ui/notices.h"
#include "ui/hud.h"
#include "ui/menu.h"
#include "ui/pause.h"
#include "ui/pause_panel.h"
#include "ui/mp_widgets.h"
#include "ue/engine.h"
#include "ue/hook.h"
#include "ue/script_hook.h"
#include <windows.h>
#include <wincrypt.h>
#include <array>
#include <bit>
#include <chrono>
#include <deque>
#include <atomic>
#include <cmath>
#include <cstring>
#include <ctime>
#include <map>
#include <unordered_map>
#include <set>
#include <memory>
#include <optional>
#include <algorithm>

namespace hsm {
using namespace hsm::ue;
namespace {

constexpr const char* kGameModeClass = "BP_HalfSwordGameMode_C";
constexpr uint64_t kHostKey = 0;                 // roster key of the host itself (SteamIDs are never 0)
constexpr double kNoSpawnerRingCm = 400.0;       // spawner-less maps: candidates on a ring this far around the host
constexpr double kSideRingCm = 900.0;            // spawner-less maps: team sides on a ring this far around the host
constexpr double kTeleportDistance = 300.0;
static_assert(game::kMaxLobbyMembers == kMaxPlayers, "a Steam lobby holds exactly the players a session can seat (a server lobby one more)");
constexpr uint8_t kFirstBotEntity = kMaxFighters + 1, kLastBotEntity = uint8_t(kMaxWillies);
static_assert(Match::kMaxBotsAlive <= kLastBotEntity - kFirstBotEntity + 1, "every live bot needs an entity");
constexpr uint32_t kInfoIntervalMs = 1000, kScanIntervalMs = 1000, kTintRetryMs = 500;
constexpr uint32_t kDrawSampleMs = 250;      // the Duel draw check's look at the fighters (hsm_draw.h)
constexpr int kTintTries = 3;   // the spawn burst (x kTintRetryMs); later gear changes come from the hooks and the signature
constexpr uint32_t kKeepAliveMs = 1000;          // the host's traffic when it streams nothing (HostLossMonitor); a client's, always (PeerSilenceMonitor)
constexpr uint32_t kVitalsDeathMs = 1500;        // owner sync: a fighter its owner reports dead this long without a DeathReport
constexpr const char* kHubLevel = "/Game/Maps/Map_Hub_Tavern_Frank";
constexpr const char* kMenuLevel = "/Game/Maps/Menus/Map_Menu_Startup";

uint32_t NowMs() { return uint32_t(GetTickCount64()); }
bool IsMenuLevel(const std::string& level) { return level.find("/Maps/Menus/") != std::string::npos || level.find("Map_Menu_") != std::string::npos; }
// A travel into Progression (Free Mode off: the Tavern or one of its fights), not a lobby fight or a menu: a level of the
// multiplayer career (session/hsm_mp_career.h). Settings that say nothing of Free Mode make no career travel.
bool CareerTravelOf(const std::string& level, const std::vector<Setting>& settings) {
    if (IsMenuLevel(level)) return false;
    for (const Setting& s : settings)
        if (s.name == "Free Mode Activated") return !s.value.empty() && s.value[0] == 0;
    return false;
}
// "Current Lose Condition" as a travel carried it; -1 when the settings say nothing about it.
int LoseConditionOf(const std::vector<Setting>& settings) {
    for (const Setting& s : settings)
        if (s.name == "Current Lose Condition" && s.value.size() == 1) return s.value[0];
    return -1;
}
double Dist(const FVector& a, const FVector& b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y) + (a.z - b.z) * (a.z - b.z)); }
// When a message arrived (the transport's receive stamp, on game::SteadyNowMs's clock), not when this frame polled it:
// a long frame no longer counts as network jitter in a stand-in's pose buffer. No stamp, or one from the future: now.
double ArrivalMs(const NetEvent& ev) {
    const double now = game::SteadyNowMs();
    return ev.rxMs > 0 && ev.rxMs <= now ? ev.rxMs : now;
}

// Each item goes through its usual receive budget and authority checks. Reuse one
// payload buffer and preserve the outer datagram's arrival time and sender.
template<class Handle>
bool DispatchBatch(const NetEvent& ev, Handle handle) {
    BatchView b;
    if (!Decode(ev.data.data(), ev.data.size(), b)) return false;
    NetEvent item{ev.kind, ev.peer, ev.steamId, ev.channel, {}, ev.rxMs};
    for (size_t i = 0; i < b.count; ++i) {
        item.data.assign(b.items[i].begin(), b.items[i].end());
        handle(item);
    }
    return true;
}

// What a level gate that timed out was still waiting for, in log words.
const char* GateWaitingName(LevelSpawnGate::Waiting w) {
    switch (w) {
        case LevelSpawnGate::Waiting::Manager: return "a level manager";
        case LevelSpawnGate::Waiting::PlayerSpawnedCleared: return "\"Player Spawned\" to clear";
        case LevelSpawnGate::Waiting::PlayerSpawned: return "\"Player Spawned\"";
        case LevelSpawnGate::Waiting::Pawn: return "a player pawn";
        case LevelSpawnGate::Waiting::Rooms: return "the shared Crypts rooms";
        case LevelSpawnGate::Waiting::Nothing: break;
    }
    return "nothing";
}

// A Hello from another protocol revision passes validation so the host can answer it with a Reject.
bool IsForeignHello(const uint8_t* d, size_t n) {
    return n >= 4 && uint16_t(d[0] | d[1] << 8) == kMagic && d[2] != kProtocolRevision && d[3] == uint8_t(MsgType::Hello);
}

bool ValidateForHost(const uint8_t* d, size_t n, uint8_t) {
    MsgType t; if (!PeekType(d, n, t)) return IsForeignHello(d, n);
    switch (t) {
        case MsgType::Hello: { Hello m; return Decode(d, n, m); }
        case MsgType::Input: { InputFrame m; return Decode(d, n, m); }
        case MsgType::InputBatch: { InputBatch m; return Decode(d, n, m); }   // rev 42
        case MsgType::Ready: { Ready m; return Decode(d, n, m); }
        case MsgType::BlobChunk: { BlobChunk m; return Decode(d, n, m); }
        case MsgType::LoadoutChange: { LoadoutChangeMsg m; return Decode(d, n, m); }   // rev 36: the chunks of a new passport; the host's answer is client-bound
        case MsgType::Gather: { GatherNoteMsg m; return Decode(d, n, m); }   // rev 47: a Crypts gather note; the clock is client-bound
        case MsgType::BackToLobby: { BackToLobbyMsg m; return Decode(d, n, m); }   // rev 49: a guest left the match for the lobby
        case MsgType::CryptRoomsBuilt: { crypt::CryptRoomsBuiltMsg m; return Decode(d, n, m); }   // rev 50: a guest built its rooms 1..count
        case MsgType::CryptLoot: { crypt::CryptLootMsg m; return Decode(d, n, m); }   // rev 50: a guest took a placed item
        case MsgType::CryptRun: { crypt::CryptRunMsg m; return Decode(d, n, m); }   // rev 50: a guest's item count (the results are client-bound)
        case MsgType::CryptDoor: { crypt::CryptDoorMsg m; return Decode(d, n, m); }   // rev 50: a guest unlocked a gate
        case MsgType::Chat: { ChatLine m; return Decode(d, n, m); }
        case MsgType::Ping: case MsgType::Pong: { Ping m; bool p; return DecodePing(d, n, m, p); }
        case MsgType::Pose: { PoseMsg m; return DecodePoseEnvelope(d, n, m); }   // fully decoded once, after the receive budget
        case MsgType::PoseAck: { PoseAckMsg m; return Decode(d, n, m); }   // rev 58
        case MsgType::Batch: {
            BatchView b;
            if (!Decode(d, n, b)) return false;
            for (size_t i = 0; i < b.count; ++i)
                if (!ValidateForHost(b.items[i].data(), b.items[i].size(), 0)) return false;
            return true;
        }
        case MsgType::Vitals: { VitalsMsg m; return Decode(d, n, m); }
        case MsgType::DeathReport: { DeathReport m; return Decode(d, n, m); }
        case MsgType::GiveUp: { GiveUpMsg m; return Decode(d, n, m); }
        case MsgType::ModeEvent: { ModeEventMsg m; return Decode(d, n, m) && ModeEventIsAsk(m.kind); }   // Roulette: a pull or a fired shot, asked by the fighter's own machine
        case MsgType::HitClaim: { HitClaimMsg m; return Decode(d, n, m); }
        case MsgType::SeverClaim: { combat::SeverClaimMsg m; return Decode(d, n, m); }
        case MsgType::SeverNotice: { combat::SeverNoticeMsg m; return Decode(d, n, m); }
        case MsgType::StuckBlade: { combat::StuckBladeMsg m; return Decode(d, n, m); }
        case MsgType::RemoteWrite: { sync::RemoteWriteMsg m; return Decode(d, n, m); }
        case MsgType::GrabState: { GrabStateMsg m; return Decode(d, n, m); }
        case MsgType::BodyState: { BodyStateMsg m; return Decode(d, n, m); }
        case MsgType::ObjectAnnounce: { ObjectAnnounceMsg m; return Decode(d, n, m) && m.flags == kAnnounceProposal; }   // clients only propose
        case MsgType::ObjectEvent: { ObjectEventMsg m; return Decode(d, n, m); }
        case MsgType::PropLease: { PropLeaseMsg m; return Decode(d, n, m) && m.action != LeaseAction::Grant; }
        case MsgType::PaintFx: { combat::PaintFxMsg m; return Decode(d, n, m); }
        case MsgType::Equip: { combat::EquipStateMsg m; return Decode(d, n, m); }
        case MsgType::ReportShare: { ReportShareMsg m; return Decode(d, n, m); }
        case MsgType::MeshHeard: { MeshHeardMsg m; return Decode(d, n, m); }
        case MsgType::PingTable: { PingTableMsg m; return Decode(d, n, m); }
        case MsgType::Voice: { VoiceMsg m; return Decode(d, n, m); }
        case MsgType::HandOff: { sync::HandOffMsg m; return Decode(d, n, m) && !m.full; }   // rev 32: a client writes entries, never the table
        case MsgType::HandOffAsk: { sync::HandOffAskMsg m; return Decode(d, n, m); }
        case MsgType::ProgressionVote: { ProgVoteMsg m; return Decode(d, n, m) && m.kind == ProgVoteKind::Pick; }   // rev 36: a client only picks
        case MsgType::ModList: { ModListMsg m; return Decode(d, n, m); }       // rev 40: the player's mods (mod rules)
        case MsgType::ModAnswer: { ModAnswerMsg m; return Decode(d, n, m); }   // rev 40: the answer to a ModChallenge
        default: return false;
    }
}
bool ValidateForClient(const uint8_t* d, size_t n, uint8_t) {
    MsgType t; if (!PeekType(d, n, t)) return false;
    switch (t) {
        case MsgType::Welcome: { Welcome m; return Decode(d, n, m); }
        case MsgType::Ready: { Ready m; return Decode(d, n, m) && m.travelSeq != 0 && m.level.empty(); }
        case MsgType::Reject: { Reject m; return Decode(d, n, m); }
        case MsgType::Snapshot: { Snapshot m; return Decode(d, n, m); }
        case MsgType::Event: { Event m; return Decode(d, n, m); }
        case MsgType::Travel: { Travel m; return Decode(d, n, m); }
        case MsgType::ModMap: { ModMapMsg m; return Decode(d, n, m); }
        case MsgType::MapReset: { MapResetMsg m; return Decode(d, n, m); }
        case MsgType::GroundClear: { GroundClearMsg m; return Decode(d, n, m); }
        case MsgType::LevelSeed: { dice::LevelSeedMsg m; return Decode(d, n, m); }
        case MsgType::LobbySecret: { LobbySecretMsg m; return Decode(d, n, m); }   // rev 35: from the host only (never in ValidateForHost)
        case MsgType::CryptRoom: { crypt::CryptRoomMsg m; return Decode(d, n, m); }   // rev 50: host -> client only (never in ValidateForHost)
        case MsgType::CryptDoor: { crypt::CryptDoorMsg m; return Decode(d, n, m); }
        case MsgType::CryptLoot: { crypt::CryptLootMsg m; return Decode(d, n, m); }
        case MsgType::CryptRun: { crypt::CryptRunMsg m; return Decode(d, n, m); }
        case MsgType::Spawn: { Spawn m; return Decode(d, n, m); }
        case MsgType::Despawn: { Despawn m; return Decode(d, n, m); }
        case MsgType::BlobChunk: { BlobChunk m; return Decode(d, n, m); }
        case MsgType::LoadoutChange: { LoadoutChangeResult m; return Decode(d, n, m); }   // rev 36: the host's verdict on a change
        case MsgType::Gather: { GatherMsg m; return Decode(d, n, m); }   // rev 47: the Crypts gather's clock
        case MsgType::MatchInfo: { MatchInfo m; return Decode(d, n, m); }
        case MsgType::Kill: { Kill m; return Decode(d, n, m); }
        case MsgType::Chat: { ChatLine m; return Decode(d, n, m); }
        case MsgType::CombatEvent: { CombatEvent m; return Decode(d, n, m); }
        case MsgType::Ping: case MsgType::Pong: { Ping m; bool p; return DecodePing(d, n, m, p); }
        case MsgType::Pose: { PoseMsg m; return DecodePoseEnvelope(d, n, m); }   // session checks the skeleton before use/relay
        case MsgType::PoseAck: { PoseAckMsg m; return Decode(d, n, m); }   // rev 58
        case MsgType::Batch: {
            BatchView b;
            if (!Decode(d, n, b)) return false;
            for (size_t i = 0; i < b.count; ++i)
                if (!ValidateForClient(b.items[i].data(), b.items[i].size(), 0)) return false;
            return true;
        }
        case MsgType::Vitals: { VitalsMsg m; return Decode(d, n, m); }
        case MsgType::HitClaim: { HitClaimMsg m; return Decode(d, n, m); }
        case MsgType::HitFx: { HitFxMsg m; return Decode(d, n, m); }
        case MsgType::SeverClaim: { combat::SeverClaimMsg m; return Decode(d, n, m); }
        case MsgType::SeverNotice: { combat::SeverNoticeMsg m; return Decode(d, n, m); }
        case MsgType::StuckBlade: { combat::StuckBladeMsg m; return Decode(d, n, m); }
        case MsgType::RemoteWrite: { sync::RemoteWriteMsg m; return Decode(d, n, m); }
        case MsgType::GrabState: { GrabStateMsg m; return Decode(d, n, m); }
        case MsgType::BodyState: { BodyStateMsg m; return Decode(d, n, m); }
        case MsgType::ObjectAnnounce: { ObjectAnnounceMsg m; return Decode(d, n, m) && m.flags == kAnnounceCanonical; }   // only the host's binds
        case MsgType::ObjectEvent: { ObjectEventMsg m; return Decode(d, n, m); }
        case MsgType::PropLease: { PropLeaseMsg m; return Decode(d, n, m) && m.action == LeaseAction::Grant; }
        case MsgType::PropCensus: { PropCensusMsg m; return Decode(d, n, m); }
        case MsgType::LevelWeapons: { LevelWeaponMsg m; return Decode(d, n, m); }   // rev 53: host -> client only (never in ValidateForHost)
        case MsgType::PaintFx: { combat::PaintFxMsg m; return Decode(d, n, m); }
        case MsgType::Equip: { combat::EquipStateMsg m; return Decode(d, n, m); }
        case MsgType::ReportShare: { ReportShareMsg m; return Decode(d, n, m); }
        case MsgType::PeerMap: { PeerMapMsg m; return Decode(d, n, m); }
        case MsgType::Voice: { VoiceMsg m; return Decode(d, n, m); }
        case MsgType::VoiceMode: { VoiceModeMsg m; return Decode(d, n, m); }
        case MsgType::RouteTable: { RouteTableMsg m; return Decode(d, n, m); }
        case MsgType::Forward: { ForwardMsg m; return Decode(d, n, m); }
        case MsgType::VoteState: { VoteStateMsg m; return Decode(d, n, m); }
        case MsgType::HandOff: { sync::HandOffMsg m; return Decode(d, n, m); }
        case MsgType::HandOffAsk: { sync::HandOffAskMsg m; return Decode(d, n, m); }
        case MsgType::RelayInput: { RelayInput m; return Decode(d, n, m); }
        case MsgType::InputBatch: { InputBatch m; return Decode(d, n, m); }   // rev 42: relayed by the host, or from a mesh peer
        case MsgType::ModeEvent: { ModeEventMsg m; return Decode(d, n, m); }   // Wave 3: host -> client only (never in ValidateForHost)
        case MsgType::ProgressionVote: { ProgVoteMsg m; return Decode(d, n, m) && m.kind != ProgVoteKind::Pick; }   // rev 36: the host's options, tally and result
        case MsgType::SessionMods: { SessionModsMsg m; return Decode(d, n, m); }       // rev 40: host -> client only
        case MsgType::ModChallenge: { ModChallengeMsg m; return Decode(d, n, m); }     // rev 40: host -> client only
        case MsgType::ProgressionResult: { ProgResultMsg m; return Decode(d, n, m); }   // rev 41: host -> client only (never in ValidateForHost)
        default: return false;
    }
}

// An actor the mod spawned, with its object-array slot so a stale pointer is never dereferenced.
struct ActorRef {
    UObject* obj = nullptr; int32_t index = -1;
    void Set(UObject* o) { obj = o; index = ObjectIndex(o); }
    void Clear() { obj = nullptr; index = -1; }
};

// A foe entry is an actor identity as well as a bot entity.  The entity map can keep the same size when one body leaves
// and a different stock body is adopted into its slot, so ScaleFightsTick cannot use the count alone to confirm a spawn.
struct ScaleFoeEntry {
    uint8_t entity = 0;
    ActorRef actor;
    bool operator==(const ScaleFoeEntry& other) const {
        return entity == other.entity && actor.obj == other.actor.obj && actor.index == other.actor.index;
    }
};


class SessionImpl final : public Session {
public:
    explicit SessionImpl(const Config& c) : cfg_(c) {
        ArmReportFactsSnapshot();   // retain the prior process in memory, then mark this launch unknown until its first tick
        adapter_.SetHairSettle(cfg_.hairSettle);
        adapter_.SetHairHideFirst(cfg_.hairHideFirst);
        adapter_.SetHairPauseFirst(cfg_.hairPauseFirst);
        spawnPace_.SetGap(uint32_t(cfg_.spawnGapMs));
        lobby_.onEntered = [this] { toldClassesOff_ = false; OnLobbyEntered(); };
        lobby_.onLeft = [this] {
            if (menuAfterResults_ && crypt::ResultsShowing(NowMs(), cryptResultsAt_)) { HSM_LOG("client: lobby gone; the run's results first, then the main menu"); return; }
            // A migration belongs to the lobby we just left. Its next tick could otherwise cancel StrandTick's rejoin.
            const bool strandedInFight = (welcomed_ || migration_.Active()) && InFightLevel();
            EndMigrationOnLeave("left lobby");
            ResetNetwork("left lobby");
            if (strandedInFight) { HSM_LOG("client: lobby gone; returning to the main menu"); game::OpenLevel(lastGameMode_, kMenuLevel, true, ""); }
        };
        lobby_.onOwnerChanged = [this](steam::SteamId old, steam::SteamId now) { return OnLobbyOwnerChanged(old, now); };
        lobby_.onStranded = [](bool rejoining) { ui::Notify(rejoining ? notices::Id::LobbyRejoin : notices::Id::LobbyLost); };
        lobby_.onMemberJoined = [this](steam::SteamId id) {
            if (!steamNet_) return;
            if (lobby_.IsHost()) steamNet_->AllowPeer(id);
            else if (meshPeers_.Has(id)) meshPeers_.Bind(id, steamNet_->AllowPeer(id));
        };
        lobby_.onMemberLeft = [this](steam::SteamId id) { lobbyGate_.Forget(id); meshHearing_.Forget(meshPeers_.SlotOfSteam(id)); meshPeers_.Forget(id); if (steamNet_) steamNet_->DropPeer(id); };
        lobby_.onChat = [this](steam::SteamId from, const std::string& text) { OnLobbyChat(from, text); };
        lobby_.onEnterCard = [] { ui::BuildCardClear(); };
        lobby_.SetNickname(cfg_.nickname); lobby_.SetHideNames(cfg_.hideNames); lobby_.SetName(cfg_.lobbyName);   // the region follows once Auto has a guess (RegionTick)
        if (cfg_.region != Region::Auto) lobby_.SetRegion(cfg_.region);
        lobby_.myCard = [this] { return MyBuildCard(); };
        lobby_.hostClasses = ChoiceFromKeys(cfg_.modRule, cfg_.modClasses).classes;
        lobby_.onlineBlock = [this](ClassesMode classes, bool blockHse, double powerLimit) { return OnlineBlockReason(classes, blockHse, powerLimit); };
        lobby_.restartGame = [this] { return RestartGame(false); };
        lobby_.onRuleChanged = [](const std::string& text) { ui::Notify(notices::RuleChanged(text)); };
        lobby_.myRuleSheet = [this] { return MyRuleSheet(); };
        lobby_.onBuildCard = [this](const std::string& name, const std::string& card) {
            BuildCard decoded = DecodeCard(name, card);
            if (NameHasSlur(decoded.build)) decoded.build.clear();   // the launcher's build name, in other lobbies: typed by a peer as well
            // What the class does, from the class this player reports: the name alone says nothing about a custom one.
            if (lobby_.InClassesLobby())
                for (const game::LobbyMember& m : lobby_.members())
                    if (m.name == name)
                        if (const auto sheet = DecodeClass(MemberSheet(m.id)))
                            decoded.build = ClassNameFromPeer(decoded.build, *sheet) + ": " + ClassSummary(*sheet);
            // Where HS Enhancer is allowed the class doesn't say what someone's running, so the card says what they report instead.
            if (lobby_.InClassesLobby() && !lobby_.BlockHse())
                for (const game::LobbyMember& m : lobby_.members())
                    if (m.name == name)
                        if (const auto live = DecodeClass(steam::MemberData(lobby_.id(), m.id, kMemberLiveKey).substr(0, kMaxClassValue + 1))) {
                            const bool past = LivePastLimits(*live);
                            decoded.mods = std::string(past ? "PAST THE LIMITS: " : "Running: ") + ClassSummary(*live) + (decoded.mods.empty() ? "" : " | ") + decoded.mods;
                            HSM_LOG("rules: %s reports %s", name.c_str(), ClassSummary(*live).c_str());
                            if (past && warnedPast_.insert(m.id).second) ui::Notify(notices::StatsPastLimits(name, ClassSummary(*live)));
                        }
            if (cfg_.buildCards) ui::BuildCardPush(std::move(decoded));
        };
        lobby_.onPresence = [this](const std::string& name, bool joined) {
            ui::Notify(notices::Presence(name, joined));
            // HSMBot 1977: heard with the game in the background too. Played after the tick resolved the level: the lobby
            // ticks before it, and on a new level's first tick the adapter still held the old level's mode (public #855).
            if (joined && cfg_.joinSound) joinSoundDue_ = true;
        };
        ui::ChatSetup(cfg_.chatKey, [this](bool on) {   // in a menu level (and the Tavern) the chat closing gives the menu its cursor back
                adapter_.CaptureInput(on);
                if (on && progressionHub_) adapter_.FocusGameViewport();   // no Tavern button keeps the keyboard focus: Enter and Space are typing, not clicks
                if (!on && (!InFightLevel() || progressionHub_)) adapter_.ShowPauseCursor(); },
            // The Tavern's screens may pause the game under them (UI_NextFIght does): only a pause menu closes the chat there.
            [this] { return (adapter_.GamePaused() && !progressionHub_) || adapter_.PauseMenuOpen(); });
    }

    bool Start() { return true; }   // the transport is created when a Steam lobby is entered (role=server: ServerLobbyTick)

    game::Lobby& lobby() override { return lobby_; }
    bool steamMode() const override { return true; }   // 0.8.0: Steam is the only transport (direct IP was removed)
    // role=server: the server opens a public Steam lobby itself; players find it in the lobby browser and Steam relays the
    // traffic (no port forwarding). Needs Steam running and signed in on that machine.
    bool SteamServer() const { return cfg_.role == Role::Server; }
    void StartOnMap(const std::string& path) override {
        if (const StartVerdict v = HostStartVerdict(true, lobby_.Progression()); !v.ok) {   // the page's rule: who hosts, the game mode, the builds, Duel's exactly 2, Last Man Standing's 2 or more
            HSM_LOG("session: not starting on %s: %s", path.c_str(), v.text.c_str());
            ui::Notify(notices::StartWhy(v.text));
            return;
        }
        if (GatherOn()) StopGatherForStart(path);        // the host picked another map or mode (or wants a new gather): START wins
        if (IsCrypts(lobby_.config()) && CryptsMapIndex() == MapCount()) {   // Half Sword 0.6.1.5 has no Crypts (an old saved lobby may still name them)
            HSM_LOG("session: not starting the Crypts on %s: this game has no Crypts map", path.c_str());
            ui::Notify(notices::StartWhy("The Crypts are only in Half Sword 0.7: pick another mode"));
            return;
        }
        if (IsCrypts(lobby_.config()) && !CryptsStart()) {   // the Crypts modes are played in a Steam lobby this machine hosts
            HSM_LOG("session: not starting the Crypts on %s: not a Steam lobby this machine hosts", path.c_str());
            ui::Notify(notices::StartWhy("The Crypts need a lobby you host"));
            return;
        }
        if (net_ && CryptsStart()) {   // Crypt Royale (#3199): everyone gathers first; the battle is on the Fight map (`path` is the Crypts map)
            const size_t fm = EffectiveFightMap(lobby_.config().format, lobby_.FightPick());
            StartGather(fm < MapCount() ? std::string(MapAt(fm).path) : path);
            return;
        }
        HSM_LOG("session: starting on %s", path.c_str());
        // The level manager destroys every spawner whose "Required Combatants Amount" exceeds foes + 1 (decomp
        // BP_LevelManager.cpp:385), the player's included: keep at least 2 until our fighters exist (StopStockFoes).
        RememberFoes();
        ApplyLobbyScenario(path);                       // before PrepareFreeModeFight: it maps Free Mode Carnage to the combat mode
        adapter_.PrepareFreeModeFight(std::max(savedFoes_, 2));
        HostTravel(path);
    }
    // ------------------------------------------------------------------ Crypts (#3199, match/hsm_crypts.h)
    // START with the Crypts card: every machine, the host's too, opens a fresh Crypts run of its own (the dungeon draws its
    // rooms unseeded, so no two machines could share one) as a new random character of the tier. The host keeps the clock; each machine sends
    // the kit its player wears and holds while it loots. A death keeps the last kit read alive, an exit locks it; the player
    // then waits in the main menu. When the time is up (or nobody is still in the Crypts) the host asks for the last kits,
    // then travels everyone to the battle map, where the match deals each player their kit (RegearSlots).
    bool GatherOn() const { return gatherClock_.Active(); }
    bool InCryptsRun() const { return GatherOn() && SoloHere(); }
    // The shared run (Grave Robbers, Crypt Royale Together; docs/PLAN_CRYPTS_COOP.md): this level is the Crypts and it is the host's
    // one dungeon for everyone, not this machine's own run. The Crypts level is "solo" by name only (hsm_solo_level.h).
    bool SharedCryptsHere() const { return net_ && GatherOn() && gatherClock_.together() && IsSoloLevel(currentLevel_); }
    // A level that is this machine's own single-player dungeon: the Crypts level, but not in a shared run.
    bool SoloHere() const { return IsSoloLevel(currentLevel_) && !SharedCryptsHere(); }
    // Host: opening `level` is the shared run's own travel (the Crypts, sent to every client), not a machine's own run.
    bool SharedHostOpen(const std::string& level) const { return IsHost() && GatherOn() && gatherClock_.together() && SoloLevelAllowed(level, false, true); }
    bool CryptsStart() const {
        return steamMode() && lobby_.InLobby() && lobby_.IsHost() && !IsServer() && !lobby_.Progression() && IsCrypts(lobby_.config());
    }
    // Together (the Crypts run row): the gather is on and this machine is in its one shared Crypts (a table of rooms the loader built).
    bool TogetherRun() const { return GatherOn() && gatherClock_.together() && (game::cryptslayout::Active() || SharedCryptsHere()); }

    void StartGather(const std::string& map) {
        const uint32_t now = NowMs();
        const MatchConfig c = lobby_.config();
        const bool together = SharedCryptsRun(c);   // Crypt Royale Together and Grave Robbers: one dungeon, the host's
        const bool coop = together && IsCoopCrypts(c);   // Co-op Crypts: no clock
        battleMap_ = map; gatherKits_.clear(); freshKits_.clear(); entryKits_.clear();
        gather_.Start(now, c.gatherS, AllSlots(), together, coop);
        gatherRunSeq_ = gather_.seq();
        graveRun_ = together && IsGraveRobbers(c); runHostLeft_ = runTimeUp_ = false; cryptResultsAt_ = 0; cryptResults_ = {};
        coopRun_ = coop;
        if (coop) {                                  // the host's own crypt character, as a client's comes in (OnGatherKit)
            std::vector<uint8_t> mine = game::cryptschar::Load(adapter_);
            if (!mine.empty()) entryKits_[kHostSlot] = std::move(mine);
        }
        runBook_.Begin(gather_.seq());
        if (together) for (uint8_t sl : AllSlots()) runBook_.Add(sl, RealNameOfSlot(sl));
        if (coop) HSM_LOG("crypts: Co-op Crypts started (no clock, %d player(s), each in their own crypt character)", gather_.Players());
        else HSM_LOG("crypts: gather started (%u min %u s, %d player(s), %s, battle on %s)", unsigned(c.gatherS / 60), unsigned(c.gatherS % 60), gather_.Players(),
                     together ? "together in one shared Crypts" : "each in their own Crypts", map.c_str());
        SendGatherClock(now);
        lobby_.SetPublicState("playing", "Crypts", ModeNameFor(c, lobby_.PlayerCount(), lobby_.MaxPlayers()));
        if (together) { OpenTogetherCrypts(); return; }
        if (localFighter_) OpenOwnCrypts();
    }

    // Together / Grave Robbers: the host's own player is set up as a fresh Crypts run is (PrepareCryptsRun), then the host travels
    // everyone to the dungeon level. The host's game builds the dungeon as it always does; the clients build the rooms the host's
    // director places (crypts_coop.cpp reads them, CryptRoom sends them). A set-up that failed ends the gather at once.
    void OpenTogetherCrypts() {
        gatherSelf_ = GatherSelf::Opening;
        ResetOwnRun();
        SendGatherNote(GatherNote::Loading);
        if (!PrepareCryptsRun()) {
            HSM_LOG("crypts: a fresh Crypts run could not be set up for the shared run; the gather is stopped");
            gather_.Stop();
            SendGatherClock(NowMs());
            gatherSelf_ = GatherSelf::None;
            ui::Notify(notices::Id::CryptsNoRoom);
            return;
        }
        HSM_LOG("crypts: opening the shared Crypts (%u s left)", gatherClock_.LeftMs(NowMs()) / 1000);
        HostTravel(kCryptsLevel);
    }

    // Host: START during a gather. A Crypts lobby is in a gather most of the time (each rematch is a new one), and START used
    // to be refused until it was over, so another map or mode took a new lobby. The gather is stopped without its battle:
    // every machine is told it is over (Off), then follows the START's travel, as at the battle (GatherBattle).
    void StopGatherForStart(const std::string& path) {
        const uint32_t now = NowMs();
        HSM_LOG("crypts: START during the gather (%u s left, %d player(s), %s); the gather is stopped, starting on %s",
                gatherClock_.LeftMs(now) / 1000, gather_.Players(), gather_.together() ? "together" : "apart", path.c_str());
        gather_.Stop();
        SendGatherClock(now);                           // Off: every machine's run is over
        gatherSelf_ = GatherSelf::None; gatherOpening_ = false; gatherMenuAt_ = 0;
        gatherClock_.Clear();
        battleMap_.clear(); gatherKits_.clear(); freshKits_.clear(); entryKits_.clear();
        ui::NoticeClear("crypts-minute"); ui::NoticeClear("crypts-start");   // the run is over: those two are settled
        ui::Notify(notices::Id::CryptsStopped);
    }

    // The host's clock, to every machine (reliable), and the host's own view of it.
    void SendGatherClock(uint32_t now) {
        const GatherMsg m{gather_.phase(), gather_.LeftMs(now), gather_.seq(), gather_.together()};
        gatherClock_.Set(now, m.phase, m.leftMs, m.seq, m.together);
        gatherClockSentAt_ = now;
        if (net_) net_->Broadcast(kChanReliable, Encode(m), true);
    }

    // This machine's own run: the game instance set as the game's START OVER sets it, then the Crypts. The mod's own
    // OpenLevel skips the travel hook: no Travel goes to the lobby. Set-up failed: this player waits and fights as the host
    // deals (a new character of the tier). The run's player is a new random character of the lobby's tier
    // (crypts_random_character): the game's own fighter generator, its build and gear for that rank, the Weapons row's
    // filter (Free Mode is on by now). It goes into the game instance only (Abyss Character Player 1 FM); the save guard keeps
    // it, and the run, out of the player's own save.
    void OpenOwnCrypts() {
        gatherSelf_ = GatherSelf::Opening;
        ResetOwnRun();
        SendGatherNote(GatherNote::Loading);
        if (!PrepareCryptsRun()) {
            HSM_LOG("crypts: a fresh Crypts run could not be set up; waiting in the menu");
            gatherSelf_ = GatherSelf::Waiting;
            SendGatherNote(GatherNote::Waiting);
            ui::Notify(notices::Id::CryptsNoRoom);
            return;
        }
        gatherOpening_ = true;
        HSM_LOG("crypts: opening a fresh Crypts run (%u s left)", gatherClock_.LeftMs(NowMs()) / 1000);
        game::OpenLevel(lastGameMode_, kCryptsLevel, true, "");
    }

    // The game instance for a fresh Crypts run and this machine's new random character of the tier (false: the set-up failed).
    bool PrepareCryptsRun() {
        if (!adapter_.StartFreshCrypts()) return false;
        if (coopRun_) {                              // Co-op Crypts: the host's own crypt character, the blank peasant the first time
            const auto it = entryKits_.find(kHostSlot);
            if (it != entryKits_.end() && adapter_.SetCryptsCharacter(it->second)) HSM_LOG("crypts co-op: this run starts as your crypt character");
            else HSM_LOG("crypts co-op: this run starts as the blank peasant");
            return true;
        }
        if (cfg_.cryptsRandomCharacter) {
            const MatchConfig c = lobby_.config();
            const std::vector<uint8_t> who = game::RandomPassportBlob(adapter_, c.tier, c.weapons);
            if (!who.empty() && adapter_.SetCryptsCharacter(who))
                HSM_LOG("crypts: a new random %s character for this run (weapons %s)", TierName(c.tier), WeaponMaskName(c.weapons).c_str());
            else HSM_LOG("crypts: no random %s character made; this run starts as the blank peasant", TierName(c.tier));
        } else HSM_LOG("crypts: crypts_random_character=0: this run starts as the blank peasant");
        return true;
    }

    // A new run's state, Apart or Together: no kit read yet, no key, no warning given; the tier cap read once a run.
    void ResetOwnRun() {
        gatherKit_.clear(); gatherKitSent_.clear(); kitSnapNever_ = true; gatherMinuteWarned_ = false; togetherAlive_ = false;
        tierHeldLogged_ = false; tierLowered_ = 0; tierRoomsAt_ = 0;
        keyHeld_.clear(); keyLine_.clear(); keyDoors_.clear(); keyHandSeen_.clear(); keyLoggedDoors_ = keyLoggedLocked_ = -1; keyLineTold_ = false;
        runTierCap_ = CryptsRunCap(cfg_.cryptsMaxTier, lobby_.config().cryptsTier);   // the host's Dungeon tier row, read once a run
    }

    // What this machine's player is doing, to the host (the host notes its own).
    void SendGatherNote(GatherNote n) {
        const uint16_t seq = gatherClock_.seq();
        if (!net_ || !seq) return;
        if (IsHost()) {
            if (gather_.Active() && gather_.seq() == seq) { gather_.OnNote(kHostSlot, n); runBook_.OnNote(kHostSlot, n); }
            HSM_LOG("crypts: %s: %s", MyName().c_str(), GatherNoteLog(n));
            return;
        }
        if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(GatherNoteMsg{n, seq}), true);
    }

    // Host, every tick on any level: the clock, the last kits, then the battle.
    void HostGatherTick() {
        if (cryptResultsAt_ && IsHost() && !crypt::ResultsShowing(NowMs(), cryptResultsAt_)) EndCryptResults();   // Grave Robbers: the results had their time
        if (!gather_.Active()) return;
        const uint32_t now = NowMs();
        const bool timeUp = gather_.LeftMs(now) == 0;
        switch (gather_.Update(now)) {
            case GatherStep::Collect:
                if (timeUp) runTimeUp_ = true;
                HSM_LOG("crypts: %s; collecting the last kits (%d of %d in)", timeUp ? "time is up" : "nobody is still in the Crypts", gather_.Kits(), gather_.Players());
                SendGatherClock(now);
                OwnFinalKit();
                return;
            case GatherStep::Battle:
                if (graveRun_ && gather_.together()) CryptRunResults(); else GatherBattle();
                return;
            case GatherStep::None: break;
        }
        if (now - gatherClockSentAt_ >= kGatherClockEveryMs) SendGatherClock(now);
    }

    void GatherBattle() {
        const std::vector<uint8_t> slots = AllSlots();
        int kits = 0;
        for (uint8_t s : slots) if (auto it = gatherKits_.find(s); it != gatherKits_.end() && !it->second.empty()) ++kits;
        const MatchConfig cfg = lobby_.config();
        if (const std::string map = BattleMapFor(cfg.format, battleMap_); map != battleMap_) {   // the Battle row changed during the gather
            HSM_LOG("crypts: %s does not take %s; the battle goes to %s", battleMap_.c_str(), FormatName(cfg.format).c_str(), map.c_str());
            battleMap_ = map;
        }
        if (gather_.together())
            HSM_LOG("crypt coop: run over (%s): %d got out; Crypt Royale Together goes to the battle on %s", crypt::RunEndName(CryptRunReason()), runBook_.GotOut(), battleMap_.c_str());
        HSM_LOG("crypts: battle on %s, kits for %d of %zu players", battleMap_.c_str(), kits, slots.size());
        SendGatherClock(NowMs());                       // Off: every machine's run is over
        gatherSelf_ = GatherSelf::None;
        gatherClock_.Clear();
        RememberFoes();
        ApplyLobbyScenario(battleMap_);
        adapter_.PrepareFreeModeFight(std::max(savedFoes_, 2));
        HostTravel(battleMap_);
    }

    // Client: the host's clock. A new gather opens this machine's run (or, under a minute left, waits); Collecting asks for
    // the last kit; Off ends it (the Travel to the battle follows).
    void OnGather(const GatherMsg& m) {
        const uint32_t now = NowMs();
        const GatherPhase was = gatherClock_.phase();
        const bool fresh = m.phase == GatherPhase::Gathering && (m.seq != gatherRunSeq_ || gatherSelf_ == GatherSelf::None);
        gatherClock_.Set(now, m.phase, m.leftMs, m.seq, m.together);
        if (m.phase == GatherPhase::Off) {
            if (was != GatherPhase::Off) HSM_LOG("crypts: the gather is over");
            if (gatherSelf_ == GatherSelf::Gathering) SaveCoopCharacter(crypt::Outcome::Inside);   // Co-op Crypts: ended with no results seen
            gatherSelf_ = GatherSelf::None; coopRun_ = false;
            gatherClock_.Clear();
            return;
        }
        if (fresh) {
            gatherRunSeq_ = m.seq;
            graveRun_ = m.together && IsGraveRobbers(lobby_.config()); cryptResultsAt_ = 0;
            coopRun_ = m.together && GatherUntimed(m.leftMs);   // Co-op Crypts: the host's untimed shared run
            if (coopRun_) graveRun_ = true;                  // a Grave Robbers run, whatever this machine's copy of the lobby says yet
            if (coopRun_) HSM_LOG("crypts: Co-op Crypts #%u: together in one shared Crypts, no clock", unsigned(m.seq));
            else HSM_LOG("crypts: gather #%u: %u s left%s", unsigned(m.seq), m.leftMs / 1000, m.together ? ", together in one shared Crypts" : "");
            if (m.together && m.leftMs >= kGatherJoinMinMs) {   // the host's Travel to the shared Crypts follows (a joiner's came first)
                ResetOwnRun();
                gatherSelf_ = GatherSelf::Opening;
                SendGatherNote(GatherNote::Loading);
                if (coopRun_) SendEntryCharacter();
                return;
            }
            if (m.leftMs >= kGatherJoinMinMs) { OpenOwnCrypts(); return; }
            gatherSelf_ = GatherSelf::Waiting;
            SendGatherNote(GatherNote::Waiting);
            HSM_LOG("crypts: under a minute left; waiting in the menu, fighting as a fresh character");
            ui::Notify(notices::Id::CryptsLate);
            return;
        }
        if (m.phase == GatherPhase::Collecting && was == GatherPhase::Gathering) OwnFinalKit();
    }

    // Host: a client's note. Its own load (Loading) gets the load window; any other note ends it.
    void OnGatherNote(uint32_t peerId, uint8_t slot, const GatherNoteMsg& m) {
        if (m.note == GatherNote::Loading) peerSilence_.Loading(peerId, NowMs());
        else peerSilence_.Loaded(peerId, NowMs());
        if (!gather_.Active() || m.seq != gather_.seq()) return;
        gather_.OnNote(slot, m.note);
        runBook_.OnNote(slot, m.note);
        HSM_LOG("crypts: %s: %s", NameOfSlot(slot).c_str(), GatherNoteLog(m.note));
    }

    // Host: a client's kit, as LoadoutChange chunks (checked like any passport). Kept for the battle; no verdict goes back.
    void OnGatherKit(uint8_t slot, std::vector<uint8_t> blob) {
        std::string why;
        if (!CheckPassportSave(blob.data(), blob.size(), &why)) { HSM_LOG("crypts: kit from %s refused: %s", NameOfSlot(slot).c_str(), why.c_str()); return; }
        if (coopRun_ && gather_.TakesEntryKit(slot)) {   // Co-op Crypts: the character this player brings in, dealt at the run's start
            HSM_LOG("crypts co-op: %s brings their crypt character (%zu bytes)", NameOfSlot(slot).c_str(), blob.size());
            entryKits_[slot] = std::move(blob);
            return;
        }
        if (!gather_.TakesKit(slot)) {
            HSM_LOG("crypts: kit from %s dropped: %s", NameOfSlot(slot).c_str(), !gather_.In(slot) ? "not in the gather" : gather_.Done(slot) ? "their run is over" : "not in their Crypts run yet");
            return;
        }
        HSM_LOG("crypts: kit from %s (%zu bytes)%s", NameOfSlot(slot).c_str(), blob.size(), gather_.phase() == GatherPhase::Collecting ? " - final" : "");
        gatherKits_[slot] = std::move(blob);
        gather_.OnKit(slot);
    }

    // Every machine in its Crypts run, every tick: in, the one-minute warning, the exit, a death, the kit.
    void CryptsTick() {
        if (!net_ || !InCryptsRun()) return;
        const uint32_t now = NowMs();
        CryptsTierTick(now);
        UObject* me = adapter_.PlayerWillie(0);
        const bool alive = me && !adapter_.IsDead(me);
        if (gatherSelf_ == GatherSelf::Opening && alive) {
            adapter_.TakeSurfaceFades(); adapter_.TakeDeathScreens();   // counted before this run's player was in: not its own
            gatherSelf_ = GatherSelf::Gathering;
            SendGatherNote(GatherNote::InCrypts);
            HSM_LOG("crypts: in the Crypts (%u s left)", gatherClock_.LeftMs(now) / 1000);
            ui::Notify(notices::Id::CryptsStartApart);
        }
        if (gatherSelf_ != GatherSelf::Gathering) return;
        if (!gatherMinuteWarned_ && gatherClock_.phase() == GatherPhase::Gathering && gatherClock_.LeftMs(now) < 60000) {
            gatherMinuteWarned_ = true;
            ui::Notify(notices::Id::CryptsMinute);
        }
        if (adapter_.TakeSurfaceFades() > 0) { EndOwnRun(GatherSelf::Extracted); return; }
        if (adapter_.TakeDeathScreens() > 0 || (me && adapter_.IsDead(me))) { EndOwnRun(GatherSelf::Died); return; }
        if (KitSnapshotDue(gatherSelf_, alive, now, kitSnapAt_, kitSnapNever_)) OwnKitSnapshot(me, false);
        if (alive) KeyMarkerTick(now, me);
    }

    // Every machine in the shared Crypts (Together), every tick: in once the match is live and this player's fighter is up
    // in its dealt kit (not the level's stock pawn), the one-minute warning, down and back (a fallen player keeps the last kit
    // read alive and comes back in it when a wave is cleared), the kit, the key marker. No exit and no death ends the run
    // there; the layout loader builds the rooms, so there is no dungeon tier to hold.
    void TogetherTick() {
        if (!net_ || !TogetherRun()) return;
        const uint32_t now = NowMs();
        UObject* me = adapter_.PlayerWillie(0);
        const bool live = info_.phase == uint8_t(MatchPhase::Live) && (IsHost() || !ownDeadPending_);
        const bool alive = live && me && !adapter_.IsDead(me);
        if (gatherSelf_ == GatherSelf::Opening && alive) {
            if (graveRun_) { adapter_.TakeSurfaceFades(); adapter_.TakeDeathScreens(); }   // counted before this run's player was in: not its own
            gatherSelf_ = GatherSelf::Gathering;
            SendGatherNote(GatherNote::InCrypts);
            HSM_LOG("crypts: in the shared Crypts (%u s left)", gatherClock_.LeftMs(now) / 1000);
            ui::Notify(notices::Id::CryptsStartTogether);
        }
        if (gatherSelf_ != GatherSelf::Gathering) return;
        if (!gatherMinuteWarned_ && gatherClock_.phase() == GatherPhase::Gathering && gatherClock_.LeftMs(now) < 60000) {
            gatherMinuteWarned_ = true;
            ui::Notify(notices::Id::CryptsMinute);
        }
        if (graveRun_) {                                // Grave Robbers: an exit or a fall ends this player's run, on its own
            if (adapter_.TakeSurfaceFades() > 0) { GraveRunEnds(GatherSelf::Extracted); return; }
            if (live && me && adapter_.IsDead(me)) { GraveRunEnds(GatherSelf::Died); return; }
        }
        if (alive != togetherAlive_) {
            togetherAlive_ = alive;
            HSM_LOG(alive ? "crypts: up in the shared Crypts (kit so far %zu bytes)" : "crypts: down in the shared Crypts - the last kit read is kept (%zu bytes)",
                    gatherKit_.size());
        }
        if (KitSnapshotDue(gatherSelf_, alive, now, kitSnapAt_, kitSnapNever_)) OwnKitSnapshot(me, false);
        if (alive) KeyMarkerTick(now, me);
    }
    // Together: the kit once more before it is locked: read from the living player, else the last one read alive again.
    void TogetherFinalKit() {
        UObject* me = adapter_.PlayerWillie(0);
        if (togetherAlive_ && me && !adapter_.IsDead(me)) OwnKitSnapshot(me, true);
        else SendOwnKit(true);
    }
    // Together, host: a level other than the shared Crypts during the gather (the menu): everyone goes with the Travel, and
    // the run is over before its time: the last kits are collected, then the battle.
    void TogetherHostLeaves(const std::string& level) {
        runHostLeft_ = true;
        if (TogetherRun() && gatherSelf_ == GatherSelf::Gathering) {
            TogetherFinalKit();
            SaveCoopCharacter(crypt::Outcome::Left);
            gatherSelf_ = GatherSelf::Extracted;
            SendGatherNote(GatherNote::Extracted);
        }
        const uint32_t now = NowMs();
        if (!gather_.CollectNow(now)) return;
        HSM_LOG("crypts: the host left the shared Crypts for %s; collecting the last kits (%d of %d in)", level.c_str(), gather_.Kits(), gather_.Players());
        SendGatherClock(now);
    }

    // The key marker (match/hsm_crypts_marker.h, a Discord request): while this machine's player holds a Crypts key, a chip
    // under the pill (KeyChip) names the nearest locked gate door and where it is. Doors are looked for every kKeyScanMs (a full
    // object scan, only while a key is held), their Locked read every kKeyLockMs, the line redone every kKeyLineMs; a
    // door's place is read once. Every class seen in a hand is logged once a run, so a first game shows the key's class.
    static constexpr uint32_t kKeyScanMs = 2000, kKeyLockMs = 500, kKeyLineMs = 100, kKeyLogMs = 5000;
    static constexpr size_t kKeyDoorsMax = 512;
    void KeyMarkerTick(uint32_t now, UObject* me) {
        std::string handR, handL;
        const std::string key = adapter_.HeldCryptsKey(me, &handR, &handL);
        for (const std::string* c : {&handR, &handL})
            if (!c->empty() && keyHandSeen_.size() < 32 && std::find(keyHandSeen_.begin(), keyHandSeen_.end(), *c) == keyHandSeen_.end()) {
                keyHandSeen_.push_back(*c);
                HSM_LOG("crypts: a hand holds %s%s", c->c_str(), IsCryptsKeyClass(*c) ? " (a key)" : "");
            }
        if (key != keyHeld_) {
            if (key.empty()) HSM_LOG("crypts: key put down");
            else HSM_LOG("crypts: key held (%s)", key.c_str());
            if (keyHeld_.empty()) { keyScanAt_ = now - kKeyScanMs; keyLockAt_ = now - kKeyLockMs; keyLineAt_ = now - kKeyLineMs; }   // look at once
            keyHeld_ = key;
        }
        if (keyHeld_.empty()) { keyLine_.clear(); return; }
        if (now - keyScanAt_ >= kKeyScanMs) {
            keyScanAt_ = now;
            std::vector<UObject*> live;
            adapter_.CryptsDoors(live);
            for (UObject* o : live) {
                if (keyDoors_.size() >= kKeyDoorsMax) break;
                if (std::any_of(keyDoors_.begin(), keyDoors_.end(), [o](const KeyDoor& d) { return d.obj == o; })) continue;
                const ue::FVector p = adapter_.ActorLocation(o);
                if (p.x == 0 && p.y == 0 && p.z == 0) continue;   // the location call failed: next scan
                KeyDoor d; d.obj = o; d.index = ObjectIndex(o); d.spot.x = p.x; d.spot.y = p.y; d.spot.z = p.z;
                GetBool(o, "Locked", d.spot.locked);
                keyDoors_.push_back(d);
            }
        }
        if (now - keyLockAt_ >= kKeyLockMs) {
            keyLockAt_ = now;
            keyDoors_.erase(std::remove_if(keyDoors_.begin(), keyDoors_.end(), [this](const KeyDoor& d) { return !adapter_.StillValid(d.obj, d.index); }),
                            keyDoors_.end());   // a room streamed out
            for (KeyDoor& d : keyDoors_) GetBool(d.obj, "Locked", d.spot.locked);
        }
        if (now - keyLineAt_ < kKeyLineMs) return;
        keyLineAt_ = now;
        std::vector<DoorSpot> spots;
        spots.reserve(keyDoors_.size());
        int locked = 0;
        for (const KeyDoor& d : keyDoors_) { spots.push_back(d.spot); locked += d.spot.locked ? 1 : 0; }
        ue::FVector eye{};
        float yaw = 0, pitch = 0;
        const bool view = adapter_.CameraLocation(eye) && adapter_.ControlRotation(0, yaw, pitch);
        if (!view) eye = adapter_.ActorLocation(me);
        keyLine_ = KeyMarkerLine(true, spots, eye.x, eye.y, eye.z, view ? double(yaw) : std::nan(""));
        if (KeyLineNeedsNotice(keyLine_, keyLineTold_)) { keyLineTold_ = true; ui::Notify(notices::Id::CryptsKeyLine); }   // the chip is short; the notice says the rest, once a run
        if ((int(spots.size()) != keyLoggedDoors_ || locked != keyLoggedLocked_) && now - keyLogAt_ >= kKeyLogMs) {
            keyLogAt_ = now; keyLoggedDoors_ = int(spots.size()); keyLoggedLocked_ = locked;
            HSM_LOG("crypts: doors seen %zu, locked %d: \"%s\"", spots.size(), locked, keyLine_.c_str());
        }
    }

    // The Crypts held at the lobby's Dungeon tier (Peasant by default; [mod] crypts_max_tier over it) while this machine's run is open: the
    // director's tier every tick, so every enemy it generates and every room it picks is of the cap or below, and its rooms'
    // tiers every kTierRoomsEveryMs, so the tier it takes from a room walked into is too.
    static constexpr uint32_t kTierRoomsEveryMs = 250;
    void CryptsTierTick(uint32_t now) {
        const uint8_t cap = runTierCap_;
        if (cap >= kCryptsTierTop) return;
        const bool rooms = now - tierRoomsAt_ >= kTierRoomsEveryMs;
        if (rooms) tierRoomsAt_ = now;
        const game::Adapter::CryptsTierHold h = adapter_.HoldCryptsTier(cap, rooms);
        if (h.director && !tierHeldLogged_) {
            tierHeldLogged_ = true;
            if (cfg_.cryptsMaxTier >= 0) HSM_LOG("crypts: the dungeon held at %s (crypts_max_tier=%u on this machine)", TierName(cap), unsigned(cap));
            else HSM_LOG("crypts: the dungeon held at %s (the lobby's Dungeon tier)", TierName(cap));
        }
        if (h.lowered >= 0 && ++tierLowered_ % 20 == 1)
            HSM_LOG("crypts: tier %s brought down to %s (%u time(s), %d room(s))", TierName(h.lowered), TierName(cap), tierLowered_, h.rooms);
    }

    // The kit the living player wears and holds, read as a passport; sent when it changed (force: sent anyway, the last good one
    // if this read fails).
    void OwnKitSnapshot(UObject* me, bool force) {
        kitSnapAt_ = NowMs(); kitSnapNever_ = false;
        std::vector<uint8_t> kit;
        std::string why;
        if (!me || !adapter_.ExportPassportOf(me, kit) || !CheckPassportSave(kit.data(), kit.size(), &why)) {
            if (++kitReadFails_ % 20 == 1) HSM_LOG("crypts: kit not read (%s; %u time(s))", why.empty() ? "no passport" : why.c_str(), kitReadFails_);
            if (force) SendOwnKit(true);
            return;
        }
        gatherKit_ = std::move(kit);
        SendOwnKit(force);
    }

    void SendOwnKit(bool force) {
        if (gatherKit_.empty() || (!force && !KitUploadDue(gatherKit_, gatherKitSent_))) return;
        gatherKitSent_ = gatherKit_;
        size_t carried = 0;
        if (UObject* me = adapter_.PlayerWillie(0)) {
            carried = adapter_.CarriedActors(me).size();
            if (!adapter_.IsDead(me)) kitItems_ = uint8_t(std::min<size_t>(carried, 255));   // a fallen body carries nothing: the last count alive stands
        }
        if (IsHost()) {
            if (!gather_.TakesKit(kHostSlot)) return;
            gatherKits_[kHostSlot] = gatherKit_;
            gather_.OnKit(kHostSlot);
            runBook_.OnItems(kHostSlot, kitItems_);
        } else {
            if (!net_ || !hostPeer_) return;
            if (!SendLoadoutChange(gatherKit_)) { HSM_LOG("crypts: kit too large to send (%zu bytes)", gatherKit_.size()); return; }
            if (TogetherRun()) {                       // PR E: the item count the results screen shows (the host cannot read a passport)
                crypt::CryptRunMsg k; k.kind = crypt::kRunKit; k.seq = gatherClock_.seq(); k.items = kitItems_;
                if (k.seq) net_->Send(hostPeer_, kChanReliable, Encode(k), true);
            }
        }
        HSM_LOG("crypts: kit uploaded (%zu bytes, %zu item(s) carried)%s", gatherKit_.size(), carried, force ? " - final" : "");
    }

    void OwnFinalKit() {
        if (gatherSelf_ != GatherSelf::Gathering) return;
        if (InCryptsRun()) OwnKitSnapshot(adapter_.PlayerWillie(0), true);
        else if (TogetherRun()) TogetherFinalKit();
    }

    // The run is over for this player: an exit locks the kit (read once more), a death keeps the last one read alive.
    void EndOwnRun(GatherSelf how) {
        const bool died = how == GatherSelf::Died;
        if (!died) OwnKitSnapshot(adapter_.PlayerWillie(0), true);
        gatherSelf_ = how;
        SendGatherNote(died ? GatherNote::Died : GatherNote::Extracted);
        HSM_LOG(died ? "crypts: died - kit kept (%zu bytes)" : "crypts: exit reached - kit locked (%zu bytes)", gatherKit_.size());
        if (died) gatherMenuAt_ = NowMs() + 4000;      // the death screen's own button opens the menu too (UI_DED, Play Mode 2)
        const notices::Id line = gatherKit_.empty() ? notices::Id::CryptsEndNothing : died ? notices::Id::CryptsEndDied : notices::Id::CryptsEndOut;
        ui::NoticeClear("crypts-minute"); ui::NoticeClear("crypts-start");   // the run is over: those two are settled
        ui::Notify(line);
    }

    // A level the game opens during a gather (OnOpenLevel): the main menu, to wait in; anything else is refused and the menu
    // opens instead. Leaving the Crypts mid-run ends it: a death (the death screen, a dead body) or an exit (the pause
    // menu's quit too). This machine only: no Travel for the lobby.
    bool GatherLevelOpen(const std::string& level) {
        if (TogetherRun() && gatherSelf_ == GatherSelf::Gathering && IsMenuLevel(level)) {   // Together: leaving the shared Crypts locks the kit
            TogetherFinalKit();
            SaveCoopCharacter(crypt::Outcome::Left);
            gatherSelf_ = GatherSelf::Extracted;
            SendGatherNote(GatherNote::Extracted);
            HSM_LOG("crypts: left the shared Crypts - kit locked (%zu bytes)", gatherKit_.size());
            ui::NoticeClear("crypts-minute"); ui::NoticeClear("crypts-start");   // the run is over: those two are settled
            ui::Notify(notices::Id::CryptsEndOutTogether);
        }
        if (InCryptsRun() && gatherSelf_ == GatherSelf::Gathering) {
            UObject* me = adapter_.PlayerWillie(0);
            EndOwnRun(adapter_.TakeDeathScreens() > 0 || (me && adapter_.IsDead(me)) ? GatherSelf::Died : GatherSelf::Extracted);
        }
        if (!IsMenuLevel(level)) {
            HSM_LOG("crypts: %s not opened during the gather; the main menu instead", level.c_str());
            if (IsSoloLevel(currentLevel_)) gatherMenuAt_ = NowMs() + 500;
            return false;
        }
        gatherMenuAt_ = 0;                              // this is the menu
        SendGatherNote(GatherNote::Loading);
        HSM_LOG("crypts: to the main menu to wait for the battle");
        return true;
    }

    // Opens the main menu when due (after a death, a refused level, or a session that ended mid-run), from the Crypts only.
    void CryptsMenuTick() {
        if (!gatherMenuAt_ || !DueAt(NowMs(), gatherMenuAt_)) return;
        gatherMenuAt_ = 0;
        if (!IsSoloLevel(currentLevel_)) return;
        if (net_ && GatherOn()) SendGatherNote(GatherNote::Loading);
        HSM_LOG("crypts: to the main menu");
        game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    HudScene CryptsHud() {
        HudScene h; h.visible = true;
        h.pill.visible = true;
        h.pill.text = CryptsLine(gatherClock_.phase(), gatherSelf_, gatherClock_.LeftMs(NowMs()), gatherClock_.together(), graveRun_);
        h.chip = KeyChip(gatherSelf_ == GatherSelf::Gathering, !keyHeld_.empty(), keyLine_);   // the key marker: a chip of its own under the pill
        return h;
    }
    // The results board of a shared run (Grave Robbers): one row per player, how their run ended and the things they carried.
    HudScene CryptResultsHud() const {
        HudScene h; h.visible = true;
        h.pill.visible = true;
        h.pill.text = crypt::ResultsTitle(cryptResults_.reason, crypt::GotOutOf(cryptResults_));
        h.board.visible = true; h.board.results = true;
        h.board.title = "CRYPTS RESULTS";
        const uint32_t ran = NowMs() - cryptResultsAt_;
        h.board.footer = ran >= crypt::kRunResultsMs ? std::string() : "Back to the lobby in " + std::to_string((crypt::kRunResultsMs - ran + 999) / 1000) + " s";
        h.board.heads.player = "PLAYER"; h.board.heads.score = "ITEMS";
        for (const crypt::RunRow& r : cryptResults_.rows) {
            BoardRow b; b.name = r.name + " - " + crypt::OutcomeName(r.outcome); b.score = r.items; b.host = r.slot == kHostSlot;
            b.dead = r.outcome != crypt::Outcome::Out;
            b.ink = r.outcome == crypt::Outcome::Out ? style::kBone : style::kIron;
            h.board.rows.push_back(b);
        }
        return h;
    }
    crypt::RunEnd CryptRunReason() const { return runHostLeft_ ? crypt::RunEnd::HostLeft : runTimeUp_ ? crypt::RunEnd::TimeUp : crypt::RunEnd::AllOut; }
    // This player's run in a Grave Robbers run is over: an exit locks the kit (read once more), a fall keeps the last one read alive.
    void GraveRunEnds(GatherSelf how) {
        const bool died = how == GatherSelf::Died;
        TogetherFinalKit();
        SaveCoopCharacter(died ? crypt::Outcome::Down : crypt::Outcome::Out);
        gatherSelf_ = how;
        SendGatherNote(died ? GatherNote::Died : GatherNote::Extracted);
        HSM_LOG(died ? "crypt coop: %s went down - the last kit read alive is kept (%zu bytes, %u item(s))" : "crypt coop: %s reached an exit - kit locked (%zu bytes, %u item(s))",
                MyName().c_str(), gatherKit_.size(), unsigned(kitItems_));
        ui::NoticeClear("crypts-minute"); ui::NoticeClear("crypts-start");
        if (coopRun_)
            ui::Notify(NoticeKind::Info, "CRYPTS", died ? "You fell. Your crypt character is lost, as in the game; the next run starts as a peasant." : "You got out. Your crypt character keeps what you carry for the next run.", "crypts-end");
        else ui::Notify(NoticeKind::Info, "CRYPTS", died ? "You went down. Your run is over; the results show when everyone is out or down." : "You are out with your kit. The results show when everyone is out or down.", "crypts-end");
    }
    // Co-op Crypts: what this run leaves this machine's crypt character with (session/hsm_crypt_character.h), written once a run.
    void SaveCoopCharacter(crypt::Outcome o) {
        if (!coopRun_ || !coopCharSaved_.Take(gatherRunSeq_)) return;
        const crypt::CharAfter a = crypt::CoopCharAfter(o, !gatherKit_.empty());
        HSM_LOG("crypts co-op: run %u, %s: your crypt character is %s", unsigned(gatherRunSeq_), crypt::OutcomeName(o), crypt::CharAfterName(a));
        if (a == crypt::CharAfter::Final) game::cryptschar::Save(adapter_, gatherKit_);
        else if (a == crypt::CharAfter::Blank) {
            std::vector<uint8_t> blank;
            if (adapter_.BlankCryptsKit(blank)) game::cryptschar::Save(adapter_, blank);
            else HSM_LOG("crypts co-op: the blank peasant could not be read; the character file is left as it was");
        }
    }
    // Client, Co-op Crypts: this player's crypt character to the host before the run (the host deals it at the start). None: the
    // host deals the blank peasant.
    void SendEntryCharacter() {
        const std::vector<uint8_t> mine = game::cryptschar::Load(adapter_);
        if (mine.empty()) return;
        if (!SendLoadoutChange(mine)) { HSM_LOG("crypts co-op: crypt character too large to send (%zu bytes); the host deals the blank peasant", mine.size()); return; }
        HSM_LOG("crypts co-op: crypt character sent to the host (%zu bytes)", mine.size());
    }
    // Host: a client's item count for its kit.
    void OnCryptRunKit(uint8_t slot, const crypt::CryptRunMsg& m) {
        if (!gather_.Active() || m.seq != gather_.seq()) return;
        runBook_.OnItems(slot, m.items);
    }
    // Host, Grave Robbers: the last kits are in (or their time is up): the results go to everyone and are shown for a while, then
    // the lobby (EndCryptResults). The host already in the menu (it left): the chat lines are the screen, and the end is at once.
    void CryptRunResults() {
        const crypt::CryptRunMsg m = runBook_.Results(CryptRunReason());
        if (net_) net_->Broadcast(kChanReliable, Encode(m), true);
        ShowCryptResults(m);
        if (!SharedCryptsHere()) EndCryptResults();
    }
    // Every machine: the run's results, in the log and the chat, and (while still in the shared Crypts) on the board.
    void ShowCryptResults(const crypt::CryptRunMsg& m) {
        if (cryptResultsAt_ && cryptResults_.seq == m.seq) return;
        if (gatherSelf_ == GatherSelf::Gathering) SaveCoopCharacter(crypt::Outcome::Inside);   // the run ended with this player still inside
        cryptResults_ = m;
        cryptResultsAt_ = NowMs() ? NowMs() : 1;
        HSM_LOG("crypt coop: run over (%s): %d got out", crypt::RunEndName(m.reason), crypt::GotOutOf(m));
        ui::ShowLine("CRYPTS", style::kBone, crypt::ResultsTitle(m.reason, crypt::GotOutOf(m)));
        for (const crypt::RunRow& r : m.rows) {
            HSM_LOG("crypt coop: result: %s", crypt::RowText(r).c_str());
            ui::ShowLine("CRYPTS", style::kIron, crypt::RowText(r));
        }
        ui::NoticeClear("crypts-minute"); ui::NoticeClear("crypts-start"); ui::NoticeClear("crypts-end");
    }
    // Host: the results had their time (or the host was already gone): the gather is over for everyone and the match goes back to the
    // lobby, the travel BACK TO LOBBY makes.
    void EndCryptResults() {
        HSM_LOG("crypt coop: results over; everyone goes back to the lobby");
        cryptResultsAt_ = 0;
        SendGatherClock(NowMs());                       // Off: every machine's run is over
        gatherSelf_ = GatherSelf::None; gatherOpening_ = false; gatherMenuAt_ = 0;
        gatherClock_.Clear();
        battleMap_.clear(); gatherKits_.clear(); freshKits_.clear(); entryKits_.clear();
        graveRun_ = false; coopRun_ = false;
        if (SharedCryptsHere()) HostTravel(kMenuLevel);   // the host that left already took everyone to the menu
    }
    // Together: the match's HUD with the gather's clock under the pill (at most 80 characters) and the key marker beside it as a
    // chip; before the match's HUD is up, the gather's pill alone.
    void TogetherHud(HudScene& h) {
        if (crypt::ResultsShowing(NowMs(), cryptResultsAt_) && cryptResults_.kind == crypt::kRunResults) { h = CryptResultsHud(); return; }
        if (!h.visible) { h = CryptsHud(); return; }
        const std::string line = CryptsLine(gatherClock_.phase(), gatherSelf_, gatherClock_.LeftMs(NowMs()), true, graveRun_);
        if (!line.empty()) h.info = {true, FitInfo(line), style::kBone, 1, 1};
        h.chip = KeyChip(gatherSelf_ == GatherSelf::Gathering, !keyHeld_.empty(), keyLine_);
    }

    // The lobby's scenario (match/hsm_scenarios.h; no row since 0.9.0, the Blossfechten card and an older host's Brawling carry
    // it): the world settings for the picked map, set on the game instance so the Travel carries them to every client. A pick
    // the map does not offer is Standard. The host's own values come back at the menu.
    void ApplyLobbyScenario(const std::string& mapPath) {
        if (IsServer() || !steamMode() || !lobby_.InLobby() || lobby_.Progression()) return;
        adapter_.RestoreScenario();                     // the last match's scenario goes first: Standard leaves the host's own setup
        // Midday unless the host picked another; a dedicated server's lobby has no row, so its maps keep their own light.
        if (const int day = MapHasDayTime(mapPath) && !lobby_.ServerLobby() ? GameDayTime(lobby_.config().timeOfDay) : -1; day >= 0) {   // the Time of day row
            const bool set = adapter_.ApplyDayTime(day);
            HSM_LOG("scenario: time of day %s on %s (Current FreeMode Time %d)%s", TimeOfDayName(lobby_.config().timeOfDay), mapPath.c_str(), day,
                    set ? "" : ": the game instance has no such field; the map's own light");
        }
        const Scenario sc = EffectiveScenario(mapPath, lobby_.config().scenario);
        if (sc == Scenario::Standard) return;
        const ScenarioWorld w = WorldOf(sc);
        const ScenarioEffects fx = ScenarioEffectsFor(lobby_.config(), mapPath);
        const bool ok = w.loseCondition < 0 || adapter_.ApplyScenario(w);
        HSM_LOG("scenario: %s on %s (lose condition %d; bare %d, blossfechten %d)%s%s", ScenarioName(sc), mapPath.c_str(), w.loseCondition,
                int(fx.bare), int(fx.blossfechten), ok ? "" : ": the game instance has no lose condition field; no fence",
                ScenarioApplies(sc, ScenarioFormatOf(lobby_.config().format)) ? "" : "; this format does not use it: Standard");
    }
    // Brawling (match/hsm_scenarios.h): every body of a lobby match spawns bare, as the Brawl card's Fists do.
    bool ScenarioBare(const MatchConfig& c) const {
        return steamMode() && lobby_.InLobby() && !lobby_.Progression() && ScenarioEffectsFor(c, currentLevel_).bare;
    }
    // Blossfechten (match/hsm_scenarios.h): swords only, no armour. Every body of a lobby match spawns with the game's Blossfechten
    // Gear flag (Adapter::SetBlossfechten: no armour, right hand only), and the host deals each a sword (StartConfig, RegearSlots).
    bool ScenarioBlossfechten(const MatchConfig& c) const {
        return steamMode() && lobby_.InLobby() && !lobby_.Progression() && ScenarioEffectsFor(c, currentLevel_).blossfechten;
    }

    // The lobby's Progression card: the stock Tavern hub with Free Mode off, so the game runs its own Progression
    // (the level manager and OnLevelLoaded key off the GI's "Free Mode Activated").
    void StartProgression() override {
        if (const StartVerdict v = HostStartVerdict(true, true); !v.ok) {
            HSM_LOG("session: not starting Progression: %s", v.text.c_str());
            ui::Notify(notices::StartWhy(v.text));
            return;
        }
        progressionEliminations_.Clear();   // a new career run, including after a host aborted to the lobby
        HSM_LOG("session: starting Progression in the hub");
        adapter_.ClearFreeMode();
        HostTravel(kHubLevel);
    }

    // Before the Half Sword game mode ticks (splash/startup screens), any actor tick answers the bridge with the
    // commands that need no session state.
    // Wall time of one Tick (the pump): our own share of a frame, against the frame time the game mode reports.
    void NoteTickCost(double ms) {
        lastTickMs_ = ms;
        if (!sampling_ || tickMs_.size() >= kFrameSamples) return;
        if (tickMs_.empty()) {   // the window starts: VM and ProcessEvent hook time from here
            vmNsAtWindow_ = GetScriptHookStats().hookNs;
            const ProcessEventHookStats pe = GetProcessEventHookStats();
            peNsAtWindow_ = pe.hookNs;
            peCallsAtWindow_ = pe.calls;
            peAllAtWindow_ = pe.all;
            const ReflectionCacheStats rc = GetReflectionCacheStats();
            lookupsAtWindow_ = rc.hits + rc.misses;
            lookupMissesAtWindow_ = rc.misses;
        }
        tickMs_.push_back(ms);
    }

    // The pump's cost by part, summed over the frames of a health window (as tickMs_ samples them): which of our own
    // parts grows when the frames slow down. Each part's time includes the game code it runs (a replayed claim's Get
    // Damage counts under claims, a stand-in's native cut under severs or net).
    enum PumpPart : uint8_t { kPumpNet, kPumpStreams, kPumpServo, kPumpClaims, kPumpSevers, kPumpGore, kPumpGrabs, kPumpProps,
                              kPumpEquip, kPumpMatch, kPumpHandOff, kPumpDrive, kPumpParts };
    static constexpr const char* kPumpNames[kPumpParts] = {"net", "streams", "servo", "claims", "severs", "gore", "grabs",
                                                           "props", "equip", "match", "handoff", "drive"};
    static constexpr const char* kPumpScopes[kPumpParts] = {"HSMMod pump: net", "HSMMod pump: streams", "HSMMod pump: servo",
        "HSMMod pump: claims", "HSMMod pump: severs", "HSMMod pump: gore", "HSMMod pump: grabs", "HSMMod pump: props",
        "HSMMod pump: equip", "HSMMod pump: match", "HSMMod pump: handoff", "HSMMod pump: drive"};
    template <class F> void Timed(PumpPart part, F&& f) {
        ue::prof::Scope scope(kPumpScopes[part], ue::prof::Kind::kMod);
        if (!sampling_ || tickMs_.size() >= kFrameSamples) { f(); return; }
        const ReflectionCacheStats r0 = GetReflectionCacheStats();
        const auto t0 = std::chrono::steady_clock::now();
        f();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const ReflectionCacheStats r1 = GetReflectionCacheStats();
        pumpLookups_[part] += (r1.hits + r1.misses) - (r0.hits + r0.misses);
        pumpMs_[part] += ms;
        pumpMaxMs_[part] = std::max(pumpMaxMs_[part], ms);
    }
    void ClearPumpCost() { tickPartMs_.fill(0); pumpMs_.fill(0); pumpMaxMs_.fill(0); pumpLookups_.fill(0); driveFed_ = driveSkipped_ = 0; }

    // " | pump ms/frame: net A streams B ... (max P x ms)": P is the part with the longest single run in the window.
    std::string PumpLine(double frames) const {
        const auto& kNames = kPumpNames;
        std::string line = " | pump ms/frame (and lookups/frame):";
        char b[64];
        size_t worst = 0;
        for (size_t i = 0; i < kPumpParts; ++i) {
            // "/N": reflection lookups per frame made inside that part (FindFunction/FindProperty/Call by name).
            std::snprintf(b, sizeof b, " %s %.2f/%.0f", kNames[i], pumpMs_[i] / frames, double(pumpLookups_[i]) / frames);
            line += b;
            if (pumpMaxMs_[i] > pumpMaxMs_[worst]) worst = i;
        }
        std::snprintf(b, sizeof b, " (max %s %.1f ms)", kNames[worst], pumpMaxMs_[worst]);
        return line + b;
    }

    // The profiler's hotkey and frame mark (every game mode tick; PumpAgentEarly polls the key, every 50 ms, while none ticks).
    void ProfilerTick(bool frame) {
        std::string msg = frame ? ue::prof::Frame() : std::string();
        if (msg.empty() && !ui::Typing() && !game::fetchlink::KeysHeld()) msg = ue::prof::PollHotkey();
        ShowProfilerMessage(msg);
    }
    void ShowProfilerMessage(const std::string& msg) {
        if (msg.empty()) return;
        MessageBeep(ue::prof::Recording() ? MB_ICONASTERISK : MB_OK);
        ui::Notify(notices::Plain(NoticeKind::Info, "PROFILER", msg, "profiler"));
    }

    void PumpAgentEarly() {
        uint32_t now = NowMs();
        if (now - lastModeTick_ < 1000 || now - lastEarlyPump_ < 50) return;
        lastEarlyPump_ = now;
        ProfilerTick(false);
        // Paused game (actors frozen, widgets still tick) in a level we already know: the full command set is safe.
        if (lastGameMode_ && ObjectAt(lastGameModeIndex_) == lastGameMode_ && adapter_.World() == lastGameMode_) {   // never reads a freed mode
            // Leave to Main Menu from the pause menu: the mode does not tick, so LeaveSession's grace ends here.
            if (leaveDueAt_ && int32_t(now - leaveDueAt_) >= 0) { HSM_LOG("session: the grace to leave ended while paused"); FinishLeave(); return; }
            agent::Tick([this](const AgentCommand& c) { return HandleAgent(c); });
            return;
        }
        agent::Tick([this](const AgentCommand& c) {
            if (c.verb == "ping") return std::string("{\"ok\":true,\"early\":true}");
            if (c.verb == "widgets") return WidgetsJson();
            if (c.verb == "exec" || c.verb == "shot") { AgentCommand x = c; return HandleAgent(x); }
            if (c.verb == "prof") return ue::prof::Command(c.args);
            return std::string("{\"ok\":false,\"error\":\"game mode not ticking yet; try widgets/key/click/exec\"}");
        });
    }

    // Owner sync: the pause menu pauses the world (Esc: Willie_BP.cpp:17826-17830 opens UI_Pause_Eng, whose Construct pauses),
    // which stops the GameMode tick and with it this player's stream. The others saw them freeze, and a client whose host
    // paused went back to the main menu after 7 s (logs 4, 7, 8). The check in Tick cannot see a pause that outlasts the
    // frame; widgets still tick while paused (UI_Pause_Eng has its own Tick), so one of them lifts it. The menu stays
    // open. Esc while it is open: Willie's pause action (it checks only IsGamePaused) opens a second menu, but both
    // menus' Ticks see Esc held that frame and close, so Esc still closes the menu.
    void LiftPauseFromWidgetTick() {
        const uint32_t now = NowMs();
        if (!pauseLiftArmed_ || now - lastModeTick_ < 200 || now - lastPauseCheck_ < 50) return;
        lastPauseCheck_ = now;
        if (!(lastGameMode_ && ObjectAt(lastGameModeIndex_) == lastGameMode_ && adapter_.World() == lastGameMode_)) return;
        if (!adapter_.GamePaused()) return;
        adapter_.SetGamePaused(false);
        if (++unpaused_ % 100 == 1) HSM_LOG("session: game paused (pause menu?) during an owner-sync match; unpaused (%u time(s))", unpaused_);
    }

    // The pause menu's REPORT A BUG button (ui/pause.h): in a session fight with reports on. A click closes the menu as its
    // Continue does and opens the chat with "/bug " typed. Called from the game mode tick and from the widgets' Tick hook (a
    // paused world stops the first), so it throttles itself.
    void PauseReportTick() {
        const uint32_t now = NowMs();
        if (now - lastPauseButton_ < 30) return;
        lastPauseButton_ = now;
        if (!selfTestOk_ || !(lastGameMode_ && ObjectAt(lastGameModeIndex_) == lastGameMode_ && adapter_.World() == lastGameMode_)) return;
        UObject* menu = adapter_.PauseMenu();
        if (!menu) { ui::PauseMenuTick(nullptr, nullptr, false); return; }
        const bool fight = InFightLevel();
        switch (ui::PauseMenuTick(menu, InSession() && fight ? this : nullptr, report::Enabled() && net_ && fight)) {
            case ui::PauseAction::None: return;
            case ui::PauseAction::Resume:
                adapter_.ContinueFromPauseMenu();
                return;
            case ui::PauseAction::ReportBug:
                HSM_LOG("session: pause menu REPORT A BUG clicked");
                adapter_.ContinueFromPauseMenu();
                ui::ChatOpenWith("/bug ");
                return;
            case ui::PauseAction::Leave:
                adapter_.ContinueFromPauseMenu();
                LeaveSession();
                return;
        }
    }

    // In a session match Esc opens the mod's own pause panel (ui/pause_panel.h) in place of the game's pause menu.
    // The game's Esc toggle (Willie_BP InpActEvt_Pause_) is blocked by BlockPauseInput while the panel is built on the HUD, so
    // a press is seen two ways: the key edge read from the OS, and the blocked event (which P and the gamepad's Start also
    // make). match/hsm_input_mode.h says whose the press is; each one is logged once. Nothing here runs outside a session match.
    void ModPauseTick() {
        const uint32_t now = NowMs();
        if (quitDesktopAt_ && QuitDesktopDue(saveGuard_.Blocking(), now - quitDesktopAt_)) {   // QUIT TO DESKTOP: the save is back (or the cap)
            HSM_LOG("pause: closing the game (QUIT TO DESKTOP, %u ms after leaving)", unsigned(now - quitDesktopAt_));
            quitDesktopAt_ = 0;
            quitRequested_ = true; quitWhy_ = "QUIT TO DESKTOP in the pause panel";
        }
        const bool pauseEvent = std::exchange(escPauseEvent_, false);
        if (!modPauseMatch_) {
            if (modPanel_ || adapter_.SettingsVisit().Active() || loadoutVisit_) CloseModPanel("no longer in a session match");
            ui::PausePanelTick(*this, {});
            return;
        }
        const bool chat = ui::Typing(), textBox = ui::MenuTyping(), fetch = game::fetchlink::KeysHeld(), lobby = ui::PanelOpen();
        auto& visit = adapter_.SettingsVisit();
        const bool settings = visit.Active() || adapter_.SettingsScreenOpen();
        if (visit.Active()) {
            const bool back = visit.state() == PauseSettingsVisit::State::Panel;
            if (visit.state() == PauseSettingsVisit::State::Stock) {
                CloseModPanel("stock pause took over on Back");
            } else if (back || (now - settingsVisitAt_ > 1500 && !adapter_.SettingsScreenOpen())) {
                visit.Close();
                HSM_LOG("pause: back from the game's settings (%s); the panel shows again", back ? "Back" : "the screen closed");
            }
        }
        const bool esc = escPress_.Step(ui::mp::KeyDown(VK_ESCAPE), pauseEvent, now);
        if (loadoutVisit_) {    // the LOADOUT trial: Esc is the way out of the game's inventory screen, whatever it does here
            const LoadoutVisitEnd end = LoadoutVisitEnds(adapter_.ScreenUp(loadoutScreen_, loadoutScreenIndex_), esc, now - loadoutVisitAt_);
            if (end != LoadoutVisitEnd::None) EndLoadoutVisit(end);
        } else if (esc) {
            EscContext c;
            c.sessionMatch = modPauseMatch_;
            c.panelReady = ui::PausePanelReady();
            c.stockPauseOpen = adapter_.PauseMenu() != nullptr;
            // Results ends the camera handoff, but a benched player can still have no pawn to handle Esc.
            const bool watching = spectateEngaged_ || info_.phase == uint8_t(MatchPhase::Results);
            c.spectatorWithoutPawn = !c.panelReady && localFighter_ && watching && !adapter_.PlayerWillie(0);
            c.chatOpen = chat || escBusyWas_[0]; c.textFocused = textBox || escBusyWas_[1]; c.fetchMenu = fetch || escBusyWas_[2];
            c.lobbyPage = lobby || escBusyWas_[3]; c.settingsScreen = settings || escBusyWas_[4]; c.panelOpen = modPanel_;
            c.dropdownOpen = ui::DropdownOpen() || escBusyWas_[5];   // an open list takes the key and closes
            const EscOwner owner = EscOwnerOf(c);
            if (!c.panelReady && owner == EscOwner::Game) HSM_LOG("pause: Esc -> the game's menu (the mod panel is not on the HUD yet)");
            else if (owner != EscOwner::Game && owner != EscOwner::ClosePanel) HSM_LOG("pause: Esc -> %s", owner == EscOwner::Fetch && photoOn_.load() ? "photo mode (the key is its screen's)" : EscOwnerText(owner));
            if (owner == EscOwner::Dropdown) ui::CloseDropdowns("esc");
            if (owner == EscOwner::OpenStockMenu) adapter_.OpenStockScreen(game::Adapter::kStockPauseClassPath);
            else if (owner == EscOwner::OpenPanel) OpenModPanel();
            else if (owner == EscOwner::ClosePanel && !ui::CancelPauseBinding()) CloseModPanel("Esc");
        }
        escBusyWas_[0] = chat; escBusyWas_[1] = textBox; escBusyWas_[2] = fetch; escBusyWas_[3] = lobby; escBusyWas_[4] = settings;
        escBusyWas_[5] = ui::DropdownOpen();
        ui::PausePanelWant want;
        want.match = true; want.open = modPanel_; want.hidden = visit.Active() || loadoutVisit_;
        want.reportOn = report::Enabled() && net_ && InFightLevel();
        want.loadoutTrial = cfg_.loadoutTrial;
        want.host = IsHost();                                      // BACK TO LOBBY: the host takes everyone back, a guest leaves its own match
        want.lobby = steamMode() && lobby_.InLobby();              // ... where a lobby is kept
        want.cryptsRun = GatherOn();                               // ... and not during a Crypts run: its battle follows
        want.coop = oneFight_ || lobby_.Progression();             // ... and a guest not in a Progression fight (the host's Travel works there)
        if (const std::optional<PauseButton> b = ui::PausePanelTick(*this, want)) PausePanelAction(*b);
    }
    void OpenModPanel() {
        modPanel_ = true;
        adapter_.SetModPanelOpen(true);   // the pause menu for the input-mode logic: the cursor shows, the game's input comes back on close
    }
    void CloseModPanel(const char* why) {
        if (!modPanel_ && !adapter_.SettingsVisit().Active() && !loadoutVisit_) return;
        if (loadoutVisit_) EndLoadoutVisit(LoadoutVisitEnd::None);   // the panel goes: the trial's screen goes with it
        modPanel_ = false; adapter_.SettingsVisit().Close();
        adapter_.SetModPanelOpen(false);
        HSM_LOG("pause: panel closed (%s)", why);
    }

    // loadout_trial=1: LOADOUT opens the game's own inventory screen over the match, to see what it does outside the
    // Tavern. What is known from the game's Blueprint (UI_Tavern_Inventory PreConstruct and its exit): it possesses the
    // BP_FreeCamera tagged 'Inventory' and dresses the Willie_BP_DressUp tagged 'Inventory', both placed in the Tavern
    // level; with neither in an arena it possesses nothing, which takes the controller off the player's fighter, so the
    // fighter is possessed again here. In Free Mode (a lobby fight is one) it edits Free Mode Player Character 1 and shows
    // the Free Mode height and weight sliders. Its exit saves the game and makes the Tavern's hub menu, which is swallowed
    // (Adapter::SwallowTavernHub, on in a session match whenever the trial is). Every step is logged under "loadout trial:".
    static constexpr const char* kInventoryScreenPath = "/Game/UI/Tavern/UI_Tavern_Inventory.UI_Tavern_Inventory_C";
    void OpenLoadoutTrial() {
        UObject* me = adapter_.PlayerWillie(0);
        HSM_LOG("loadout trial: opening %s in %s (Free Mode %s, my fighter %s)", kInventoryScreenPath, currentLevel_.c_str(),
                adapter_.FreeModeActive() ? "on" : "OFF", me ? ObjectName(me).c_str() : "none");
        UObject* w = adapter_.OpenStockScreen(kInventoryScreenPath);
        if (!w) {
            HSM_LOG("loadout trial: the game's inventory screen would not open");
            ui::Notify(notices::Id::InventoryFailed);
            return;
        }
        loadoutVisit_ = true; loadoutVisitAt_ = NowMs();
        loadoutScreen_ = w; loadoutScreenIndex_ = ObjectIndex(w);
        loadoutPawn_ = me; loadoutPawnIndex_ = me ? ObjectIndex(me) : 0;
        if (me && adapter_.PlayerWillie(0) != me) {
            const bool back = adapter_.PossessLocal(me);
            HSM_LOG("loadout trial: the screen took the controller off my fighter (it possesses the Tavern's camera; there is none here); possessed again: %s",
                    back ? "yes" : "NO");
        } else HSM_LOG("loadout trial: my fighter is still mine after the screen opened");
        HSM_LOG("loadout trial: the screen is %s. Esc, or its own exit, closes it", adapter_.ScreenUp(w, loadoutScreenIndex_) ? "on screen" : "not in the viewport yet");
    }
    // The visit is over: the screen comes down if it is still up, the fighter is the player's again, and the edited
    // loadout goes where CHANGE LOADOUT sends it (its own rules apply: own gear, not while alive in a fight).
    void EndLoadoutVisit(LoadoutVisitEnd end) {
        if (!loadoutVisit_) return;
        loadoutVisit_ = false;
        const bool up = adapter_.ScreenUp(loadoutScreen_, loadoutScreenIndex_);
        if (up) adapter_.CloseScreen(loadoutScreen_, loadoutScreenIndex_);
        const uint32_t hubs = adapter_.TakeHubSwallowed();
        const char* mine = "still mine";
        if (!adapter_.PlayerWillie(0)) {
            if (loadoutPawn_ && adapter_.StillValid(loadoutPawn_, loadoutPawnIndex_)) mine = adapter_.PossessLocal(loadoutPawn_) ? "possessed again" : "NOT possessed (Possess did not take)";
            else mine = "gone (no fighter to possess)";
        }
        HSM_LOG("loadout trial: closed after %u ms (%s): the screen was %s, %u Tavern hub menu(s) swallowed, my fighter: %s",
                unsigned(NowMs() - loadoutVisitAt_), end == LoadoutVisitEnd::None ? "the panel closed" : LoadoutVisitEndText(end),
                up ? "taken down by the mod" : "already gone", unsigned(hubs), mine);
        loadoutScreen_ = nullptr; loadoutPawn_ = nullptr;
        if (end == LoadoutVisitEnd::None || !net_) {   // the panel closed with the match: there is no kit to ask for
            HSM_LOG("loadout trial: no CHANGE LOADOUT (the visit ended with the match)");
            return;
        }
        const std::string line = ChangeLoadout();
        HSM_LOG("loadout trial: CHANGE LOADOUT after the visit: %s", line.empty() ? "(no answer)" : line.c_str());
    }
    // What a pause panel button does (the panel's own pages, PLAYERS and MOD SETTINGS, never get here).
    void PausePanelAction(PauseButton b) {
        switch (b) {
            case PauseButton::Resume:
                CloseModPanel("RESUME");
                break;
            case PauseButton::Loadout:   // only shown with loadout_trial=1
                if (cfg_.loadoutTrial) OpenLoadoutTrial();
                break;
            case PauseButton::ChangeLoadout:   // the panel stays; the answer is a notice (key "loadout")
                HSM_LOG("pause: CHANGE LOADOUT: %s", ChangeLoadout().c_str());
                break;
            case PauseButton::GameSettings:
                adapter_.SettingsVisit().Begin();
                if (adapter_.OpenStockScreen("/Game/UI/UI_DisplaySettings2.UI_DisplaySettings2_C", game::Adapter::kStockPauseClassPath)) {
                    settingsVisitAt_ = NowMs();
                } else {
                    adapter_.SettingsVisit().Close();
                    HSM_LOG("pause: GAME SETTINGS: the game's settings screen would not open");
                    ui::Notify(notices::Id::SettingsFailed);
                }
                break;
            case PauseButton::ReportBug:
                CloseModPanel("REPORT A BUG");
                ui::ChatOpenWith("/bug ");
                break;
            case PauseButton::BackToLobby:
                CloseModPanel("BACK TO LOBBY");
                if (IsHost()) HostBackToLobby(); else GuestBackToLobby();
                break;
            case PauseButton::LeaveToMainMenu:   // the game's own button also saves the career; a session fight never touched it (the save guard)
                CloseModPanel("LEAVE TO MAIN MENU");
                LeaveSession();
                break;
            case PauseButton::QuitDesktop:
                CloseModPanel("QUIT TO DESKTOP");
                LeaveSession();
                quitDesktopAt_ = NowMs() ? NowMs() : 1;
                break;
            default:
                break;
        }
    }

    // BACK TO LOBBY (the host's button): the match ends for everyone and every machine is in the menu level again, the lobby and
    // the network kept. It is the travel the dedicated server makes when it empties (ServerFlowTick): OnOpenLevel tells the lobby
    // "menu" and sends the Travel, each client follows it (FollowTravel) and OnLevelLoaded opens the lobby page on every machine.
    // Not during a Crypts run (the panel dims the button, PauseRowOf): the gather carries on to its battle, so the travel would
    // open the host's menu alone (Apart) or end in the battle within seconds (Together), never a lobby for everyone.
    void HostBackToLobby() {
        if (!IsHost() || !steamMode() || !lobby_.InLobby()) { HSM_LOG("pause: BACK TO LOBBY: this machine does not host a lobby; nothing done"); return; }
        if (GatherOn()) { HSM_LOG("pause: BACK TO LOBBY: a Crypts run is on; nothing done"); return; }
        HSM_LOG("pause: BACK TO LOBBY: travelling %zu player(s) to the menu, the lobby kept", roster_.size() + 1);
        HostTravel(kMenuLevel);
    }

    // BACK TO LOBBY (a guest's button, protocol rev 49): this guest leaves the match alone. The host benches its slot
    // (OnBackToLobby, session/hsm_bench.h) and this machine opens the menu level with the Steam lobby and the host connection
    // kept (no LeaveSession): OnLevelLoaded opens the lobby page, and the host's next Travel brings it back into a match. The panel
    // dims the button where it cannot work (BackToLobbyBlock): no lobby, a Crypts run, a Progression fight.
    void GuestBackToLobby() {
        const BackBlock block = BackToLobbyBlock(false, steamMode() && lobby_.InLobby(), GatherOn(), oneFight_ || lobby_.Progression());
        if (IsHost() || !net_ || !welcomed_ || !hostPeer_ || !travelSeq_ || !MatchLevel() || block != BackBlock::None) {
            HSM_LOG("pause: BACK TO LOBBY: not a guest in a match here (block %d); nothing done", int(block));
            return;
        }
        BackToLobbyMsg m; m.seq = travelSeq_;
        net_->Send(hostPeer_, kChanReliable, Encode(m), true);
        benchedFrom_ = currentLevel_; pendingLevel_ = kMenuLevel;
        HSM_LOG("pause: BACK TO LOBBY: leaving %s for the lobby (travel #%u); the lobby and the host kept", currentLevel_.c_str(), m.seq);
        game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    std::string WidgetsJson() {
        std::string j = "{\"ok\":true,\"widgets\":[";
        bool first = true;
        UClass* uw = FindClass("UserWidget");
        for (int32_t i = 0, n = ObjectCount(); i < n && uw; ++i) {
            UObject* o = ObjectAt(i);
            if (!o || IsDefaultObject(o) || !IsA(o, uw)) continue;
            Call v(o, "IsInViewport");
            if (!v.invoke() || !v.get<bool>("ReturnValue")) continue;
            j += (first ? "" : ",") + JsonString(ObjectName(reinterpret_cast<UObject*>(ClassOf(o))));
            first = false;
        }
        return j + "]}";
    }

    // #1147 (freezes on hard hits): a frame over 100 ms in a fight is logged with HSMMod's own pump time of the frame
    // before and the fight messages that arrived in it (hits, severs, spawns), so a long frame shows whether it followed
    // a burst of severs or blood, a spawn, or none of ours. At most one line every 2 s and 40 a level.
    struct FrameMsgs { uint16_t hits = 0, severClaims = 0, severNotices = 0, stuck = 0, fx = 0, spawns = 0, kills = 0, other = 0; };
    void CountFrameMsg(MsgType t) {
        FrameMsgs& m = frameMsgs_;
        uint16_t& c = t == MsgType::HitClaim ? m.hits : t == MsgType::SeverClaim ? m.severClaims : t == MsgType::SeverNotice ? m.severNotices
                    : t == MsgType::StuckBlade ? m.stuck : t == MsgType::PaintFx ? m.fx : t == MsgType::Spawn ? m.spawns
                    : t == MsgType::Kill ? m.kills : m.other;
        if (c < UINT16_MAX) ++c;
    }
    void NoteLongFrame() {
        const auto nowWall = std::chrono::steady_clock::now();
        const double frameMs = longFrameWall_.time_since_epoch().count() == 0 ? 0.0
                             : std::chrono::duration<double, std::milli>(nowWall - longFrameWall_).count();
        longFrameWall_ = nowWall;
        const FrameMsgs m = frameMsgs_;
        frameMsgs_ = {};
        if (longFrameLevel_ != currentLevel_) { longFrameLevel_ = currentLevel_; longFrameLogs_ = 0; }
        if (!net_ || !InFightLevel() || frameMs < 100.0 || longFrameLogs_ >= 40) return;
        const uint32_t now = NowMs();
        if (longFrameAt_ && now - longFrameAt_ < 2000) return;
        longFrameAt_ = now;
        ++longFrameLogs_;
        HSM_LOG("frame: long frame %.0f ms (HSMMod pump %.1f ms the frame before; arrived in it: %u hit claim(s), %u sever claim(s), "
                "%u sever notice(s), %u stuck blade(s), %u fx, %u spawn(s), %u kill(s), %u other)%s",
                frameMs, lastTickMs_, m.hits, m.severClaims, m.severNotices, m.stuck, m.fx, m.spawns, m.kills, m.other,
                longFrameLogs_ == 40 ? "; no more long frames are logged on this level" : "");
    }

    void Tick(UObject* gameMode, float dt) {
        game::worldctx::NoteTicking(gameMode);   // first: the world context every mod call below checks (public #855)
        lastModeTick_ = NowMs();
        NoteLongFrame();
        fighterOfFrame_.clear();
        spawnIgnoreState_ = SpawnIgnoreState::InTick;
        struct EndOfTick { SpawnIgnoreState& s; ~EndOfTick() { s = SpawnIgnoreState::Outside; } } endOfTick{spawnIgnoreState_};
        // P1-1 phase A: what the tick's unreliable streams held back for one packet per peer leaves with the tick, on every return path.
        struct FlushAtEnd { SessionImpl& s; ~FlushAtEnd() { s.TickEndNet(); } } flushAtEnd{*this};
        sampling_ = net_ && InFightLevel();                               // sampled only where the health line is logged
        if (!sampling_) { frameMs_.clear(); tickMs_.clear(); ClearPumpCost(); }
        else if (frameMs_.size() < kFrameSamples) frameMs_.push_back(double(dt) * 1000.0);
        if (!selfTested_) {
            selfTested_ = true;
            selfTestOk_ = SelfTest();
            test::Begin(selfTestOk_);
            if (!selfTestOk_) { HSM_LOG("session: self-test failed; disabling multiplayer for this run"); ResetNetwork("self-test failed"); return; }
            InstallClientSuppression();
            game::StartGameCheck(cfg_.gameCheckTest);   // the game names this HSMMod uses, against this build
            game::InstallTravelHook([this](const std::string& l, bool a, const std::string& o) { return OnOpenLevel(l, a, o); });
            if (cfg_.armorMeshCopy) game::InstallMeshMergeGuard();   // before any fight's armour is built, in single player too
            else HSM_LOG("session: merged armour is left as the game makes it (armor_mesh_copy=0)");
            vmHookAskedAt_ = NowMs();
        }
        if (!selfTestOk_) return;
        if (leaveDueAt_ && int32_t(NowMs() - leaveDueAt_) >= 0) { FinishLeave(); return; }   // LeaveSession's grace is over
        InstallVmHook(false);
        game::GameCheckTick();
        // Fetch (dsound.dll) on the link page: what this mod is doing, in the menus and solo play too, and whether Fetch's
        // menu has the keyboard, before any of the mod's keys are read below (gameplay/fetch_link.h).
        {
            interop::HsmFacts link;
            link.inLobby = lobby_.InLobby(); link.joined = InSession(); link.isHost = IsHost(); link.hostPhysics = HostPhysics();
            link.typing = ui::Typing() || ui::MenuTyping();
            // HS Enhancer gets no input while one of the mod's text boxes is open; its open menu holds the mod's keys (#1290).
            enhancer::hold::Share(cfg_.hseShareKeys);
            enhancer::hold::Typing(link.typing);
            const uint32_t now = NowMs();
            game::fetchlink::Tick(link, now - std::exchange(lastLinkMs_, now));
        }
        // Where the rest of the tick goes: the pump parts cover about 1 ms a frame of a mod tick that averaged 3 to 8 ms in the
        // 2026-11-05 playtest. Each lap adds the time since the last one to its part (only while the health line samples).
        TickLaps laps(*this);
        if (steamMode()) { lobby_.Tick(); game::modpack::Tick(lobby_); game::modrules::LobbyTick(lobby_); }
        game::modrules::HoldTick(lobby_);   // HS Enhancer's keys held while joining, or in, a lobby that blocks it
        if (steamMode()) { RegionTick(); PresenceTick(); }
        if (steamMode()) MigrationTick();
        if (SteamServer()) ServerLobbyTick();
        // Level change first: everything after this point must use the current world, never the old game mode.
        bool levelChanged = gameMode != lastGameMode_;
        laps.Lap(TickPart::Lobby);
        if (levelChanged) FlushReflectionCache();     // the old level's classes are gone (again each retry: harmless)
        if (levelChanged) ShowProfilerMessage(ue::prof::StopCapture());
        if (!adapter_.Resolve(gameMode)) return;     // retried next tick, with the level change still pending
        if (levelChanged) { lastGameMode_ = gameMode; lastGameModeIndex_ = ObjectIndex(gameMode); OnLevelLoaded(); }
        if (joinSoundDue_) {
            joinSoundDue_ = false;
            if (levelChanged) HSM_LOG("session: a member joined during the level change; the join sound plays in the new level");
            adapter_.PlayUiSound("ButtonSound");
        }
        inFight_ = InFightLevel();
        if (inFight_ != delayFight_) { delayFight_ = inFight_; AdoptMatchDelay(); }   // rev 42: fixed for the whole fight
        if (hostPending_) { hostPending_ = false; if (!ScriptHookMissing()) BecomeHost(); }
        agent::Tick([this](const AgentCommand& c) { return HandleAgent(c); });
        AutoRun();
        if (!inFight_ && menuInputAt_ && NowMs() >= menuInputAt_) {   // twice: after the menu level's own setup, then once more
            const bool first = !menuInputRepeat_;
            const bool done = first ? adapter_.MenuInputBack() : (adapter_.ShowPauseCursor(), true);
            menuInputAt_ = first && done ? NowMs() + 2000 : 0;
            menuInputRepeat_ = first && done;
            if (done) HSM_LOG("session: menu level: cursor and UI input given back");
        }
        TickWolverineReload();
        laps.Lap(TickPart::Setup);
        if (!inFight_) ui::Tick(*this, gameMode);   // the main menu exists only in menu levels (its scan walks every object)
        else if (FighterLevel()) ui::LeaveMenus();
        laps.Lap(TickPart::Menu);
        if (net_ && FighterLevel()) { TickOwnBuild(); TickStockFlags(); }
        if (FighterLevel()) { ClassStatsTick(); GuestClassTick(); ClassLookTick(); ChaosStatsNotice(); }
        EnsureLocalFighter();
        test::Tick(adapter_, InFightLevel(), dt);
        laps.Lap(TickPart::Fighter);
        if (cfg_.record) recorder_.Tick(adapter_, gameMode, FighterLevel(), currentLevel_, adapter_.PlayerWillie(0), dt);
        laps.Lap(TickPart::Recorder);
        ApplyHeldInput();
        if (mirror_.Active() && net_) mirror_.Command({"off"}, adapter_, true, InFightLevel());   // offline bench only
        mirror_.Tick(adapter_, dt);
        TwinTick(dt);
        if (net_ && FighterLevel() && frameFloor_.Push(double(dt) * 1000.0, game::SteadyNowMs())) {   // rev 42: min_fps
            char b[160];
            std::snprintf(b, sizeof b, "Your frame rate is %.0f FPS, under %d: the others see your fighter in bigger steps.",
                          frameFloor_.LastFps(), frameFloor_.MinFps());
            HSM_LOG("session: %s", b);
            ui::Notify(notices::FrameRate(frameFloor_.LastFps(), frameFloor_.MinFps()));
        }
        InputProbeTick();
        bool joined = net_ && (steamMode() ? lobby_.InLobby() : true);
        game::TickPaintDefer();
        adapter_.TickDeferredDestroys();
        if (const uint32_t now = NowMs(); now - paintCensusAtMs_ >= 5000) {   // crash family E1: the queue's state for a crash line
            paintCensusAtMs_ = now;
            if (std::string line = adapter_.PaintQueueCensus(); !line.empty()) NoteLastPaintCensus(line.c_str() + 3);   // without " | "
        }
        laps.Lap(TickPart::Inputs);   // the guards part was 1.7 ms a frame in 0.8.x and beta3 logs, idle too: split to find out why
        saveGuard_.Tick(adapter_, joined, MatchLevel(),   // a session never touches the player's own save; a Crypts run holds it too
                        hsm::session::GuardHoldsLevel(MatchLevel(), IsSoloLevel(currentLevel_)));
        laps.Lap(TickPart::Save);
        game::TickDamagePin(joined, SessionDamage(), IsHost());       // one player damage for everyone, the host's
        if (!(joined && !IsHost() && game::cryptslayout::CoopLive() && game::cryptslayout::Loading()))   // #3846: not before the shared Crypts rooms are in
            game::TickPhysicsPin(!joined ? kUnpinnedPhysics : IsHost() ? HostWeights() : info_.physics);   // and its gore, bodies and weights
        laps.Lap(TickPart::Pins);
        adapter_.SetDestroyAware(net_ != nullptr);
        adapter_.SetSubclassWeapons(true);   // offline too, so the mirror bench sees the weapons owner sync sees
        stockFlowGuard_ = joined && MatchLevel();
        if (photoGuardWas_ && !stockFlowGuard_) adapter_.SetPhotoUnpaused(adapter_.PlayerWillie(0), false);   // #2624: outside a session match photo mode pauses as the game ships it
        photoGuardWas_ = stockFlowGuard_;
        pauseLiftArmed_ = stockFlowGuard_ || (cfg_.cryptsPauseLift && joined && InCryptsRun());   // Crypts: a paused world stops the keep-alive
        modPauseMatch_ = joined && MatchLevel() && FighterLevel();
        adapter_.SwallowTavernHub(cfg_.loadoutTrial && modPauseMatch_);   // the trial's inventory screen makes the Tavern's hub menu on its way out
        adapter_.SuppressStockScreens(joined && MatchLevel(), true, modPauseMatch_ ? ui::PausePanelReady : nullptr);
        if (stockFlowGuard_ && adapter_.ResetTimeDilation() && ++timeReset_ % 100 == 1)
            HSM_LOG("session: stock global/local slow motion was active during a session match; reset (%u time(s))", timeReset_);
        if (stockFlowGuard_ && adapter_.GamePaused()) {   // owner sync: a paused game stops this player's stream
            adapter_.SetGamePaused(false);
            if (++unpaused_ % 100 == 1) HSM_LOG("session: game was paused during an owner-sync match; unpaused (%u time(s))", unpaused_);
        }
        laps.Lap(TickPart::Screens);
        PauseReportTick();
        ModPauseTick();
        ReportTick();   // before the solo return: reports work in the menus and offline too (R1)
        game::CryptsProbeTick(NowMs());   // crypts_probe=1 only; in single player too
        game::cryptslayout::Tick(adapter_, NowMs());   // an armed table's rooms (nothing arms one yet)
        ReadyHoldTick();
        UpdateNoticeTick();
        if (scenarioLogAt_ && DueAt(NowMs(), scenarioLogAt_)) {   // the spike: what the game's combat events offer on this map
            scenarioLogAt_ = 0;
            if (adapter_.LogCombatEvents(currentLevel_) == 0) HSM_LOG("scenario: map %s: no combat event objects or classes found", currentLevel_.c_str());
        }
        if (std::optional<std::string> line = ui::TakeOutgoing(); line && !ReportCommandLine(*line) && !EmojiCommandLine(*line) && !FightCommandLine(*line) && !NetCommandLine(*line) && net_)
            if (!IsHost() || !ModerationLine(*line, 0, false)) SendChat(*line);
        if (IsServer()) ConsoleTick();   // before the no-session return: bans can be listed and lifted while idle
        CryptsMenuTick();   // before the no-session return: a session that ended mid-run goes back to the menu too
        if (!net_) { if (localFighter_) VoiceIdleTick(); ui::HudTick({}, {}); ui::ChatDrop("session over"); return; }
        laps.Lap(TickPart::Guards);
        if (IsHost()) HostTick(dt); else ClientTick(dt);
        CryptsTick();
        TogetherTick();
        CryptsCoopTick();
        CryptsCoopClientTick();
        CryptsLootTick();
        laps.Lap(TickPart::Net);
        AbyssTick();
        VoiceTick();
        TintTick();
        // Twice: after the level's own setup, then once more; never while the chat holds the keyboard (it gives it back).
        // The pause menu owns the input mode while it is open (cursor shown once); closing it restores the game's, once.
        {
            const bool typing = ui::Typing() || photoOn_.load();   // photo mode owns the input mode while it is open, as a typed line does
            const bool menu = FighterLevel() && adapter_.PauseMenuOpen();
            InputModeState ms;
            ms.typing = typing; ms.menuOpen = menu; ms.wasMenuOpen = pauseMenuWas_; ms.fightLevel = FighterLevel();
            ms.delayedFixDue = inputFixAt_ && NowMs() >= inputFixAt_;
            if (ms.delayedFixDue && !typing) { inputFixAt_ = inputFixRepeat_ ? 0 : NowMs() + 3000; inputFixRepeat_ = !inputFixRepeat_; }
            // The respawn's repeated restores (#3490): never while typing or while the multiplayer page or a text box
            // wants the cursor (the shot waits); under the open menu ChooseInputMode leaves the menu's cursor and the
            // shot is spent.
            ms.respawnHappened = respawnInput_.Due(NowMs()) && !ui::PanelOpen() && !ui::MenuTyping();
            // The game's weapon wheel holds UI-only input until its own Close Widget: a restore under it would leave it on screen
            // for good (#3681, #4167). Looked for only when a restore is due.
            if (!typing && ms.fightLevel && (ms.wasMenuOpen || ms.respawnHappened || ms.delayedFixDue)) ms.gameScreenOpen = adapter_.GameScreenOpen();
            int respawnShot = -2;   // -2: none this tick, -1: the one after the Player DED clear, 0..2: the scheduled ones
            if (ms.respawnHappened && !typing) {
                respawnShot = respawnInput_.Take(NowMs());
                if (!menu) RespawnInputCheck(respawnShot);
            }
            switch (ChooseInputMode(ms)) {
                case InputMode::GameOnly:
                    adapter_.RestoreGameInput();
                    if (respawnShot == -2 || ms.wasMenuOpen || ms.delayedFixDue) HSM_LOG("session: game input mode restored");
                    else if (++respawnRestores_ <= 30)
                        HSM_LOG("session: game input mode restored (%s, %u ms after the respawn)",
                                respawnShot < 0 ? "Player DED was cleared" : "respawn", unsigned(NowMs() - lastRespawnAt_));
                    break;
                case InputMode::GameAndUI: adapter_.CloseGameScreens("the pause menu"); adapter_.ShowPauseCursor(); HSM_LOG("session: pause menu open; cursor shown"); break;
                case InputMode::Leave:
                    if (ms.gameScreenOpen && ++gameScreenSkips_ <= 5) HSM_LOG("session: game input not restored: the game's weapon wheel is open");
                    break;
            }
            if (!typing) pauseMenuWas_ = menu;
            // A join or a spectate change under the open menu could leave game-only input (no cursor, nothing clickable,
            // HSMBot 2240): put the menu's cursor back, at most twice a second.
            if (menu && !typing && NowMs() - pauseCursorAt_ >= 500) {
                pauseCursorAt_ = NowMs();
                if (adapter_.PauseCursorLost()) {
                    adapter_.ShowPauseCursor();
                    if (++pauseCursorFixes_ <= 5) HSM_LOG("session: pause menu open with the cursor hidden; cursor shown again");
                }
            }
            if (!typing && !menu) RespawnInputWatch();
        }
        if (net_) { BenchedBodyTick(); PhotoTick(); SpectateTick(); RouletteKeysTick(); }
        laps.Lap(TickPart::Voice);
        // Once a game run, in the first session fight: how to report a bug (the relay must be set).
        if (bugHintAt_ && NowMs() >= bugHintAt_) {
            bugHintAt_ = 0; bugHintShown_ = true;
            if (report::Enabled())
                ui::Notify(notices::Id::BugHint);
        }
        if (net_ && InFightLevel() && NowMs() >= nextHealth_) { nextHealth_ = NowMs() + 5000; LogHealth(); VoiceHealth(); }
        if (info_.phase != chatPhase_) {   // the results: a line being typed is dropped, a new one may be opened
            if (info_.phase == uint8_t(MatchPhase::Results)) ui::ChatDrop("match over");
            chatPhase_ = info_.phase;
        }
        GiveUpTick();
        WinByTick();
        DropsTick();
        MapResetTick();
        const bool cryptsHud = InCryptsRun();
        HudScene hud = cryptsHud ? CryptsHud() : BuildHud();   // Crypts: the gather's pill alone
        if (TogetherRun()) TogetherHud(hud);
        ui::HudTick(hud, NameTags(hud), Format(info_.format));
        HudScene chatHud = hud;   // the chat runs in any session fight, a match or not (match/hsm_chat_scene.h ChatRuns)
        chatHud.visible = ChatRuns({hud.visible, net_ != nullptr, MatchLevel(), localFighter_, progressionHub_});
        ui::ChatTick(chatHud, progressionHub_);
        if (const SHORT cardKey = GetAsyncKeyState(cfg_.buildCardKey); (cardKey & 1) && hud.visible && !cryptsHud && GameKeysAllowed() && cfg_.buildCards) ui::BuildCardToggle();
        ui::BuildCardTick(hud.visible && !cryptsHud);
        laps.Lap(TickPart::Hud);
        CardCheckTick();
        ClassRuleTick();
        SelfRuleTick();
        HostRuleTick();
        ClawWeaponTick();
        ClawMirrorTick();
        laps.Lap(TickPart::Rules);
    }
    enum class TickPart : uint8_t { Lobby, Setup, Menu, Fighter, Recorder, Inputs, Save, Pins, Screens, Guards, Net, Voice, Hud, Rules, Count };
    static constexpr const char* kTickPartNames[] = {"lobby", "setup", "menu", "fighter", "recorder", "inputs", "save", "pins", "screens", "guards", "net", "voice", "hud", "rules"};
    static_assert(std::size(kTickPartNames) == size_t(TickPart::Count), "one name per tick part");
    std::array<double, size_t(TickPart::Count)> tickPartMs_{};
    struct TickLaps {
        SessionImpl& s; std::chrono::steady_clock::time_point t = std::chrono::steady_clock::now();
        explicit TickLaps(SessionImpl& owner) : s(owner) {}
        void Lap(TickPart p) {
            if (!s.sampling_ || s.tickMs_.size() >= kFrameSamples) return;
            const auto now = std::chrono::steady_clock::now();
            s.tickPartMs_[size_t(p)] += std::chrono::duration<double, std::milli>(now - t).count();
            t = now;
        }
    };

    // Each Steam session's route (direct or through which Valve relay), the first time it is seen and whenever it changes:
    // a high ping on a relayed pair is the route, not the distance (steam/hsm_steam_route.h).
    void LogRoutes(const char* who) {
        if (!net_) return;
        auto note = [&](uint32_t peer, int slot) {
            const std::string r = net_->RouteChange(peer);
            if (r.empty()) return;
            const std::string name = slot == kHostSlot ? std::string("host") : "slot" + std::to_string(slot);
            HSM_LOG("%s: route: %s %s, steam rtt %u ms", who, name.c_str(), r.c_str(), net_->RoundTripMs(peer));
        };
        if (IsHost()) for (const auto& [peer, p] : peers_) note(peer, p.slot);
        else if (hostPeer_) note(hostPeer_, kHostSlot);
        if (!IsHost()) for (uint8_t s : meshPeers_.Slots()) if (const uint32_t p = meshPeers_.PeerOfSlot(s)) note(p, s);
    }

    // One line every 5 s in a session fight (see LogOwnerHealth). A client joining from a fight has a network before the
    // Welcome starts owner sync, and the health lines read systems that aren't up until then: Claims' stand-ins crashed it.
    void LogHealth() { if (streams_.Started()) LogOwnerHealth(); }

    // Mesh: off prints nothing. Host: what each client says it hears directly and how many relays that saved. Client: the
    // direct peers, streams that arrived and were used, anything else from a non-host peer that was dropped.
    void LogMeshHealth(const char* who) {
        LogPingHealth(who);
        if (IsHost() ? !MeshHost() : !meshOn_) return;
        if (IsHost()) {
            std::string heard;
            for (uint8_t l = 1; l < kMaxFighters; ++l) {
                if (!PeerOfSlot(l)) continue;
                unsigned mask = 0;
                for (uint8_t f = 0; f < kMaxFighters; ++f) if (meshMasks_.Hears(l, f)) mask |= 1u << f;
                char b[32]; std::snprintf(b, sizeof b, " slot%u 0x%06x;", l, mask);
                heard += b;
            }
            HSM_LOG("%s: mesh: hears directly:%s relays skipped %u", who, heard.empty() ? " (no clients)" : heard.c_str(), meshRelaySkipped_);
        } else {
            HSM_LOG("%s: mesh: %zu direct peers, %u messages received directly, %u dropped from non-host peers, %u direct copies sent, "
                    "%u second copies dropped, hearing 0x%02x", who, meshOn_ ? meshPeers_.Peers().size() : size_t(0), meshRx_, meshDropped_, meshDirectTx_, meshDupes_,
                    unsigned(meshHearing_.Mask(NowMs())));
        }
        meshRx_ = meshDropped_ = meshRelaySkipped_ = 0;
        meshDirectTx_ = meshDupes_ = 0;
        if (!IsHost()) LogDetourHealth(who);
    }

    static std::string PingCell(uint16_t rttMs, uint16_t steamMs, uint8_t lossPct) {
        char b[64];
        if (rttMs == kPingUnknown) std::snprintf(b, sizeof b, "-");
        else std::snprintf(b, sizeof b, "%u ms", rttMs);
        std::string s = b;
        if (steamMs != kPingUnknown) { std::snprintf(b, sizeof b, " (steam %u)", steamMs); s += b; }
        if (lossPct) { std::snprintf(b, sizeof b, " loss %u%%", lossPct); s += b; }
        return s;
    }

    // Per-player pings (peer_ping=1): a client's own row (the host and every other client, median of the last pings, what
    // Steam measures for the same link, lost pings); the host's table of every client's last report.
    void LogPingHealth(const char* who) {
        if (IsHost()) {
            if (!PeerMapHost() || !cfg_.peerPing || pingTables_.empty()) return;
            for (const auto& [from, table] : pingTables_) {
                std::string row;
                for (const PingTableEntry& e : table.entries)
                    row += std::string(row.empty() ? "" : "; ") + (e.slot == kHostSlot ? std::string("host") : "slot" + std::to_string(e.slot)) + " " +
                           PingCell(e.rttMs, e.steamMs, e.lossPct);
                HSM_LOG("%s: ping: slot%u -> %s", who, from, row.empty() ? "(nothing measured)" : row.c_str());
            }
            LogRoutePlan(who);
            return;
        }
        if (!peerPingOn_ || !net_) return;
        const PingTableMsg m = MyPingTable(NowMs());
        std::string row;
        for (const PingTableEntry& e : m.entries)
            row += std::string(row.empty() ? "" : "; ") + (e.slot == kHostSlot ? std::string("host") : "slot" + std::to_string(e.slot)) + " " +
                   PingCell(e.rttMs, e.steamMs, e.lossPct);
        HSM_LOG("%s: ping: slot%u -> %s", who, mySlot_, row.empty() ? "(nothing measured yet)" : row.c_str());
    }

    // Detour routing, step R0: every kPingTableGapMs the host plans each client pair's fastest path from the ping tables
    // (session/hsm_route.h) and logs what changed. Nothing is sent differently.
    void LogRoutePlan(const char* who) {
        const uint32_t now = NowMs();
        if (!DueAt(now, nextRoutePlan_)) return;
        nextRoutePlan_ = now + kPingTableGapMs;
        auto name = [](uint8_t r) { return r == kRouteDirect ? std::string("direct") : r == kRouteHost ? std::string("host") : "via slot" + std::to_string(r); };
        auto ms = [](uint32_t v) { return v == kRouteNone ? std::string("-") : std::to_string(v); };
        static const char* const kWhy[] = {"new pair", "faster", "path lost"};
        const std::vector<RouteChange> changes = routePlanner_.Plan(routeLinks_, ConnectedSlots(), now);
        if (!changes.empty() && DetourHost()) detourDirty_ = true;
        for (const RouteChange& c : changes) {
            if (!routeLogged_) {
                routeLogged_ = true;
                HSM_LOG("%s: route plan: %s (one-way ms)", who, DetourHost() ? "detours on: each client gets its routes" : "logged only, nothing is sent differently");
            }
            HSM_LOG("%s: route plan: slot%u <-> slot%u %s -> %s (direct %s, host %s, chosen %s; %s)", who, c.a, c.b,
                    name(c.from).c_str(), name(c.to).c_str(), ms(c.directMs).c_str(), ms(c.hostMs).c_str(), ms(c.toMs).c_str(),
                    kWhy[size_t(c.why)]);
        }
    }

    // Owner sync: what this machine streamed, how every stand-in tracks its owner, and every claim's fate.
    void LogOwnerHealth() {
        const char* who = IsHost() ? "host" : "client";
        HSM_LOG("%s: health (owner sync) streamed %llu poses %llu vitals; dropped %u foreign streams, rejected %u claims; remote writes %llu made, %llu dropped; stand-ins %d%s",
                who, static_cast<unsigned long long>(streams_.PosesSent()), static_cast<unsigned long long>(streams_.VitalsSent()),
                streamsDropped_, claimsRejected_, static_cast<unsigned long long>(remoteApplied_), static_cast<unsigned long long>(remoteDropped_),
                standIns_.Count(), IsHost() ? "" : (adapter_.PlayerWillie(0) ? ", own fighter ok" : ", own fighter MISSING"));
        streamsDropped_ = claimsRejected_ = 0;
        remoteApplied_ = remoteDropped_ = 0;
        LogMeshHealth(who);
        if (staleLife_) { HSM_LOG("%s: %u claims or reports dropped for naming an old body", who, staleLife_); staleLife_ = 0; }
        HSM_LOG("%s: %s", who, FrameAndPingLine().c_str());
        LogRoutes(who);
        HSM_LOG("%s: %s", who, CensusLine().c_str());
        standIns_.SetAudit(cfg_.helpImprove);   // update consent before emitting or retaining detailed motion diagnostics
        if (std::string line = standIns_.HealthLine(); !line.empty()) HSM_LOG("%s: %s", who, line.c_str());
        HSM_LOG("%s: %s", who, claims_.HealthLine().c_str());
        claims_.SetAudit(cfg_.helpImprove);   // C0: the hit audit only with HELP IMPROVE THE MOD on (0.8.0-pre7)
        if (std::string line = claims_.AuditLine(); !line.empty()) HSM_LOG("%s: %s", who, line.c_str());
        if (hitProbe_.On()) {   // raw contacts with stand-ins, with HELP IMPROVE THE MOD on
            if (std::string line = hitProbe_.DrainLine(); !line.empty()) HSM_LOG("%s: %s", who, line.c_str());
            ProbeCensus();
        }
        HSM_LOG("%s: %s", who, fx_.HealthLine().c_str());
        if (std::string line = game::PaintDeferHealthLine(); !line.empty()) HSM_LOG("%s: %s", who, line.c_str());
        if (std::string line = game::shareddice::HealthLine(); !line.empty()) HSM_LOG("%s: %s", who, line.c_str());
        HSM_LOG("%s: %s", who, equip_.HealthLine().c_str());
        HSM_LOG("%s: %s", who, severs_.HealthLine().c_str());
        HSM_LOG("%s: %s", who, gore_.HealthLine().c_str());
        HSM_LOG("%s: %s", who, grabs_.HealthLine().c_str());
        HSM_LOG("%s: %s", who, props_.HealthLine().c_str());
        if (InAbyss()) HSM_LOG("%s: %s", who, abyss_.HealthLine().c_str());
    }

    // Every fighter in the level and its state, next to the frame time: what grows when the game slows down (bodies left
    // behind, fighters on the ground or bleeding). Two object scans per 5 s window; their time ends the line.
    std::string CensusLine() {
        const auto t0 = std::chrono::steady_clock::now();
        int total = 0, dead = 0, fallen = 0, out = 0, stand = 0;
        float bleeding = 0;
        for (UObject* w : adapter_.AllWillies()) {
            ++total;
            if (standIns_.IsStandIn(w)) ++stand;
            VitalsMsg v;
            if (!adapter_.ReadVitals(w, 0, v)) continue;
            dead += (v.flags & 1) ? 1 : 0;
            fallen += (v.flags & 2) ? 1 : 0;
            out += (v.flags & 4) ? 1 : 0;
            bleeding += v.bleeding;
        }
        const size_t weapons = adapter_.WeaponActors().size();
        const double scanMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        char b[256];
        std::snprintf(b, sizeof b, "census: fighters %d (stand-ins %d) dead %d fallen %d knocked out %d, bleeding total %.2f; "
                      "weapons %zu, objects %d; stand-in timeline calls blocked %u; scan %.1f ms",
                      total, stand, dead, fallen, out, double(bleeding), weapons, ObjectCount(), timelinesBlocked_, scanMs);
        timelinesBlocked_ = 0;
        std::string line = b;
        line += adapter_.PaintQueueCensus();   // crash family E1: does the paint map keep growing until the counter wraps?
        VitalsMsg mine;
        if (UObject* me = adapter_.PlayerWillie(0); me && adapter_.ReadVitals(me, 0, mine)) {
            std::snprintf(b, sizeof b, " | mine:%s%s%s health %.0f bleeding %.2f", (mine.flags & 1) ? " dead" : "",
                          (mine.flags & 2) ? " fallen" : "", (mine.flags & 4) ? " knocked out" : "", double(mine.health), double(mine.bleeding));
            line += b;
        }
        return line;
    }

    // Frame time (the game mode's DeltaSeconds) since the previous call, and the round trip to every peer: a long frame
    // and a slow link both look like lag on the other screen; this line tells them apart.
    std::string FrameAndPingLine() {
        char b[160];
        char tails[80] = {};
        std::string line;
        if (frameMs_.empty()) line = "frames none";
        else {
            std::vector<double> ms = frameMs_;
            double sum = 0;
            size_t slow = 0;
            for (double v : ms) {
                sum += v;
                if (v > double(0.050f) * 1000.0) ++slow;   // dt comes in as a float. Exactly 50 ms is not a hitch.
            }
            const size_t k = std::min(ms.size() - 1, (ms.size() * 99) / 100);
            std::nth_element(ms.begin(), ms.begin() + std::ptrdiff_t(k), ms.end());
            std::snprintf(b, sizeof b, "frames %zu avg %.1f ms p99 %.1f ms", ms.size(), sum / double(ms.size()), ms[k]);
            line = b;
            const size_t p95 = ms.size() * 95 / 100;
            std::nth_element(ms.begin(), ms.begin() + std::ptrdiff_t(p95), ms.end());
            std::snprintf(tails, sizeof tails, " | p95 %.1f ms, frames over 50 ms %zu", ms[p95], slow);
        }
        frameMs_.clear();
        // Our share: the pump (stand-in servo, streams, our replays of claims including the game code they run), the VM
        // hook callbacks (claims, fx, ...) and the other ProcessEvent hooks (the hit hook on every contact, the tick and
        // timeline filters; the pump runs inside one of them and is taken out there, DiscountHookTime). Not counted: the
        // detours' lookup for calls nothing hooks. The rest of a frame is the game's own (physics, ragdolls, blood, rendering).
        if (!tickMs_.empty()) {
            double sum = 0, mx = 0;
            for (double v : tickMs_) { sum += v; mx = std::max(mx, v); }
            const double frames = double(tickMs_.size());
            const ScriptHookStats vm = GetScriptHookStats();
            const double vmMs = double(vm.hookNs - vmNsAtWindow_) / 1e6 / frames;
            const ProcessEventHookStats pe = GetProcessEventHookStats();
            const double peMs = double(pe.hookNs - peNsAtWindow_) / 1e6 / frames;
            const double peCalls = double(pe.calls - peCallsAtWindow_) / frames;
            const double peAll = double(pe.all - peAllAtWindow_) / frames;
            std::snprintf(b, sizeof b, " | mod tick avg %.2f max %.1f ms, vm hooks %.2f ms/frame, other hooks %.2f ms/frame (%.0f calls of %.0f)",
                          sum / frames, mx, vmMs, peMs, peCalls, peAll);
            line += b;
            // Which hooks (two-player test 13: 65 ms/frame at 1100 calls late in a match; two-player logs 6 to 9: 2 to 3.5 ms
            // in fights, from 15 to 25 us a call).
            if (peMs >= 1.0) line += " [top hooks: " + TopHookFunctions(3, frames) + "]";
            else TopHookFunctions(0, frames);
            const ReflectionCacheStats rc = GetReflectionCacheStats();   // FindFunction/FindProperty: misses walk names
            std::snprintf(b, sizeof b, ", lookups %.0f/frame (%.1f walked)", double(rc.hits + rc.misses - lookupsAtWindow_) / frames,
                          double(rc.misses - lookupMissesAtWindow_) / frames);
            line += b;
            line += PumpLine(frames);
            line += " | tick parts ms/frame:";
            for (size_t i = 0; i < tickPartMs_.size(); ++i) { std::snprintf(b, sizeof b, " %s %.2f", kTickPartNames[i], tickPartMs_[i] / frames); line += b; }
            tickPartMs_.fill(0);
            if (driveFed_ + driveSkipped_) {   // axis events played on other players' fighters (drive_lean spares some)
                std::snprintf(b, sizeof b, " | drive events fed %.1f skipped %.1f /frame", double(driveFed_) / frames, double(driveSkipped_) / frames);
                line += b;
            }
        }
        if (IsHost() && HostPhysics() && !hostDelay_.Off()) {
            std::snprintf(b, sizeof b, " | host input delay %d ms (target %d, clients %d)", hostDelay_.delayMs(), hostDelay_.targetMs(), hostDelay_.clients());
            line += b;
        }
        if (!HostPhysics()) {   // rev 42
            std::snprintf(b, sizeof b, " | match input delay %u ms | input batches tx %llu rx %llu | deflects tx %llu | late sends %llu", unsigned(matchDelayMs_),
                          static_cast<unsigned long long>(inputBatchesTx_), static_cast<unsigned long long>(inputBatchesRx_),
                          static_cast<unsigned long long>(deflectsTx_), static_cast<unsigned long long>(lateSends_));
            line += b;
        }
        tickMs_.clear();
        ClearPumpCost();
        line += tails;   // keep the frames/p99 and mod tick prefix readable by existing log tools
        line += " | rtt";
        size_t links = 0;
        auto add = [&](uint32_t peer, int slot) {
            std::snprintf(b, sizeof b, " slot%d %u ms", slot, net_->RoundTripMs(peer));
            line += b; ++links;
        };
        if (net_ && IsHost()) for (const auto& [peer, p] : peers_) add(peer, p.slot);
        else if (net_ && hostPeer_) add(hostPeer_, kHostSlot);
        if (!links) line += " none";
        return line;
    }

    // The host stamps the sender's real slot and relays every line; it shows its own lines directly.
    void SendChat(const std::string& text) {
        ChatLine c; c.fromSlot = 0; c.text = SanitizeChat(ExpandChatLine(text));   // shortcodes become emoji here, on send only
        if (c.text.empty()) return;
        if (IsHost()) { net_->Broadcast(kChanReliable, Encode(c), true); ui::ShowLine(MyName(), ChatNameInk(info_, 1), c.text); }
        else if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(c), true);
    }

    // "/emoji" typed in the match or lobby chat: the shortcode list as local lines. Never sent, never a moderation command.
    bool EmojiCommandLine(const std::string& line) {
        if (!IsEmojiCommand(line)) return false;
        ui::ShowLine("HSMMod", style::kBone, "Emoji: type the code in a line, it turns into the picture when you send it.");
        for (const std::string& l : EmojiListLines()) ui::ShowLine("HSMMod", style::kBone, l);
        return true;
    }

    // ------------------------------------------------------------------ in-game bug reports (net/report_client.h)
    // "/bug <text>" (or "/report <text>"), "/sendlog" and "/nolog" typed in the chat; true: it was one (never sent as chat).
    bool ReportCommandLine(const std::string& line) {
        const ReportCommand cmd = ParseReportCommand(line);
        if (cmd.kind == ReportCommandKind::None) return false;
        auto say = [](const std::string& msg) { ui::ShowLine("HSMMod", style::kBone, msg); };
        const uint32_t now = NowMs();
        if (!report::Enabled()) { say("Bug reports are not available."); return true; }
        if (cmd.kind == ReportCommandKind::NoLog) {          // answers an offer, so it works while a send is busy too (R10)
            if (reportOffer_.Open(now)) say("OK, your log stays here.");
            reportOffer_.Decline();
            autoAttachDue_ = false;
            return true;
        }
        if (report::Busy()) { say("Still sending the last report..."); return true; }
        if (cmd.kind == ReportCommandKind::SendLog) {
            std::string id, token;
            if (!reportOffer_.Take(now, id, token)) say("No bug report is waiting for your log.");
            else if (report::Attach(id, token, ReportFactsNow())) say("Sending your HSMMod log (Steam IDs, IPs and your Windows user name removed)...");
            else say("Your log was not sent: the request could not be started.");
        } else if (cmd.text.empty()) {
            say("Type /bug and what went wrong, e.g. /bug my sword vanished after respawn");
        } else {
            say(SubmitReport(cmd.text));
        }
        return true;
    }

    // The menu's Report button and /bug: the one place the Enabled/Busy/cooldown checks live. Returns what to tell
    // the player (also when it was refused).
    std::string SubmitReport(const std::string& text) override {
        const uint32_t now = NowMs();
        if (!report::Enabled()) return "Bug reports are not available.";
        if (report::Busy()) return "Still sending the last report...";
        if (text.empty()) return "Type what went wrong first.";
        if (reportedOnce_ && now - lastReportAt_ < kReportCooldownMs)
            return "Please wait " + std::to_string((kReportCooldownMs - (now - lastReportAt_)) / 1000 + 1) + " s before another report.";
        if (!report::Submit(text, ReportFactsNow(), ReportJob::Report)) return "Bug report not sent: the request could not be started.";
        reportSession_ = sessionGen_; reportIsManual_ = true;   // the cooldown starts when the relay answers (ReportTick)
        return "Sending your bug report... The text becomes a public GitHub issue; your log (Steam IDs, IPs and your Windows user name removed) stays private.";
    }

    std::string ReportStatus() const override { return reportStatus_; }
    uint32_t ReportStatusSeq() const override { return reportStatusSeq_; }

    // The lobby chat box (menu.cpp). The text goes out as a Steam lobby chat message: the session transport carries slots
    // and no names before a match, and only to members the host has welcomed. Commands run here, as in the match chat.
    void LobbyChatLine(const std::string& typed) override {
        const std::string line = SanitizeChat(ExpandChatLine(typed));
        if (line.empty() || ReportCommandLine(line) || EmojiCommandLine(line)) return;
        if (ParseModCommand(line).kind != ModCommandKind::None) {   // kick, ban, vote: the session host runs them
            if (net_ && IsHost()) ModerationLine(line, 0, false);
            else if (net_ && hostPeer_) SendChat(line);
            else ui::ShowLine("HSMMod", style::kBone, "Kick, ban and vote commands work once you are connected to the host.");
            return;
        }
        if (!lobby_.InLobby()) { ui::Notify(notices::Id::NotInLobby); return; }
        if (!lobbyChatOut_.Allow(NowMs())) { ui::Notify(notices::Id::ChatSlow); return; }
        if (!lobby_.SendChat(line)) ui::Notify(notices::Id::ChatNotSent);
    }

    // A line from a member (ours comes back the same way, and is limited when it is sent). Shown in the chat history,
    // which the multiplayer page and the match chat share.
    void OnLobbyChat(steam::SteamId from, const std::string& text) {
        const bool mine = from == steam::MySteamId();
        if (!mine && !lobbyGate_.Allow(from, NowMs())) return;
        std::string name;
        Rgba ink = style::kIron;
        for (const game::LobbyMember& m : lobby_.members())
            if (m.id == from) { name = m.name; ink = LobbyChatInk(lobby_.config(), m.team, m.hostOverride); }
        if (name.empty()) name = DisplayName(cfg_.hideNames, mine, -1, CleanPeerName(steam::PersonaName(from)));
        ui::ShowLine(name.empty() ? "?" : name, ink, text);
    }

    // ------------------------------------------------------------------ kick, ban, votekick (session/hsm_moderation.h)
    // Runs on the host. `from`: the client peer that typed the line, 0 for this machine (the player host's chat, or the
    // role=server console). true: it was a moderation command (answered; never shown as chat).
    bool ModerationLine(const std::string& line, uint32_t from, bool console) {
        const ModCommand cmd = ParseModCommand(line, console);
        if (cmd.kind == ModCommandKind::None) return false;
        if (from && !peers_.count(from)) return true;
        if (cmd.kind == ModCommandKind::Say) { if (net_) ServerSay(cmd.target); else Reply(from, "Nobody is connected."); return true; }
        if (cmd.kind == ModCommandKind::Players) { ListPlayers(from); return true; }
        if (cmd.kind == ModCommandKind::VoteKick || cmd.kind == ModCommandKind::VoteBan || cmd.kind == ModCommandKind::Yes || cmd.kind == ModCommandKind::No) { VoteCommand(cmd, from); return true; }
        if (!IsAdmin(from)) {
            if (cmd.kind == ModCommandKind::Clear) { Reply(from, "Only the host or an admin can /clear"); return true; }
            if (cmd.kind == ModCommandKind::ResetMap) { Reply(from, "Only the host or an admin can /resetmap"); return true; }
            Reply(from, IsServer() ? (cfg_.serverVoteKick ? "Only the server's admins can do that. /votekick or /voteban <name> starts a vote."
                                                          : "Only the server's admins can do that.")
                                   : cfg_.serverVoteKick ? "Only the host can kick or ban. /votekick <name> starts a vote."
                                                         : "Only the host can kick or ban.");
            return true;
        }
        if (cmd.kind == ModCommandKind::Clear) { HostClearGround(cmd.mask, from); return true; }
        if (cmd.kind == ModCommandKind::ResetMap) { HostResetMap(from); return true; }
        LoadBans();
        if (cmd.kind == ModCommandKind::Bans) { ListBans(from); return true; }
        if (cmd.kind == ModCommandKind::Unban) {
            const std::string key = bans_.Resolve(cmd.target);
            const BanEntry* b = key.empty() ? nullptr : bans_.Find(key, UnixNow());
            if (!b || b->kick) { Reply(from, "No ban matches '" + cmd.target + "'. /bans lists them."); return true; }
            const std::string who = b->name.empty() ? key : b->name;
            bans_.Remove(key);
            SaveBans();
            HSM_LOG("moderation: %s lifted the ban on %s", IssuerName(from).c_str(), key.c_str());
            Reply(from, who + " is unbanned.");
            return true;
        }
        uint32_t peer = 0;
        if (!net_ || !FindPeerTarget(cmd.target, from, peer)) return true;   // answered
        if (peer == from) { Reply(from, "You can't kick or ban yourself."); return true; }
        const std::string name = NameOfSlot(peers_.at(peer).slot);
        const std::string key = BanKeyOf(peer);
        const std::string by = from || console || IsServer() ? " by " + IssuerName(from) : std::string();
        if (cmd.kind == ModCommandKind::Kick) {
            HSM_LOG("moderation: %s kicked slot %u (%s)", IssuerName(from).c_str(), peers_.at(peer).slot, key.c_str());
            ServerSay(name + " was kicked" + by + ".");
            DropMember(peer, RejectReason::Kicked);
        } else {
            if (key.empty()) { Reply(from, "Can't ban " + name + ": no Steam ID or address is known. /kick works."); return true; }
            if (!bans_.Add(key, name, cmd.seconds ? UnixNow() + cmd.seconds : 0, false)) { Reply(from, "The ban list is full (HSMMod.bans)."); return true; }
            SaveBans();
            HSM_LOG("moderation: %s banned slot %u (%s) %s", IssuerName(from).c_str(), peers_.at(peer).slot, key.c_str(), DurationText(cmd.seconds).c_str());
            ServerSay(name + " was banned " + DurationText(cmd.seconds) + by + ".");
            DropMember(peer, RejectReason::Banned);
        }
        return true;
    }

    // /votekick, /yes, /no (from the chat or the in-match menu), in every hosted session since 0.7.0-pre6; /voteban
    // (7 days, two thirds) on role=server hosts only. The player host votes too (as kHostVoterKey) but kicks directly
    // instead of starting one; it can't be voted out (not a peer).
    static constexpr uint64_t kHostVoterKey = 1;
    void VoteCommand(const ModCommand& cmd, uint32_t from) {
        if (!cfg_.serverVoteKick) { Reply(from, IsServer() ? "Votekick is off on this server (votekick=0)." : "Votekick is off in this session (votekick=0)."); return; }
        const bool start = cmd.kind == ModCommandKind::VoteKick || cmd.kind == ModCommandKind::VoteBan, ban = cmd.kind == ModCommandKind::VoteBan;
        if (!from && (IsServer() || !localFighter_)) { Reply(from, "The console kicks and bans directly: kick <name>, ban <name> 7d."); return; }
        if (!from && start) { Reply(from, "You're the host: kick or ban from the Esc menu, or type /kick <name> or /ban <name>."); return; }
        if (ban && !IsServer()) { Reply(from, "Votebans are for servers only. /votekick <name> starts a vote to kick."); return; }
        const uint64_t me = from ? peers_.at(from).key : kHostVoterKey;
        const std::string meName = from ? NameOfSlot(peers_.at(from).slot) : MyName();
        if (!start) {
            const bool yes = cmd.kind == ModCommandKind::Yes;
            if (!vote_.Active()) { Reply(from, "No vote is running."); return; }
            if (!vote_.Cast(me, yes)) { Reply(from, "You can't vote on this one."); return; }
            voteDirty_ = true;
            ServerSay(meName + " voted " + (yes ? "yes" : "no") + " (" + std::to_string(vote_.Yes()) + " of " +
                      std::to_string(vote_.Needed()) + " yes needed).");
            return;
        }
        uint32_t peer = 0;
        if (!FindPeerTarget(cmd.target, from, peer)) return;
        if (peer == from) { Reply(from, "You can't vote yourself out."); return; }
        if (IsAdmin(peer)) { Reply(from, "Admins can't be voted out."); return; }
        std::vector<uint64_t> players;
        for (const auto& [pp, q] : peers_) players.push_back(q.key);
        if (localFighter_ && !IsServer()) players.push_back(kHostVoterKey);
        const std::string target = NameOfSlot(peers_.at(peer).slot);
        switch (vote_.Begin(me, peers_.at(peer).key, players, NowMs(), ban)) {
            case VoteKick::Start::Ok:
                voteTargetName_ = target;
                voteDirty_ = true;
                HSM_LOG("moderation: slot %u started a vote to %s slot %u", peers_.at(from).slot, ban ? "ban" : "kick", peers_.at(peer).slot);
                ServerSay(meName + (ban ? " votes to ban " + target + " " + DurationText(kVoteBanOutSeconds) : " votes to kick " + target) +
                          ": vote in the Esc menu, or type /yes or /no (" + std::to_string(vote_.Needed()) +
                          " yes needed, " + std::to_string(kVoteKickMs / 1000) + " s).");
                break;
            case VoteKick::Start::Running: Reply(from, "A vote is already running: /yes or /no."); break;
            case VoteKick::Start::Cooldown: Reply(from, "You started a vote recently; wait a couple of minutes."); break;
            case VoteKick::Start::TooFew: Reply(from, "A vote needs at least 3 players."); break;
            case VoteKick::Start::Self: Reply(from, "You can't vote yourself out."); break;
        }
    }

    // Each host tick: rejected peers are dropped after their Reject had time to arrive, the vote is decided, and expired
    // bans leave the file.
    void ModerationTick() {
        const uint32_t now = NowMs();
        for (size_t i = 0; i < pendingDrops_.size();) {
            if (!DueAt(now, pendingDrops_[i].second)) { ++i; continue; }
            net_->Disconnect(pendingDrops_[i].first);
            pendingDrops_.erase(pendingDrops_.begin() + long(i));
        }
        const VoteKick::Outcome o = vote_.Tick(now);
        if (o == VoteKick::Outcome::Passed) {
            uint32_t peer = 0;
            for (const auto& [pp, q] : peers_) if (q.key == vote_.target()) peer = pp;
            if (peer) {
                LoadBans();
                const std::string key = BanKeyOf(peer);
                const bool ban = vote_.Ban();
                const int64_t secs = ban ? kVoteBanOutSeconds : kVoteKickOutSeconds;
                if (!key.empty() && bans_.Add(key, voteTargetName_, UnixNow() + secs, false)) SaveBans();
                HSM_LOG("moderation: the %s passed; slot %u is out %s (%s)", ban ? "voteban" : "vote", peers_.at(peer).slot, DurationText(secs).c_str(), key.c_str());
                ServerSay("Vote passed: " + voteTargetName_ + (ban ? " is banned " : " is kicked ") + DurationText(secs) + ".");
                DropMember(peer, ban ? RejectReason::Banned : RejectReason::Kicked);
            }
        } else if (o == VoteKick::Outcome::Failed) {
            ServerSay("Vote failed: " + voteTargetName_ + " stays.");
        } else if (o == VoteKick::Outcome::Cancelled) {
            ServerSay(std::string("The vote to ") + (vote_.Ban() ? "ban " : "kick ") + voteTargetName_ + " ended (a player left).");
        }
        if (DueAt(now, nextBanPrune_)) {
            nextBanPrune_ = now + 60000;
            if (bansLoaded_ && bans_.Prune(UnixNow())) SaveBans();
        }
        VoteBroadcast(now);
    }

    // The running vote as `key` sees it (its own vote), for the clients' menus.
    VoteStateMsg VoteStateFor(uint64_t key, uint32_t now) const {
        VoteStateMsg m;
        if (!vote_.Active()) return m;
        for (const auto& [pp, q] : peers_) if (q.key == vote_.target()) m.target = q.slot;
        if (m.target == kVoteNone) return VoteStateMsg{};
        auto u8 = [](size_t v) { return uint8_t(std::min<size_t>(v, kMaxPeerMap)); };
        m.voters = u8(vote_.Voters()); m.yes = u8(vote_.Yes()); m.no = u8(vote_.No()); m.needed = u8(vote_.Needed());
        m.secondsLeft = uint8_t(std::min<uint32_t>(vote_.SecondsLeft(now), 60));
        m.mine = int8_t(vote_.VoteOf(key));
        m.ban = vote_.Ban() ? 1 : 0;
        return m;
    }
    // Each client hears of the vote when it changes, once a second while it runs, and once when it ends.
    void VoteBroadcast(uint32_t now) {
        const bool active = vote_.Active();
        if (!active && !voteWasActive_) return;
        if (active && voteWasActive_ && !voteDirty_ && !DueAt(now, voteSentAt_ + 1000)) return;
        voteDirty_ = false; voteSentAt_ = now; voteWasActive_ = active;
        for (const auto& [peer, p] : peers_) net_->Send(peer, kChanReliable, Encode(VoteStateFor(p.key, now)), true);
    }

    // ------------------------------------------------------------------ Progression: the next-fight vote (session/hsm_progvote.h)
    // In the Tavern hub of a hosted session the host reads the fights its game offers, every player votes (chat: /fight <n>),
    // and the winner is started through the game's own hub UI, or the host is told to start it from the Fencer. Everyone keeps
    // their own inventory: ProgressionConfig deals no generated gear, and each player's career character is their upload.
    static constexpr uint32_t kProgVoteDelayMs = 25000;   // the hub has been up this long before the vote starts by itself

    // One line in the log when a Progression fight takes a player's upload: the career kit, not a generated or the host's.
    void LogProgressionKit(uint8_t slot, size_t bytes) {
        if (adapter_.FreeModeActive() || !lobby_.InLobby() || !lobby_.Progression()) return;
        HSM_LOG("progression: %s fights with their own career kit (%zu bytes)", slot == kHostSlot ? MyName().c_str() : NameOfSlot(slot).c_str(), bytes);
    }

    // The vote as `slot` sees it.
    ProgVoteMsg ProgStateFor(uint8_t slot, uint32_t now) const {
        ProgVoteMsg m; m.kind = ProgVoteKind::State; m.seq = progSeq_;
        m.secondsLeft = uint8_t(std::min<uint32_t>(progVote_.SecondsLeft(now), 60));
        m.voters = uint8_t(std::min(progVote_.Voters(), kMaxPeerMap)); m.voted = uint8_t(progVote_.Voted());
        for (size_t i = 0; i < progNames_.size(); ++i) m.options.push_back({progNames_[i], uint8_t(progVote_.Tally(i))});
        m.mine = int8_t(std::max(progVote_.PickOf(slot), -1));
        return m;
    }
    // Each player hears of the vote when it changes and once a second while it runs; the host reads the same lines.
    void ProgVoteBroadcast(uint32_t now, bool force) {
        if (!force && !progDirty_ && !DueAt(now, progSentAt_ + 1000)) return;
        progDirty_ = false; progSentAt_ = now;
        for (const auto& [peer, p] : peers_) net_->Send(peer, kChanReliable, Encode(ProgStateFor(p.slot, now)), true);
        OnProgVoteMsg(ProgStateFor(kHostSlot, now));
    }

    bool StartProgVote(const char* why) {
        const uint32_t now = NowMs();
        std::vector<std::string> names = adapter_.OfferedFights(!progHubListSeen_);   // the visit's first read: why the list reads as it does, and the refill (#621)
        progHubListSeen_ = true;                   // one shot: diagnostics and refill run once per hub visit, host only
        std::string list;
        for (const std::string& n : names) list += (list.empty() ? "" : ", ") + n;
        HSM_LOG("progression: %zu fights offered: %s", names.size(), list.empty() ? "(none)" : list.c_str());
        if (names.size() < kMinFightOptions) { HSM_LOG("progression: no vote (%s): fewer than %zu fights offered", why, kMinFightOptions); return false; }
        if (names.size() > kMaxFightOptions) names.resize(kMaxFightOptions);
        const std::vector<uint8_t> voters = ConnectedSlots();
        if (voters.size() < 2) { HSM_LOG("progression: no vote (%s): nobody else is here", why); return false; }
        if (!progVote_.Begin(names.size(), voters, now, now * 2654435761u + progSeq_ + 1)) return false;
        ++progSeq_;
        progNames_.clear(); progStockNames_.clear();
        const bool scale = !lobby_.config().scaleFightsOff;   // Scale fights: a Duel for two is listed as the Doubles it becomes
        for (const std::string& n : names) {
            progNames_.push_back(FightNameForWire(CoopFightName(n, scale, int(roster_.size()))));
            progStockNames_.push_back(FightNameForWire(n));
        }
        HSM_LOG("progression: vote %u started (%s): %zu voter(s), %zu fights", unsigned(progSeq_), why, voters.size(), names.size());
        ProgVoteBroadcast(now, true);
        return true;
    }

    // A pick from a client (or the host's own): counted when it is for the running vote and a real option.
    void HostFightPick(uint8_t slot, const ProgVoteMsg& m) {
        if (!progVote_.Running() || m.seq != progSeq_) return;      // a pick for a vote that is over
        const ProgVote::Cast r = progVote_.CastVote(slot, m.pick);
        if (r == ProgVote::Cast::Counted || r == ProgVote::Cast::Changed) {
            progDirty_ = true;
            HSM_LOG("progression: slot %u votes for %u (%s)", unsigned(slot), unsigned(m.pick) + 1, progNames_[m.pick].c_str());
        } else if (r == ProgVote::Cast::BadOption || r == ProgVote::Cast::NotVoter) {
            HSM_LOG("progression: refused a pick from slot %u (%s)", unsigned(slot), r == ProgVote::Cast::BadOption ? "no such fight" : "not a voter");
        }
    }

    void FinishProgVote() {
        const ProgVote::Result r = progVote_.result();
        const bool cancelled = r.how == ProgWin::Cancelled;
        ProgVoteMsg res; res.kind = ProgVoteKind::Result; res.seq = progSeq_; res.winner = r.winner; res.how = r.how;
        res.name = cancelled ? std::string() : progNames_[r.winner];
        for (const auto& [peer, p] : peers_) net_->Send(peer, kChanReliable, Encode(res), true);
        OnProgVoteMsg(res);
        if (cancelled) { HSM_LOG("progression: vote %u cancelled", unsigned(progSeq_)); return; }
        HSM_LOG("progression: vote %u: '%s' wins (%s)", unsigned(progSeq_), res.name.c_str(), ProgWinText(r.how));
        std::string how;
        if (adapter_.StartOfferedFight(r.winner, how)) { HSM_LOG("progression: started '%s' through %s", res.name.c_str(), how.c_str()); return; }
        ui::Notify(notices::Plain(NoticeKind::Warn, "VOTE", ProgStartByHandLine(progStockNames_[r.winner]), "vote-start"));   // the Fencer lists the stock name
        HSM_LOG("progression: could not start '%s' through the game (%s); the host was told to start it from the Fencer", res.name.c_str(), how.c_str());
    }

    void ProgVoteTick() {
        const uint32_t now = NowMs();
        if (!(progressionHub_ && net_ && IsHost() && !IsServer())) {   // not in a hosted Tavern: no vote, and one that ran is over
            if (progVote_.Running()) { progVote_.Cancel(); FinishProgVote(); }
            progHubSince_ = 0; progAutoDone_ = false;
            return;
        }
        if (!progHubSince_) progHubSince_ = now;
        if (!progVote_.Running()) {
            if (cfg_.progressionVote && !progAutoDone_ && !peers_.empty() && DueAt(now, progHubSince_ + kProgVoteDelayMs)) { progAutoDone_ = true; StartProgVote("the hub is up"); }
            return;
        }
        const std::vector<uint8_t> here = ConnectedSlots();   // late joiners can vote; those who left no longer count
        for (uint8_t s : here) if (progVote_.Join(s)) { progDirty_ = true; HSM_LOG("progression: slot %u joined the vote", unsigned(s)); }
        for (uint8_t s : progVote_.VoterSlots())
            if (std::find(here.begin(), here.end(), s) == here.end()) { progVote_.Leave(s); progDirty_ = true; HSM_LOG("progression: slot %u left the vote", unsigned(s)); }
        if (progVote_.Poll(now) == ProgVote::Outcome::Running) { ProgVoteBroadcast(now, false); return; }
        FinishProgVote();
    }

    // The vote as this machine shows it: the panel when a vote begins, the tally when it changes, the result. The host reads its own.
    void OnProgVoteMsg(const ProgVoteMsg& m) {
        if (m.kind == ProgVoteKind::Result) {
            ui::ShowLine("SERVER", style::kBone, ProgResultLine(m));
            progState_ = ProgVoteMsg{};
            return;
        }
        const bool fresh = progState_.options.empty() || m.seq != progState_.seq || m.options.size() != progState_.options.size();
        bool changed = fresh || m.voted != progState_.voted || m.voters != progState_.voters || m.mine != progState_.mine;
        for (size_t i = 0; !changed && i < m.options.size(); ++i) changed = m.options[i].votes != progState_.options[i].votes;
        progState_ = m;
        progStateAt_ = NowMs();
        if (fresh) for (const std::string& l : ProgVoteLines(m)) ui::ShowLine("SERVER", style::kBone, l);
        else if (changed) ui::ShowLine("SERVER", style::kBone, ProgTallyLine(m));
    }

    // /fight <n> votes, /fight (the host) starts a vote. A client's pick goes to the host as a ProgressionVote; the host counts its own.
    bool FightCommandLine(const std::string& line) {
        const FightCommand c = ParseFightCommand(line);
        if (c.kind == FightCommand::Kind::None) return false;
        auto say = [](const std::string& t) { ui::ShowLine("HSMMod", style::kBone, t); };
        if (!net_ || IsServer()) { say("Fight votes work in a hosted Progression session, in the Tavern."); return true; }
        if (c.kind == FightCommand::Kind::Bad) { say("/fight <number> votes for the next fight; the host's /fight starts a vote."); return true; }
        if (IsHost()) {
            if (c.kind == FightCommand::Kind::Start) {
                if (progVote_.Running()) say("A fight vote is already running: /fight <number>.");
                else if (!progressionHub_) say("There are no next fights to vote on here: this is for the Tavern of a Progression session.");
                else if (!StartProgVote("host command")) say("No vote: fewer than two fights are offered, or nobody else is here.");
                return true;
            }
            if (!progVote_.Running()) { say("No fight vote is running."); return true; }
            ProgVoteMsg m; m.kind = ProgVoteKind::Pick; m.seq = progSeq_; m.pick = c.option;
            if (c.option >= progNames_.size()) say("There are only " + std::to_string(progNames_.size()) + " fights to vote on.");
            else HostFightPick(kHostSlot, m);
            return true;
        }
        if (c.kind == FightCommand::Kind::Start) { say("Only the host starts a fight vote."); return true; }
        if (progState_.options.empty()) { say("No fight vote is running."); return true; }
        if (c.option >= progState_.options.size()) { say("There are only " + std::to_string(progState_.options.size()) + " fights to vote on."); return true; }
        ProgVoteMsg m; m.kind = ProgVoteKind::Pick; m.seq = progState_.seq; m.pick = c.option;
        net_->Send(hostPeer_, kChanReliable, Encode(m), true);
        return true;
    }

    // role=server: admin commands written to HSMMod.cmd (the Pelican egg forwards its console there), read each second.
    // The file is renamed before it is read, so a line appended meanwhile lands in a fresh file for the next round.
    void ConsoleTick() {
        const uint32_t now = NowMs();
        if (!DueAt(now, nextConsolePoll_)) return;
        nextConsolePoll_ = now + 1000;
        const std::wstring path = InstanceFilePath(L"HSMMod", L".cmd"), work = path + L".work";
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        if (!MoveFileExW(path.c_str(), work.c_str(), MOVEFILE_REPLACE_EXISTING)) return;
        std::string text;
        if (FILE* f = _wfopen(work.c_str(), L"rb")) {
            text.resize(16384);
            text.resize(std::fread(text.data(), 1, text.size(), f));
            std::fclose(f);
        }
        DeleteFileW(work.c_str());
        size_t pos = 0;
        for (int lines = 0; pos < text.size() && lines < 32; ++lines) {
            size_t end = text.find('\n', pos);
            if (end == std::string::npos) end = text.size();
            std::string line = SanitizeChat(text.substr(pos, end - pos));
            pos = end + 1;
            if (line.empty()) continue;
            HSM_LOG("console: > %s", line.c_str());
            if (!ModerationLine(line, 0, true)) HSM_LOG("console: unknown command; try players, kick <name>, ban <name> [30m|2h|7d|perm], unban <name>, bans, clear [weapons|armor|rocks], say <text>");
        }
    }

    bool IsAdmin(uint32_t from) {
        if (!from) return true;                        // the player host, or the server console
        if (!IsServer()) return false;
        auto it = peers_.find(from);
        if (it == peers_.end() || (it->second.key >> 63)) return false;   // a key with the top bit has no Steam ID to check
        if (!adminsParsed_) { admins_ = ParseAdminList(cfg_.serverAdmins); adminsParsed_ = true; }
        return std::find(admins_.begin(), admins_.end(), it->second.key) != admins_.end();
    }

    std::string IssuerName(uint32_t from) const {
        if (from) { auto it = peers_.find(from); return it == peers_.end() ? std::string("?") : NameOfSlot(it->second.slot); }
        return IsServer() ? std::string("the server") : MyName();
    }

    // What a ban names: the Steam ID; empty when it is not known.
    std::string BanKeyOf(uint32_t peer) {
        auto it = peers_.find(peer);
        if (it == peers_.end()) return {};
        return (it->second.key >> 63) ? std::string() : SteamBanKey(it->second.key);
    }

    // "#slot" or a name; false (and the issuer told why) when no single connected player matches.
    bool FindPeerTarget(const std::string& query, uint32_t from, uint32_t& peer) {
        std::vector<ModPlayer> players;
        for (const auto& [pp, q] : peers_) players.push_back({q.slot, NameOfSlot(q.slot)});
        uint8_t slot = 0;
        const TargetMatch m = FindTarget(query, players, slot);
        if (m == TargetMatch::NoMatch) { Reply(from, "No player matches '" + query + "'. /players lists them."); return false; }
        if (m == TargetMatch::Ambiguous) { Reply(from, "More than one player matches '" + query + "'; use their #number (/players)."); return false; }
        for (const auto& [pp, q] : peers_) if (q.slot == slot) { peer = pp; return true; }
        return false;
    }

    void ListPlayers(uint32_t from) {
        if (!net_ || !IsHost()) { Reply(from, "Not hosting a session."); return; }
        if (!IsServer()) Reply(from, "#0 " + MyName() + " (host)");
        if (peers_.empty()) { Reply(from, "No players connected."); return; }
        for (const auto& [pp, q] : peers_) {
            std::string line = "#" + std::to_string(q.slot) + " " + NameOfSlot(q.slot) + " (" + std::to_string(net_->RoundTripMs(pp)) + " ms)";
            if (!from) line += " " + BanKeyOf(pp);       // this machine only: the ID or address to ban
            Reply(from, line);
        }
    }

    void ListBans(uint32_t from) {
        const int64_t now = UnixNow();
        if (bans_.Prune(now)) SaveBans();
        const std::vector<const BanEntry*> b = bans_.Bans();
        if (b.empty()) { Reply(from, "No bans."); return; }
        const size_t shown = std::min<size_t>(b.size(), 8);
        for (size_t i = 0; i < shown; ++i) {
            const std::string left = b[i]->until ? DurationText(b[i]->until - now).replace(0, 4, "") + " left" : std::string("permanent");
            Reply(from, "#" + std::to_string(i + 1) + " " + (b[i]->name.empty() ? std::string("?") : b[i]->name) + " " + b[i]->key + ", " + left);
        }
        if (b.size() > shown) Reply(from, "... and " + std::to_string(b.size() - shown) + " more (HSMMod.bans). /unban #n or a name.");
        else Reply(from, "/unban #n or a name lifts one.");
    }

    // An answer to whoever typed the command: a client gets a SERVER chat line only it sees, this machine its chat/log.
    void Reply(uint32_t to, const std::string& text) {
        if (!to) { HSM_LOG("moderation: %s", text.c_str()); ui::ShowLine("HSMMod", style::kBone, text); return; }
        if (!net_) return;
        ChatLine c; c.fromSlot = kChatSystemSlot; c.text = text;
        net_->Send(to, kChanReliable, Encode(c), true);
    }

    // A SERVER line everyone in the session sees.
    void ServerSay(const std::string& text) {
        HSM_LOG("moderation: says: %s", text.c_str());
        ui::ShowLine("SERVER", style::kBone, SanitizeChat(text));
        if (!net_) return;
        ChatLine c; c.fromSlot = kChatSystemSlot; c.text = text;
        net_->Broadcast(kChanReliable, Encode(c), true);
    }

    // Kicked or banned: the client is told why, leaves the roster now, and its connection closes a moment later.
    void DropMember(uint32_t peer, RejectReason why, const std::string& detail = {}) {
        auto it = peers_.find(peer);
        if (it == peers_.end()) return;
        const uint8_t slot = it->second.slot;
        const uint64_t key = it->second.key;
        vote_.Left(key);
        RejectPeer(peer, why, detail);
        sessionModsDirty_ = true;
        peerSilence_.Forget(peer);
        peers_.erase(it);
        MeshRosterChanged(slot);
        props_.SlotLeft(slot);
        RemoveMember(slot, key);                       // no rejoin reservation for a kicked player
    }

    // Reject first; the disconnect follows kRejectLingerMs later so the Reject is not lost with the closed session.
    // detail: what the player is told to remove or install (mod rules), printable ASCII.
    void RejectPeer(uint32_t peer, RejectReason why, const std::string& detail = {}) {
        Reject r; r.reason = why; r.detail = detail.substr(0, kMaxRejectDetail);
        net_->Send(peer, kChanReliable, Encode(r), true);
        for (const auto& d : pendingDrops_) if (d.first == peer) return;
        pendingDrops_.push_back({peer, NowMs() + kRejectLingerMs});
    }

    // A banned (or just kicked) Steam ID; null when this peer may join.
    const BanEntry* BannedEntry(const NetEvent& ev) {
        LoadBans();
        return ev.steamId ? bans_.Find(SteamBanKey(ev.steamId), UnixNow()) : nullptr;
    }

    static int64_t UnixNow() { return int64_t(std::time(nullptr)); }

    void LoadBans() {
        if (bansLoaded_) return;
        bansLoaded_ = true;
        std::string text;
        if (FILE* f = _wfopen(InstanceFilePath(L"HSMMod", L".bans").c_str(), L"rb")) {
            text.resize(256u << 10);
            text.resize(std::fread(text.data(), 1, text.size(), f));
            std::fclose(f);
        }
        const size_t n = bans_.Parse(text, UnixNow());
        if (n) HSM_LOG("moderation: %zu ban(s) loaded from HSMMod.bans", n);
    }

    void SaveBans() {
        const std::wstring path = InstanceFilePath(L"HSMMod", L".bans"), tmp = path + L".tmp";
        const std::string text = bans_.Serialize();
        FILE* f = _wfopen(tmp.c_str(), L"wb");
        if (!f) { HSM_LOG("moderation: could not write HSMMod.bans"); return; }
        const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
        std::fclose(f);
        if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) HSM_LOG("moderation: could not write HSMMod.bans");
    }

    // A client the host refused (full, other version, kicked, banned): back to the menu, out of the Steam lobby, told why.
    // Without this the client sat in the lobby waiting for a Welcome that never came (N2).
    void OnRejected(RejectReason why, const std::string& detail) {
        const char* msg = "The host refused the connection.";
        switch (why) {
            case RejectReason::BadRevision: msg = "The host runs another HSMMod version; everyone needs the same one."; break;
            case RejectReason::BuildMismatch: msg = "The host runs another build of Half Sword; everyone needs the same one."; break;
            case RejectReason::Full: msg = "The session is full."; break;
            case RejectReason::Malformed: break;
            case RejectReason::Kicked: msg = "The host kicked you from the lobby. You can join again."; break;
            case RejectReason::Banned: msg = "You are banned from this lobby (by the host, an admin or a vote)."; break;
            case RejectReason::WrongPassword: msg = "Wrong password"; break;
            case RejectReason::TooManyTries: msg = "Too many wrong tries: wait 60 s"; break;
            case RejectReason::ModBuild: msg = "The host runs another HSMMod build; everyone needs the same one."; break;
            case RejectReason::ModsNotAllowed: msg = "The host's mod rules do not allow your mods."; break;
            case RejectReason::ModifiedClient: msg = "Your HSMMod did not pass the host's check: reinstall the release."; break;
        }
        // Mod rules: the host says what to remove or install (session/hsm_mod_rules.h); that replaces the generic line.
        const bool modReason = why == RejectReason::ModBuild || why == RejectReason::ModsNotAllowed || why == RejectReason::ModifiedClient;
        const std::string text = modReason && !detail.empty() ? detail
                               : why == RejectReason::BadRevision ? VersionRefusalText(detail, game::kModVersion)   // detail: the host's version (#3073)
                               : why == RejectReason::Full && detail == "held" ? std::string("The session is full: a seat is held for a player who dropped. Try again in a minute.")
                               : std::string(msg);
        HSM_LOG("client: rejected by the host (reason %d%s%s); leaving", int(why), detail.empty() ? "" : ": ", detail.c_str());
        const bool fight = InFightLevel();
        const steam::SteamId lobbyId = lobby_.id();
        EndMigrationOnLeave("rejected by the host");
        welcomed_ = false;                             // the lobby's onLeft must not open the menu a second time
        if (steamMode()) lobby_.Leave();
        ResetNetwork("rejected by the host");
        ui::Notify(notices::Plain(NoticeKind::Error, "LOBBY", text, "rejected"));
        if (why == RejectReason::WrongPassword && steamMode() && lobbyId) lobby_.AskPassword(lobbyId, msg);   // the page asks again (menu.cpp)
        else notice_ = text;                           // shown on the multiplayer page, which opens for it (menu.cpp)
        if (fight) game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    std::string TakeNotice() override { std::string n; n.swap(notice_); return n; }
    bool TakeLobbyPage() override {
        const bool due = lobbyPageUntil_ && !DueAt(NowMs(), lobbyPageUntil_);
        lobbyPageUntil_ = 0;
        return due;
    }
    std::string CryptsStatus() override {
        return GatherOn() ? CryptsLine(gatherClock_.phase(), gatherSelf_, gatherClock_.LeftMs(NowMs()), gatherClock_.together(), graveRun_) : std::string();
    }

    // ------------------------------------------------------------------ the multiplayer menus (match/hsm_mp_scene.h)
    bool InSession() const override { return net_ && (IsHost() || welcomed_); }

    MpVoice VoiceView() override {
        const uint32_t now = NowMs();
        voiceMeterUntil_ = now + 1500;   // the menu is open: keep the microphone recording for the meter
        MpVoice v;
        const bool inLobby = steamMode() && lobby_.InLobby();
        v.session = inLobby || net_;
        v.host = net_ ? IsHost() : inLobby ? lobby_.IsHost() : true;
        v.server = IsServer();
        v.reach = MyReach(); v.cut = cfg_.voiceCut;
        v.mic = cfg_.voiceMic; v.levelDb = int(std::lround(cfg_.voiceLevelDb)); v.key = cfg_.voiceKey;
        v.volumePct = int(std::lround(cfg_.voiceVolume * 100.f)); v.device = cfg_.voiceDevice;
        v.devices = voice_.Devices(now);
        v.monitor = voice_.Monitor();
        v.micDb = voice_.MicLevelDb(now);
        v.gateOpen = voice_.GateOpen();
        v.sending = voice_.MeTalking();
        v.recording = voice_.Recording();
        v.source = voice_.SourceName();
        return v;
    }

    void SetVoiceReach(voice::Reach r) override {
        if (IsServer() || r == MyReach()) return;   // a role=server host only relays
        cfg_.voice = r != voice::Reach::Off;
        if (r != voice::Reach::Off) cfg_.voiceReach = r;
        HSM_LOG("voice: voice chat set to %s from the menu", voice::ReachIni(r));
        if (!SaveIniValues({{"voice", cfg_.voice ? "1" : "0"}, {"voice_reach", voice::ReachIni(cfg_.voiceReach)},
                            {"voice_mode", voice::MicIni(cfg_.voiceMic)}, {"voice_moved", "1"}}))   // the player's own choice from now on (#1431)
            HSM_LOG("voice: could not write voice/voice_reach to HSMMod.ini");
        if (r == voice::Reach::Off) for (uint8_t e = 1; e < voice::kMaxSpeakers; ++e) voice_.Forget(e);
    }

    void SetVoicePrefs(const MpVoice& v) override {
        cfg_.voiceMic = v.mic;
        cfg_.voiceCut = v.cut;
        cfg_.voiceLevelDb = float(std::clamp(v.levelDb, voice::kLevelMinDb, voice::kLevelMaxDb));
        if (v.key) cfg_.voiceKey = v.key;
        cfg_.voiceVolume = float(std::clamp(v.volumePct, 0, voice::kVolumeMaxPct)) / 100.f;
        cfg_.voiceDevice = v.device;
        voice_.Configure(VoiceSettingsFromConfig());
        voiceConfigured_ = true;
        if (!SaveIniValues({{"voice_mode", voice::MicIni(cfg_.voiceMic)}, {"voice", cfg_.voice ? "1" : "0"}, {"voice_moved", "1"},
                            {"voice_cut", cfg_.voiceCut ? "1" : "0"},
                            {"voice_device", cfg_.voiceDevice},
                            {"voice_level_db", std::to_string(int(cfg_.voiceLevelDb))},
                            {"voice_key", voice::VoiceKeyIni(cfg_.voiceKey)},
                            {"voice_volume", std::to_string(int(std::lround(cfg_.voiceVolume * 100.f)))}}))
            HSM_LOG("voice: could not write the voice settings to HSMMod.ini");
    }

    void SetVoiceMonitor(bool on) override { voice_.SetMonitor(on); }

    int PingOfSlot(uint8_t slot, uint32_t now) {
        if (IsHost()) { const std::optional<uint32_t> p = PeerOfSlot(slot); return p ? int(net_->RoundTripMs(*p)) : -1; }
        const PingSummary s = pings_.Summary(slot, now);
        if (s.medianMs != kPingUnknown) return s.medianMs;
        if (slot == kHostSlot && hostPeer_) return int(net_->RoundTripMs(hostPeer_));
        return -1;
    }
    std::string RouteOfSlot(uint8_t slot) const {
        if (IsHost()) return "direct";
        if (slot == kHostSlot) return "direct";
        if (const uint8_t via = DetourClientOn() ? detour_.RelayFor(slot) : 0) return "through " + NameOfSlot(via);
        return meshOn_ && meshPeers_.PeerOfSlot(slot) ? "direct" : "through the host";
    }
    void FillListen(MpPlayer& p) const {
        const auto it = listen_.find(RealNameOfSlot(p.slot));
        if (it != listen_.end()) { p.muted = it->second.muted; p.volumePct = it->second.volumePct; }
    }

    std::vector<MpPlayer> Players() override {
        std::vector<MpPlayer> out;
        if (!InSession()) return out;
        const uint32_t now = NowMs();
        auto add = [&](uint8_t slot) {
            MpPlayer p;
            p.slot = slot;
            const uint8_t e = Roster::EntityForSlot(slot);
            p.me = e == MyEntity();
            p.host = slot == kHostSlot;
            p.name = p.me ? MyName() : NameOfSlot(slot);
            p.talking = p.me ? voice_.MeTalking() : voice_.Talking(e, now);
            if (!p.me) { p.pingMs = PingOfSlot(slot, now); p.route = RouteOfSlot(slot); FillListen(p); }
            p.canKick = IsHost() && !p.me && !p.host;
            p.canVote = !IsHost() && !p.me && !p.host;
            p.canVoteBan = p.canVote && !hostHasFighter_;   // a role=server session
            out.push_back(std::move(p));
        };
        if (IsHost()) {
            if (localFighter_) add(kHostSlot);
            std::vector<uint8_t> slots;
            for (const auto& [peer, q] : peers_) slots.push_back(q.slot);
            std::sort(slots.begin(), slots.end());
            for (uint8_t s : slots) add(s);
        } else {
            for (const FighterEntry& f : info_.fighters) {
                if (f.entity < 1 || f.entity > kMaxFighters || NoSuchFighter(f.entity)) continue;
                add(uint8_t(f.entity - 1));
            }
        }
        return out;
    }

    std::vector<JoinedBuild> JoinedBuilds() const override {
        std::vector<JoinedBuild> out;
        for (const auto& [peer, p] : peers_) if (!(p.key >> 63)) out.push_back({p.key, p.modBuild});   // a key with the top bit has no Steam ID
        return out;
    }

    LobbyModsLocal ModsView() override {
        LobbyModsLocal l;
        if (!InSession()) return l;
        l.host = IsHost();
        auto seat = [&](uint8_t slot) {
            if (slot >= kModSlots) return;
            l.names[slot] = Roster::EntityForSlot(slot) == MyEntity() ? MyName() : NameOfSlot(slot);
            l.present |= 1u << slot;
        };
        if (!l.host) {
            for (const FighterEntry& f : info_.fighters)
                if (f.entity >= 1 && f.entity <= kMaxFighters && !NoSuchFighter(f.entity)) seat(uint8_t(f.entity - 1));
            l.haveList = sessionModsSeen_;
            l.mods = sessionMods_;
            for (const SessionModEntry& e : l.mods.entries) l.present |= e.slots;   // a fighter not seen yet
            return l;
        }
        // The host: what ModRulesTick last sent; with mod_rules=0 (nothing is sent) the same union, built here.
        const std::vector<SlotReport> reports = SessionReports();
        for (const SlotReport& r : reports) seat(r.slot);
        const bool ruled = ModRulesOn() && hostRuleSet_;
        l.mods = ruled ? sessionMods_ : BuildSessionMods(reports);
        l.haveList = game::modrules::Own().complete || !localFighter_;
        if (!ruled) return l;
        const uint32_t now = NowMs();
        for (const auto& [id, p] : peers_) {
            ModPending q;
            q.held = p.mods.held;
            q.graceSeconds = GraceSecondsLeft(p.mods.grace, now);
            if (!q.held && q.graceSeconds == 0) continue;
            q.name = NameOfSlot(p.slot);
            q.haveList = p.mods.haveList;
            if (q.haveList) q.result = CheckMods(hostRule_, p.mods.report);
            l.pending.push_back(std::move(q));
        }
        return l;
    }

    void SetPlayerListen(uint8_t slot, bool muted, int volumePct) override {
        const std::string name = RealNameOfSlot(slot);
        if (name.empty()) return;
        listen_[name] = voice::Listen{muted, std::clamp(volumePct, 0, voice::kVolumeMaxPct)};
        HSM_LOG("voice: slot%u %s, volume %d%% (this machine only)", unsigned(slot), muted ? "muted" : "unmuted", volumePct);
    }

    // Host: set or clear the lobby password. Nobody is kicked; every accepted peer gets the new one (empty: open again).
    void SetLobbyPassword(const std::string& password) override {
        if (!steamMode() || !lobby_.IsHost()) return;
        lobby_.SetPassword(password);
        HSM_LOG("lobby: password %s", lobby_.Password().empty() ? "cleared" : "set");
        if (!net_) return;
        const std::vector<uint8_t> msg = Encode(LobbySecretMsg{lobby_.Password()});
        for (const auto& [peer, p] : peers_) net_->Send(peer, kChanReliable, msg, true);
    }

    void KickPlayer(uint8_t slot, bool ban) override {
        if (!net_ || !IsHost() || slot == kHostSlot) return;
        ModerationLine(std::string(ban ? "/ban #" : "/kick #") + std::to_string(slot), 0, false);
    }
    void MenuVoteLine(const std::string& line) {
        if (!InSession()) return;
        if (IsHost()) ModerationLine(line, 0, false); else SendChat(line);
    }
    void VoteKickPlayer(uint8_t slot) override { if (slot != kHostSlot) MenuVoteLine("/votekick #" + std::to_string(slot)); }
    void VoteBanPlayer(uint8_t slot) override { if (slot != kHostSlot) MenuVoteLine("/voteban #" + std::to_string(slot)); }
    void CastVote(bool yes) override { MenuVoteLine(yes ? "/yes" : "/no"); }

    MpVote Vote() override {
        MpVote v;
        if (!InSession()) return v;
        VoteStateMsg m = IsHost() ? VoteStateFor(kHostVoterKey, NowMs()) : voteState_;
        if (m.target == kVoteNone) return v;
        v.active = true; v.target = m.target; v.yes = m.yes; v.no = m.no; v.needed = m.needed; v.voters = m.voters;
        v.secondsLeft = m.secondsLeft; v.mine = m.mine; v.ban = m.ban != 0;
        v.name = IsHost() ? voteTargetName_ : NameOfSlot(m.target);
        if (IsHost() && (!localFighter_ || IsServer())) v.mine = kVoteNotVoter;
        return v;
    }

    std::vector<std::string> NetworkLines() override {
        std::vector<std::string> out;
        if (!InSession()) { out.push_back("Not in a session."); return out; }
        const uint32_t now = NowMs();
        out.push_back(std::string("Role: ") + (IsServer() ? "server host" : IsHost() ? "host" : "client") + " (Steam)");
        out.push_back("Players: " + std::to_string(IsHost() ? ConnectedSlots().size() : info_.fighters.size()));
        if (!IsHost()) {
            const int ms = PingOfSlot(kHostSlot, now);
            out.push_back("Ping to the host: " + (ms >= 0 ? std::to_string(ms) + " ms" : std::string("not measured")));
        }
        out.push_back(std::string("Direct client links (mesh): ") + (IsHost() ? (MeshHost() ? "offered" : "off") : (meshOn_ ? "on" : "off")));
        if (IsHost()) {
            out.push_back(std::string("Detours: ") + (DetourHost() ? "on, plan " + std::to_string(detourEpoch_) : "off (needs direct links between players)"));
        } else if (DetourClientOn()) {
            int via = 0;
            for (uint8_t s = 1; s < kMaxFighters; ++s) if (detour_.RelayFor(s)) ++via;
            out.push_back("Detours: plan " + std::to_string(detour_.Epoch()) + ", " + std::to_string(via) + " through a relay, relaying " +
                          std::to_string(detour_.RelayPairs()));
        } else {
            out.push_back("Detours: off");
        }
        out.push_back("Voice chat: " + ReachLabel(MyReach()));
        return out;
    }

    void LeaveSession() override {
        if (!net_ && !(steamMode() && lobby_.InLobby())) return;
        if (leaveDueAt_) return;                       // already leaving (the results of the shared run are on their way)
        HSM_LOG("session: leaving from the menu (%s)", net_ && IsHost() ? "host" : "client");
        // The host of the shared Crypts run: a host who leaves ends the run (docs/PLAN_CRYPTS_COOP.md). The results go to
        // everyone first, with the reason, and the sessions close a moment later so they arrive; the clients show them and go
        // back to the menu instead of waiting for a new host (MigrateWhenHostGone).
        if (net_ && IsHost() && TogetherRun() && graveRun_) {
            runHostLeft_ = true;
            const crypt::CryptRunMsg m = runBook_.Results(crypt::RunEnd::HostLeft);
            net_->Broadcast(kChanReliable, Encode(m), true);
            leaveDueAt_ = NowMs() + kHostLeaveGraceMs;
            if (!leaveDueAt_) leaveDueAt_ = 1;
            HSM_LOG("crypt coop: the host leaves the shared run: its results (%zu row(s), the host left) went to everyone; leaving in %u ms",
                    m.rows.size(), kHostLeaveGraceMs);
            return;
        }
        FinishLeave();
    }
    void FinishLeave() {
        leaveDueAt_ = 0;
        EndMigrationOnLeave("left from the menu");
        const bool fight = InFightLevel();
        welcomed_ = false;                             // the lobby's onLeft must not open the menu a second time
        if (steamMode()) lobby_.Leave();
        if (net_) ResetNetwork("left from the menu");
        if (fight) game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    std::string ClassName() const override { return ResolveClass(cfg_.className, cfg_.classCustom) ? cfg_.className : std::string(kPlainClass); }
    ClassSheet ClassValue() const override { return MyClass(); }
    void SetCustomClass(const ClassSheet& sheet) override {
        const int slot = CustomClassSlot(cfg_.className);
        if (slot < 0) return;
        const std::optional<ClassSheet> before = DecodeClass(cfg_.classCustom[slot]);
        cfg_.classCustom[slot] = EncodeClass(sheet);
        if (!SaveIniValues({{"class_custom" + std::to_string(slot + 1), cfg_.classCustom[slot]}})) HSM_LOG("classes: could not save %s", cfg_.className.c_str());
        if (!before || ClassWolverinePartsDiffer(*before, sheet)) RefreshWolverine();   // Half Wolverine reads its file once: stats alone don't need it
        lobby_.RepublishMyCard();
    }
    void SetClassName(const std::string& name, bool picked = true) override {
        if (!ResolveClass(name, cfg_.classCustom)) return;
        cfg_.className = name;
        HSM_LOG("classes: picked %s", name.c_str());
        if (!SaveIniValues({{"class", name}})) HSM_LOG("classes: could not write class=%s to HSMMod.ini", name.c_str());
        if (picked) RefreshWolverine();
        lobby_.RepublishMyCard();
    }
    bool ClassSlotUsed(const std::string& name) const override {
        const int slot = CustomClassSlot(name);
        return slot >= 0 && !cfg_.classCustom[slot].empty();
    }
    bool NewClass() override {
        for (int i = 0; i < kCustomClassSlots; ++i) {
            if (!cfg_.classCustom[i].empty()) continue;
            cfg_.classCustom[i] = EncodeClass(ClassSheet{});
            cfg_.classCustomName[i].clear();
            if (!SaveIniValues({{"class_custom" + std::to_string(i + 1), cfg_.classCustom[i]}, {"class_custom" + std::to_string(i + 1) + "_name", ""}})) HSM_LOG("classes: could not save the new class");
            SetClassName(CustomClassName(i));
            return true;
        }
        return false;
    }
    // Half Wolverine reads its settings once, when UE4SS starts it. So a picked class's parts go into its file, and UE4SS is asked to reload
    // its mods, by its own hot reload key (Ctrl+R). Only in the menus, where nothing is using what's being reloaded. It's not been wrong to
    // skip this: the class screen still says to restart until the file and the mod agree.
    void RefreshWolverine() {
        if (!cfg_.classWolverine || !cfg_.ue4ss) return;
        game::modrules::ApplyWolverineFile(cfg_);
        if (cfg_.wolverineRefresh && HasWolverine()) wolverineReload_.Changed(NowMs());
    }
    // The file's already written: this tells UE4SS to read it, once things have settled. The keys go to whichever window has focus, so only ever to the game's.
    ClassReloadGate wolverineReload_;
    void TickWolverineReload() {
        if (!wolverineReload_.pending) return;
        DWORD focusedProcess = 0;
        const HWND focused = GetForegroundWindow();
        if (focused) GetWindowThreadProcessId(focused, &focusedProcess);
        if (!wolverineReload_.Due(NowMs(), focused && focusedProcess == GetCurrentProcessId() && !InFightLevel())) return;
        INPUT keys[4] = {};
        keys[0].type = keys[1].type = keys[2].type = keys[3].type = INPUT_KEYBOARD;
        keys[0].ki.wVk = VK_CONTROL; keys[1].ki.wVk = 'R';
        keys[2].ki.wVk = 'R'; keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
        keys[3].ki.wVk = VK_CONTROL; keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
        const UINT sent = SendInput(4, keys, sizeof(INPUT));
        HSM_LOG("classes: asked UE4SS to reload its mods, so Half Wolverine picks up %s (%u of 4 keys)", cfg_.className.c_str(), sent);
    }
    void DeleteClass() override {
        const int slot = CustomClassSlot(cfg_.className);
        if (slot < 0) return;
        cfg_.classCustom[slot].clear();
        cfg_.classCustomName[slot].clear();
        HSM_LOG("classes: deleted %s", cfg_.className.c_str());
        if (!SaveIniValues({{"class_custom" + std::to_string(slot + 1), ""}, {"class_custom" + std::to_string(slot + 1) + "_name", ""}})) HSM_LOG("classes: could not save the deletion");
        SetClassName(kPlainClass);
    }
    bool ClassesUnrestricted() const override { return UnrestrictedHere(); }
    bool CanSetUnrestricted() const override { return !lobby_.InLobby() || lobby_.IsHost(); }
    double ClassPowerLimit() const override { return PowerLimitHere(); }
    // The Classes row of this machine's lobbies, the same setting as mod_classes=. mod_rules watches the file, so a lobby it's hosting changes too.
    void SetClassesUnrestricted(bool on) override {
        if (!CanSetUnrestricted()) return;
        ModChoice c = game::modrules::Chosen();
        c.classes = on ? ClassesMode::Unrestricted : ClassesMode::On;
        if (!on) c.blockHse = true;   // Classes holds everyone to the budget; HS Enhancer allowed is the true unrestricted
        ChooseRule(c, "classes");
        if (!on && IsHackerClass(cfg_.className)) SetClassName(kPlainClass);   // its tab is hidden now, so it can't stay picked out of sight
    }
    bool AllowHse() const override { return !lobby_.BlockHse(); }
    // HS Enhancer is the true unrestricted: where it's allowed, someone using it has no class and no limits, only what HS Enhancer does.
    bool ClassesOff() const override { return !lobby_.BlockHse() && !game::modrules::HseLocked() && (enhancer::Detected() || ReadRuleMods(ue4ss::ReportMods()).hse); }
    // The MODS tab's one HS Enhancer switch ([mod] block_hse=), from the classes checkbox as well.
    void SetAllowHse(bool on) override {
        if (!CanSetUnrestricted()) return;
        ModChoice c = game::modrules::Chosen();
        c.blockHse = !on;
        if (on && ClassesOn(c.classes)) c.classes = ClassesMode::Unrestricted;   // the rest of the lobby isn't held to the budget against them
        ChooseRule(c, "hse");
    }
    // The rule of this machine's lobbies, through the MODS tab's choice (one INI write, no re-read; the lobby it's hosting changes too).
    void ChooseRule(const ModChoice& c, const char* who) {
        if (c == game::modrules::Chosen()) return;
        const ModChoiceStrings keys = KeysOfChoice(c);
        cfg_.modRule = keys.modRule; cfg_.modClasses = keys.modClasses;
        lobby_.hostClasses = c.classes;
        const bool saved = game::modrules::SetChoice(c);
        HSM_LOG("%s: my lobbies are now %s%s", who, RuleSummary(game::modrules::HostRule(lobby_)).c_str(), saved ? "" : " (could not save the mod rule)");
    }
    bool HasWolverine() const override { return ue4ss::ReportMods().find("HalfWolverine") != std::string::npos; }
    std::string ClassLabel(const std::string& name) const override { return hsm::ClassLabel(name, cfg_.classCustomName); }
    std::string ClassOwnName() const override {
        const int slot = CustomClassSlot(cfg_.className);
        return slot >= 0 && ClassNameProblem(cfg_.classCustomName[slot]).empty() ? cfg_.classCustomName[slot] : std::string();
    }
    std::string NameClass(const std::string& name) override {
        const int slot = CustomClassSlot(cfg_.className);
        if (slot < 0) return "Built-in classes keep their names.";
        if (!name.empty()) {
            if (std::string problem = ClassNameProblem(name); !problem.empty()) { HSM_LOG("classes: refused a name for %s", cfg_.className.c_str()); return problem; }
            for (int i = 0; i < kCustomClassSlots; ++i)
                if (i != slot && SameNameAnyCase(name, cfg_.classCustomName[i])) return "Another of your classes has that name.";
        }
        cfg_.classCustomName[slot] = name;
        HSM_LOG("classes: %s is now called '%s'", cfg_.className.c_str(), name.c_str());
        if (!SaveIniValues({{"class_custom" + std::to_string(slot + 1) + "_name", name}})) HSM_LOG("classes: could not save the name of %s", cfg_.className.c_str());
        lobby_.RepublishMyCard();
        return {};
    }
    std::string ClassNote() const override {
        if (ClassesOff()) return "HS Enhancer is on, so classes are off for you here: your fighter is whatever HS Enhancer says, with no limits. Other players can see what you're running.";
        const ClassSheet sheet = MyClass();
        const NamedClass* named = FindClassNamed(ClassName());
        std::string note = named ? named->note : "Your own class. Change it below.";
        if (!lobby_.InClassesLobby() && lobby_.InLobby()) {   // #3396: said first, naming the rule and who can change it
            bool ruled = false;
            const ModRule rule = lobby_.RoomRule(&ruled);
            if (lobby_.IsHost() && !ModRulesOn()) ruled = false;   // it names Anything, but its rows are off (mod_rules=0)
            note = ClassesOffNote(ruled, lobby_.IsHost()) + " " + note;
        }
        const int shownPower = ClassPowerShown(ClassPoints(sheet));
        note += " Power " + std::string(shownPower > 0 ? "+" : "") + std::to_string(shownPower) + ".";
        const std::vector<std::string> problems = ClassProblems(sheet, UnrestrictedHere(), PowerLimitHere());
        if (!problems.empty()) note += " Can't be used: " + problems[0] + " (the limit is +" + std::to_string(ClassPowerShown(PowerLimitHere())) + ").";
        if (ClassNeedsWolverine(sheet)) {
            if (ue4ss::ReportMods().find("HalfWolverine") == std::string::npos) note += " Needs Half Wolverine, which isn't on.";
            else if (!WolverineFileMatches(ReadWolverineIni(), sheet)) note += " Pick this class again to set its Half Wolverine parts.";
        }
        return note;
    }
    std::string Nickname() const override { return cfg_.nickname; }
    std::string SetNickname(const std::string& typed) override {
        const std::string clean = CleanNickname(typed);
        if (NameHasSlur(clean)) return "That nickname isn't allowed.";
        cfg_.nickname = clean;
        lobby_.SetNickname(clean);
        HSM_LOG("names: nickname is %s", clean.empty() ? "empty (the Steam name shows)" : clean.c_str());
        if (!SaveIniValues({{"nickname", clean}})) HSM_LOG("names: could not write nickname to HSMMod.ini");
        return std::string();
    }
    bool HideNames() const override { return cfg_.hideNames; }
    void SetHideNames(bool on) override {
        cfg_.hideNames = on;
        lobby_.SetHideNames(on);
        HSM_LOG("names: HIDE PLAYER NAMES %s", on ? "on" : "off");
        if (!SaveIniValues({{"hide_names", on ? "1" : "0"}})) HSM_LOG("names: could not write hide_names to HSMMod.ini");
    }
    int CareerSlot() const override { return cfg_.progressionSlot; }
    void SetCareerSlot(int slot) override {   // public #4660: takes effect at the next career load, never mid-session for a career held
        cfg_.progressionSlot = hsm::session::ClampCareerSlot(slot);
        HSM_LOG("career: slot %d picked for the next Progression%s", cfg_.progressionSlot, saveGuard_.CareerLoaded() ? " (the career held now keeps its own slot until it is written back)" : "");
        if (!SaveIniValues({{"progression_slot", std::to_string(cfg_.progressionSlot)}})) HSM_LOG("career: could not write progression_slot to HSMMod.ini");
    }
    bool NameTagsOn() const override { return cfg_.nameTags; }
    void SetNameTags(bool on) override {
        cfg_.nameTags = on;
        HSM_LOG("names: name tags %s", on ? "on" : "off");
        if (!SaveIniValues({{"name_tags", on ? "1" : "0"}})) HSM_LOG("names: could not write name_tags to HSMMod.ini");
    }
    bool JoinSound() const override { return cfg_.joinSound; }
    void SetJoinSound(bool on) override {   // #4435: the join sound's switch on the SETTINGS page, as well as in HSMMod.ini
        cfg_.joinSound = on;
        HSM_LOG("lobby: JOIN SOUND %s", on ? "on" : "off");
        if (on) adapter_.PlayUiSound("ButtonSound");   // what it sounds like
        if (!SaveIniValues({{"join_sound", on ? "1" : "0"}})) HSM_LOG("lobby: could not write join_sound to HSMMod.ini");
    }
    std::string LobbyName() const override { return cfg_.lobbyName; }
    std::string SetLobbyName(const std::string& typed) override {
        const std::string clean = CleanLobbyName(typed);
        if (NameHasSlur(clean)) return "That lobby name isn't allowed.";
        cfg_.lobbyName = clean;
        lobby_.SetName(clean);
        if (!SaveIniValues({{"lobby_name", clean}})) HSM_LOG("names: could not write lobby_name to HSMMod.ini");
        return std::string();
    }
    // The new host in the "host left" line: their Steam name, cleaned; "Another player" when it is empty or the names are hidden.
    std::string NewHostName(steam::SteamId owner) const {
        const std::string n = cfg_.hideNames ? std::string() : CleanPeerName(steam::PersonaName(owner));
        return n.empty() ? std::string("Another player") : n;
    }
    Region RegionPick() const override { return cfg_.region; }
    Region RegionGuessed() const override { return regionGuess_.region; }
    void SetRegionPick(Region r) override {
        cfg_.region = r;
        regionPollAt_ = 0;   // Auto asks the relay again now
        HSM_LOG("region: picked %s", RegionKey(r));
        if (!SaveIniValues({{"region", RegionKey(r)}})) HSM_LOG("region: could not write region to HSMMod.ini");
        lobby_.SetRegion(EffectiveRegion(cfg_.region, regionGuess_.region));
    }
    // Auto: the nearest Steam relay data centre by direct ping (session/hsm_region.h). Steam measures them a few seconds after it
    // starts: ask every 3 s until the answer is clear, then once a minute. Logged when the answer changes.
    // Steam rich presence (#4162): what friends read beside my name, and the lobby as a player group. Every 2 s, sent on change.
    uint32_t presenceAt_ = 0;
    std::string presenceSent_, presenceGroup_;
    int64_t presenceJoinedUnix_ = 0;   // when this machine entered the lobby (Discord presence timer)
    void PresenceTick() {
        const uint32_t now = NowMs();
        if (now - presenceAt_ < 2000) return;
        presenceAt_ = now;
        PresenceState p;
        p.inLobby = lobby_.InLobby();
        if (p.inLobby) {
            p.host = lobby_.IsHost();
            p.players = lobby_.PlayerCount(); p.maxPlayers = lobby_.MaxPlayers();
            p.mode = lobby_.Progression() ? std::string("Progression (co-op)") : ModeNameFor(lobby_.config(), p.players, p.maxPlayers);
            p.fighting = InFightLevel();
            if (const MapInfo* m = p.fighting ? FindMap(currentLevel_) : nullptr) p.map = m->display;
        }
        const std::string line = PresenceStatus(p);
        if (p.inLobby && !presenceJoinedUnix_) presenceJoinedUnix_ = int64_t(std::time(nullptr));   // Discord's elapsed timer: since the lobby was joined
        if (!p.inLobby) presenceJoinedUnix_ = 0;
        discord::Set(DiscordActivityFor(p, presenceJoinedUnix_));                                      // #4162: the worker sends only a change
        const std::string group = p.inLobby ? std::to_string(lobby_.id()) : std::string();
        if (line == presenceSent_ && group == presenceGroup_) return;
        if (!line.empty()) steam::SetRichPresence("status", line);   // Leave clears it
        steam::SetRichPresence("steam_player_group", group);
        steam::SetRichPresence("steam_player_group_size", group.empty() ? std::string() : std::to_string(p.players));
        if (line != presenceSent_) HSM_LOG("steam: presence \"%s\"", line.c_str());
        presenceSent_ = line; presenceGroup_ = group;
    }
    void RegionTick() {
        if (cfg_.region != Region::Auto) return;
        const uint32_t now = NowMs();
        if (now < regionPollAt_) return;
        const std::vector<PopPing> pings = steam::RelayPings();
        const RegionGuess g = GuessRegion(pings);
        regionPollAt_ = now + (RegionKnown(g.region) ? 60000u : 3000u);
        if (g.region != regionGuess_.region || (!regionLogged_ && !pings.empty())) {
            regionLogged_ = true;
            if (RegionKnown(g.region)) HSM_LOG("region: auto -> %s (nearest relay %s, %d ms)", RegionKey(g.region), g.pop.c_str(), g.pingMs);
            else HSM_LOG("region: auto -> unknown (%zu relay data centres measured, no clear nearest one)", pings.size());
        }
        regionGuess_ = g;
        lobby_.SetRegion(g.region);
    }
    bool HelpImprove() const override { return cfg_.helpImprove; }
    bool HelpImproveAsked() const override { return cfg_.helpImproveAsked; }
    // A new copy of the game, then this one quits. With modOff it gets -hsmrole=off for that launch only, so the mod is back the next
    // time the game starts the ordinary way. It waits for this one to close (-hsmwaitfor), so the two never share the mod's files and
    // this one's exit puts back what it set aside first. Steam's variables come with the environment.
    bool RestartGame(bool modOff) override {
        wchar_t exe[MAX_PATH * 2] = {};
        const DWORD n = GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        if (!n || n >= MAX_PATH * 2) return false;
        const std::string args = RelaunchArgs(CommandLineUtf8(), GetCurrentProcessId(), modOff);
        const char* what = modOff ? "play alone with the mod off" : "restart";
        const int w = MultiByteToWideChar(CP_UTF8, 0, args.c_str(), -1, nullptr, 0);
        if (w <= 0) return false;
        std::wstring wide(size_t(w), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, args.c_str(), -1, wide.data(), w);
        wide.pop_back();
        std::wstring line = L"\"" + std::wstring(exe) + L"\" " + wide;
        std::wstring dir(exe, n);
        dir.resize(dir.find_last_of(L"\\/") + 1);
        STARTUPINFOW si{}; si.cb = sizeof si;
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
            HSM_LOG("session: %s: could not start the game (error %lu)", what, GetLastError());
            return false;
        }
        CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        HSM_LOG("session: %s: started the game (pid %lu) with %s; quitting this one", what, pi.dwProcessId, args.c_str());
        // P1-9: this exit is on purpose. The shutdown below runs with the hooks and UE4SS live (unhooking while they may be running
        // is the worse risk), and a fault there must neither write a minidump nor file a crash report at the next start.
        NoteRestarting();
        LogExit();
        quitRequested_ = true;
        quitWhy_ = modOff ? "restarting with the mod off" : "restarting";
        return true;
    }
    void SetHelpImprove(bool on) override {
        cfg_.helpImprove = on;
        if (!on) ClearReportFactsSnapshot();
        hitProbe_.SetOn(on);
        claims_.SetAudit(on);
        standIns_.SetAudit(on);   // stop and discard motion diagnostics immediately when consent is withdrawn
        cfg_.helpImproveAsked = true;
        HSM_LOG("report: help improve the mod: %s", on ? "on" : "off");
        if (!SaveHelpImprove(on)) HSM_LOG("report: could not write help_improve=%d to HSMMod.ini", on ? 1 : 0);
    }

    // The relay's answers, on the game thread. Each request ends in exactly one outcome line (ReportOutcomeLine), shown
    // where the player can see it. A filed report is shared with the session so the others may add logs.
    void ReportTick() {
        CrashReportAtStart();
        const uint32_t now = NowMs();
        while (std::optional<report::Result> r = report::Poll()) {
            const ReportVerdict& v = r->verdict;
            const bool filing = r->job != ReportJob::Log;
            const bool manual = filing && reportIsManual_;
            const bool sameSession = reportSession_ == sessionGen_;   // a late answer is not shared into another session (R2)
            if (filing) reportIsManual_ = false;
            if (r->job == ReportJob::Crash && crashReportInFlight_) {
                crashReportInFlight_ = false;
                if (CrashReportAttemptConsumed(v.outcome, r->sent)) {
                    RememberCrashSent();
                    crashReportResolved_ = true;
                } else if (crashReportAttempts_ >= kCrashReportMaxAttempts) {
                    crashReportResolved_ = true;
                    HSM_LOG("report: the crash report failed before sending after %u attempts; no signature was persisted", unsigned(crashReportAttempts_));
                } else {
                    crashReportRetryAt_ = now + kCrashReportRetryMs;
                    HSM_LOG("report: the crash report did not leave this machine; retrying (attempt %u/%u)",
                            unsigned(crashReportAttempts_ + 1), kCrashReportMaxAttempts);
                }
            }
            // The cooldown counts reports the relay may have filed: a lost answer is no reason to send it again (R10).
            if (manual && v.outcome != ReportOutcome::NotSent && v.outcome != ReportOutcome::Refused) { reportedOnce_ = true; lastReportAt_ = now; }
            bool shared = false;
            if (filing && v.outcome == ReportOutcome::Done) {
                if (r->job == ReportJob::Report && !sameSession) HSM_LOG("report: %s was filed in an earlier session; not shared with this one", v.id.c_str());
                else if (ShareReport(v.id, v.token)) shared = true;
                else if (r->job == ReportJob::Crash) pendingShare_.Hold(v.id, v.token, now);   // filed in the menu: the next session gets it
            }
            ReportOutcomeToPlayer(ReportOutcomeLine(r->job, v, shared), notices::ReportResult(r->job, v, shared));
        }
        if (cfg_.helpImprove && (!crashFactsSnapshotAt_ || DueAt(now, crashFactsSnapshotAt_))) SaveReportFactsSnapshot(now);
        ReportOutcomeFlush();
        if (!report::Busy() && SessionUp()) {              // a crash report filed before this session: shared once
            std::string id, token;
            if (pendingShare_.Take(now, id, token) && ShareReport(id, token))
                HSM_LOG("report: shared the crash report %s with this session", id.c_str());
        }
        if (autoAttachDue_ && !report::Busy()) {           // help_improve: an offer that came while a send was busy
            autoAttachDue_ = false;
            if (reportOffer_.Open(now)) AutoAttach();
        }
    }

    // The outcome goes to the player once they can see it: the match chat is up, or the multiplayer page is open. The line
    // (with the issue link) is for the note under REPORT A BUG and the log; the notice is the short answer on screen. Until
    // then it waits, so an answer that comes back during a level change or with the pause menu up is not missed. The log
    // says what the player saw.
    void ReportOutcomeToPlayer(const std::string& line, const notices::Msg& notice) {
        if (line.empty()) return;
        reportHeld_.push_back({line, notice});
        while (reportHeld_.size() > 4) reportHeld_.pop_front();
        if (!ReportOutcomeVisible()) HSM_LOG("report: outcome held until the chat or the multiplayer page is on screen: %s", line.c_str());
    }

    static bool ReportOutcomeVisible() { return ui::ChatHudShown() || ui::PanelOpen(); }

    void ReportOutcomeFlush() {
        if (reportHeld_.empty() || !ReportOutcomeVisible()) return;
        for (const auto& [line, notice] : reportHeld_) {
            HSM_LOG("report: told the player: %s", line.c_str());
            ui::Notify(notice);
            reportStatus_ = line; ++reportStatusSeq_;
        }
        reportHeld_.clear();
    }

    bool SessionUp() const { return net_ && (IsHost() ? !peers_.empty() : bool(hostPeer_)); }

    // A filed report's id and token to everyone else in the session (the host relays a client's). false: nobody to tell.
    bool ShareReport(const std::string& id, const std::string& token) {
        if (!SessionUp()) return false;
        ReportShareMsg m; m.id = id; m.token = token;
        if (IsHost()) net_->Broadcast(kChanReliable, Encode(m), true);
        else net_->Send(hostPeer_, kChanReliable, Encode(m), true);
        return true;
    }

    void LoadReportFactsSnapshot() {
        if (crashFactsLoaded_) return;
        crashFactsLoaded_ = true;
        crashFacts_ = UnknownReportFacts();
        std::string json;
        if (FILE* f = _wfopen(InstanceFilePath(L"HSMMod", L".crashfacts").c_str(), L"rb")) {
            if (std::fseek(f, 0, SEEK_END) == 0) {
                const long size = std::ftell(f);
                if (size > 0 && size <= 8192 && std::fseek(f, 0, SEEK_SET) == 0) {
                    json.resize(size_t(size));
                    json.resize(std::fread(json.data(), 1, json.size(), f));
                }
            }
            std::fclose(f);
        }
        if (!json.empty() && !ReportFactsFromJson(json, crashFacts_)) {
            crashFacts_ = UnknownReportFacts();
            HSM_LOG("report: previous-session crash facts were invalid; missing fields are unknown");
        }
    }

    bool WriteReportFactsSnapshot(const std::string& json) {
        const std::wstring path = InstanceFilePath(L"HSMMod", L".crashfacts"), tmp = path + L".tmp";
        bool wrote = false;
        if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
            wrote = std::fwrite(json.data(), 1, json.size(), f) == json.size();
            wrote = std::fclose(f) == 0 && wrote;
        }
        const bool moved = wrote && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!moved) DeleteFileW(tmp.c_str());
        return moved;
    }

    void ArmReportFactsSnapshot() {
        if (!cfg_.helpImprove) {
            crashFactsLoaded_ = true;
            crashFacts_ = UnknownReportFacts();
            const std::string unknown = ReportFactsJson(crashFacts_);
            if (WriteReportFactsSnapshot(unknown)) crashFactsSnapshotJson_ = unknown;
            else { DeleteFileW(InstanceFilePath(L"HSMMod", L".crashfacts").c_str()); crashFactsSnapshotJson_.clear(); }
            return;
        }
        LoadReportFactsSnapshot();
        const std::string unknown = ReportFactsJson(UnknownReportFacts());
        if (WriteReportFactsSnapshot(unknown)) crashFactsSnapshotJson_ = unknown;
        else { DeleteFileW(InstanceFilePath(L"HSMMod", L".crashfacts").c_str()); crashFactsSnapshotJson_.clear(); }
    }

    void ClearReportFactsSnapshot() {
        crashFactsLoaded_ = true;
        crashFacts_ = UnknownReportFacts();
        crashFactsSnapshotAt_ = 0;
        const std::string unknown = ReportFactsJson(crashFacts_);
        if (WriteReportFactsSnapshot(unknown)) crashFactsSnapshotJson_ = unknown;
        else { DeleteFileW(InstanceFilePath(L"HSMMod", L".crashfacts").c_str()); crashFactsSnapshotJson_.clear(); }
    }

    void SaveReportFactsSnapshot(uint32_t now) {
        if (!cfg_.helpImprove) return;
        crashFactsSnapshotAt_ = now + kCrashFactsSnapshotMs;
        const std::string json = ReportFactsJson(ReportFactsNow());
        if (json == crashFactsSnapshotJson_) return;
        if (WriteReportFactsSnapshot(json)) crashFactsSnapshotJson_ = json;
    }

    void LoadCrashSent() {
        const std::wstring sentPath = InstanceFilePath(L"HSMMod", L".crashsent");
        if (FILE* f = _wfopen(sentPath.c_str(), L"rb")) {
            char buf[512] = {};
            if (std::fscanf(f, "%lld", &crashLastAt_) == 1 && std::fgetc(f) != EOF && std::fgets(buf, sizeof buf, f)) crashLastSig_ = buf;
            while (!crashLastSig_.empty() && (crashLastSig_.back() == '\n' || crashLastSig_.back() == '\r')) crashLastSig_.pop_back();
            std::fclose(f);
        }
    }

    void RememberCrashSent() {
        if (crashSignature_.empty()) return;
        const std::wstring path = InstanceFilePath(L"HSMMod", L".crashsent"), tmp = path + L".tmp";
        const int64_t now = int64_t(std::time(nullptr));
        bool wrote = false;
        if (FILE* f = _wfopen(tmp.c_str(), L"wb")) {
            wrote = std::fprintf(f, "%lld\n%s\n", static_cast<long long>(now), crashSignature_.c_str()) > 0;
            wrote = std::fclose(f) == 0 && wrote;
        }
        const bool moved = wrote && MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (moved) {
            crashLastAt_ = now;
            crashLastSig_ = crashSignature_;
        } else DeleteFileW(tmp.c_str());
    }

    // help_improve: the last session's log ends in a crash (crash_log.cpp): report it at the first available tick. The
    // previous session's facts are loaded before this process writes its own snapshot, so a relaunch cannot be reported
    // as the crashed session.
    void CrashReportAtStart() {
        if (!crashChecked_) {
            crashChecked_ = true;
            std::string tail;
            if (FILE* f = _wfopen(InstanceFilePath(L"HSMMod", L".prev.log").c_str(), L"rb")) {
                if (std::fseek(f, 0, SEEK_END) == 0) {
                    const long size = std::ftell(f);
                    const long from = size > long(kCrashTailBytes) ? size - long(kCrashTailBytes) : 0;
                    if (size > 0 && std::fseek(f, from, SEEK_SET) == 0) {
                        tail.resize(size_t(size - from));
                        tail.resize(std::fread(tail.data(), 1, tail.size(), f));
                    }
                }
                std::fclose(f);
            }
            crashLine_ = CrashLineOf(tail);
            if (crashLine_.empty()) { crashReportResolved_ = true; return; }
            LoadReportFactsSnapshot();
            crashSignature_ = CrashSignature(crashLine_);
            LoadCrashSent();
            if (!CrashReportDue(crashLastSig_, crashLastAt_, crashSignature_, int64_t(std::time(nullptr)))) {
                crashReportResolved_ = true;
                HSM_LOG("report: the last session crashed the same way as the one reported today; not sent again: %s", crashLine_.c_str());
                return;
            }
            if (!cfg_.helpImprove) {
                crashReportResolved_ = true;
                HSM_LOG("report: the last session crashed (%s); help_improve is off, nothing sent", crashLine_.c_str());
                if (report::Enabled())
                    ReportOutcomeToPlayer("The game crashed last session. Turn on HELP IMPROVE THE MOD on the multiplayer page "
                                          "(or the Esc menu in a match) to send crash reports automatically.", notices::Make(notices::Id::CrashHint));
                return;
            }
        }
        if (crashReportResolved_ || crashReportInFlight_ || crashLine_.empty()) return;
        const uint32_t nowMs = NowMs();
        if (!cfg_.helpImprove || !report::Enabled()) { crashReportResolved_ = true; return; }
        if (!DueAt(nowMs, crashReportRetryAt_)) return;
        if (crashReportAttempts_ >= kCrashReportMaxAttempts) { crashReportResolved_ = true; return; }
        if (report::Busy()) { crashReportRetryAt_ = nowMs + kCrashReportRetryMs; return; }
        if (!report::Submit(CrashReportText(crashLine_), crashFacts_, ReportJob::Crash)) {
            ++crashReportAttempts_;
            crashReportRetryAt_ = nowMs + kCrashReportRetryMs;
            if (crashReportAttempts_ >= kCrashReportMaxAttempts) crashReportResolved_ = true;
            HSM_LOG("report: the crash report could not be started (attempt %u/%u)", unsigned(crashReportAttempts_), kCrashReportMaxAttempts);
            return;
        }
        ++crashReportAttempts_;
        crashReportInFlight_ = true;
        HSM_LOG("report: the last session crashed; sending a crash report (help_improve is on): %s", crashLine_.c_str());
    }

    // help_improve: this player's log joins the open offer without /sendlog.
    void AutoAttach() {
        std::string id, token;
        if (!reportOffer_.Take(NowMs(), id, token)) return;
        if (!report::Attach(id, token, ReportFactsNow())) { HSM_LOG("report: could not add the log to report %s", id.c_str()); return; }
        HSM_LOG("report: help_improve is on; sending this log to report %s", id.c_str());
        ui::Notify(notices::Id::HelpImproveSending);
    }

    // A newer HSMMod release (net/update_check.h), said once as a notice a few seconds into the first fight level, when the HUD is up.
    void UpdateNoticeTick() {
        if (!FighterLevel() || NowMs() - levelLoadedAt_ < 4000) return;
        const std::string notice = update::TakeChatNotice();
        if (!notice.empty()) ui::Notify(notices::Plain(NoticeKind::Info, "UPDATE", notice, "update"));
    }

    // Another player's report: this player may add their own log with /sendlog (nothing is sent otherwise).
    void OfferLog(const ReportShareMsg& m) {
        if (!report::Enabled()) return;
        reportOffer_.Offer(m.id, m.token, NowMs());
        if (cfg_.helpImprove) {                            // opted in: no question, the log goes along
            HSM_LOG("report: %s filed report %s; help_improve is on", NameOfSlot(m.fromSlot).c_str(), m.id.c_str());
            ui::Notify(notices::ReportFiled(NameOfSlot(m.fromSlot), true));
            if (report::Busy()) autoAttachDue_ = true;
            else AutoAttach();
            return;
        }
        HSM_LOG("report: %s filed report %s; offered /sendlog", NameOfSlot(m.fromSlot).c_str(), m.id.c_str());
        ui::Notify(notices::ReportFiled(NameOfSlot(m.fromSlot), false));
    }

    ReportFacts ReportFactsNow() const {
        static constexpr const char* kPhases[] = {"idle", "countdown", "live", "sudden death", "results"};
        ReportFacts f = UnknownReportFacts();
        f.modBuild = game::ModBuild();
        char key[32]; std::snprintf(key, sizeof key, "%016llx", (unsigned long long)BuildKey()); f.gameBuild = key;
        f.protocol = kProtocolRevision;
        f.role = !net_ ? "solo" : IsHost() ? "host" : "client";
        f.transport = !net_ ? "none" : "steam";
        f.syncMode = HostPhysics() ? "host" : "owner";
        f.level = currentLevel_.empty() ? "unknown" : currentLevel_ + (progressionHub_ ? " (progression hub)" : "");
        f.matchFormat = ModeName(info_.format, info_.gear, info_.teams);
        if (f.matchFormat.empty()) f.matchFormat = "unknown";
        f.matchPhase = info_.phase < std::size(kPhases) ? kPhases[info_.phase] : "unknown";
        f.players = !net_ ? 1 : IsHost() ? int(ConnectedSlots().size()) : int(info_.fighters.size());   // a client knows the fighters
        f.os = report::OsName();
        f.ue4ss = ue4ss::ReportVersion();
        f.ue4ssMods = ue4ss::ReportMods();
        if (f.modBuild.empty()) f.modBuild = "unknown";
        if (f.gameBuild.empty()) f.gameBuild = "unknown";
        if (f.os.empty()) f.os = "unknown";
        if (f.ue4ss.empty()) f.ue4ss = "unknown";
        if (f.ue4ssMods.empty()) f.ue4ssMods = "unknown";
        return f;
    }

    // A stand-in (the mirror bench's or a session's) whose own Willie ReceiveTick must not run: it re-arms the muscles,
    // pain and damage the stand-in's neutralisation switched off.
    bool IsTickBlocked(const UObject* o) const { return o && (o == mirror_.TickBlocked() || standIns_.IsStandIn(o)); }
    bool BlockStandInTimeline(const UObject* o) {
        if (!IsTickBlocked(o)) return false;
        ++timelinesBlocked_;
        return true;
    }
    // Slow motion (R) and photo mode change world time, and photo mode pauses the game, on one machine only (audit items
    // 4, 20, 32: Willie_BP SloMo input -> Slomo Timeline -> SetGlobalTimeDilation; BPC_PhotoMode SetGamePaused and
    // SetGlobalTimeDilation). In a session match the slow motion key does nothing, and photo mode opens with its pause
    // switched off (PhotoModeKey, PhotoTick).
    bool CuttingRingOut(UFunction* fn, void* params) {
        if (!stockFlowGuard_ || !params) return false;
        const int32_t off = OtherActorOffset(fn);
        UObject* other = nullptr;
        if (off >= 0) HitOtherActor(fn, params, off, other);   // junk reads as no actor
        bool player = false;
        if (other && adapter_.IsWillie(other) && GetBool(other, "Player", player) && player) RingOut(other, "the Cutting's edge");
        return false;   // the level's own UI_Lose is suppressed with the other owner-match screens
    }
    // The game's Esc pause toggle (Willie_BP InpActEvt_Pause_), blocked while the mod's pause panel is the pause menu. Only once
    // the panel is built on the HUD that is on screen: until then the game's own menu stays the way out. ModPauseTick reads the
    // press from the flag.
    bool BlockPauseInput() {
        if (!modPauseMatch_ || !ui::PausePanelReady()) return false;
        escPauseEvent_ = true;
        return true;
    }
    void PhotoReset() {
        photoOn_.store(false); photoFree_.store(false); photoKey_.store(uint8_t(freecam::PhotoKey::NoMatch));
        photoAsk_.store(0); photoCloseAsk_.store(false);
        photoClosedAt_ = photoKeyAt_ = photoCloseAt_ = 0; photoCloseTries_ = 0; photoFreeWas_ = false;
        photoBody_ = nullptr; photoBodyIndex_ = -1;
        game::fetchlink::SetPhotoMode(false);
    }
    bool BlockTimeInput(const char* what) {
        if (!stockFlowGuard_) return false;
        if (++timeInputBlocked_ % 20 == 1) HSM_LOG("session: blocked %s during a session match (%u so far)", what, timeInputBlocked_);
        return true;
    }
    // The photo mode key in a session match (#2624; match/hsm_freecam.h PhotoKeyAnswer, which PhotoTick asks every tick). On
    // my own living fighter in a running match, with the host's Free cam row on, the game's own key event goes through:
    // photo mode opens with its pause switched off (PhotoTick keeps the switches). While photo mode is open the key is its
    // screen's, and the fighter's event is kept back (it would toggle it a second time; PhotoTick closes it if the
    // screen did not). Anywhere else in a session match the key stays blocked, and PhotoTick says why.
    bool PhotoModeKey(UObject* obj) {
        if (!stockFlowGuard_) return false;
        if (!obj || obj != myWillie_.load()) return BlockTimeInput("photo mode");
        const freecam::PhotoKey key = freecam::PhotoKey(photoKey_.load());
        if (key == freecam::PhotoKey::Open) return false;
        if (key == freecam::PhotoKey::Close) { photoCloseAsk_.store(true); return true; }
        photoAsk_.store(uint8_t(uint8_t(key) + 1));
        return BlockTimeInput("photo mode");
    }

    // A player's name as this screen shows it: HIDE PLAYER NAMES makes every other player "Player N" (session/hsm_player_names.h).
    std::string NameOfSlot(uint8_t slot) const {
        return DisplayName(cfg_.hideNames, Roster::EntityForSlot(slot) == MyEntity(), slot, RealNameOfSlot(slot));
    }
    // The name the player goes by, whatever the switch says: the key of this player's own mute and volume (listen_).
    std::string RealNameOfSlot(uint8_t slot) const {
        uint8_t e = Roster::EntityForSlot(slot);
        for (const FighterEntry& f : info_.fighters) if (f.entity == e && !f.name.empty()) return f.name;
        if (const RosterMember* m = roster_.BySlot(slot); m && !m->name.empty()) return m->name;
        return "Player " + std::to_string(slot + 1);
    }

private:
    bool IsHost() const { return lobby_.IsHost(); }
    // role=server: no fighter of its own. Slot 0 / entity 1 is never used; every host path that looks at the host fighter
    // either iterates roster_ (which does not hold it) or checks localFighter_.
    bool IsServer() const { return cfg_.role == Role::Server; }
    uint8_t HostEntity() const { return localFighter_ ? uint8_t(1) : uint8_t(0); }
    // Client: the host's Welcome said it plays no fighter (kWelcomeNoHostFighter), so its entity is never one to spectate,
    // list or wait for, whatever a roster says.
    bool NoSuchFighter(uint8_t e) const { return !hostHasFighter_ && e == Roster::EntityForSlot(kHostSlot); }
    int SnapshotHz() const { return std::max(cfg_.snapshotHz, 60); }   // older ini files say 30
    bool InFightLevel() const { return !currentLevel_.empty() && !IsMenuLevel(currentLevel_); }
    // Matches run in fight levels, not in the Tavern hub where players walk around between fights.
    // Not the procedural dungeon either (Game Mode 6, build 26568321): single-player content, hsm_solo_level.h.
    bool MatchLevel() const { return InFightLevel() && currentLevel_.find("Hub") == std::string::npos && !SoloHere(); }
    // A level with fighters in it. Not the Progression hub: outside Free Mode the Tavern is the game's menu-like hub
    // (character creation, the next fight's pick), with no pawn and a mouse cursor. Test 2026-10-25: the mod spawned a
    // fighter there after 15 s, took the cursor away (game-only input) and set the travel's game mode back over the
    // hub's own, so both players sat in the character screen unable to click while their spawned fighters died.
    bool FighterLevel() const { return InFightLevel() && !progressionHub_ && !SoloHere(); }
    bool InAbyss() const { return FighterLevel() && currentLevel_.find("Abyss") != std::string::npos; }

    // Sync audit 36, 37, every machine in a session on the Abyss: the level's own enemy spawner held shut (the host spawns
    // every zombie) and floor under every fighter that is not this machine's own (session/hsm_abyss.h).
    void AbyssTick() {
        if (!InAbyss()) return;
        std::vector<UObject*> others = StandInActors();
        if (IsHost()) for (auto& [e, ref] : bots_) if (adapter_.StillValid(ref.obj, ref.index)) others.push_back(ref.obj);
        abyss_.Tick(adapter_, game::SteadyNowMs(), adapter_.PlayerWillie(0), others);
    }
    // On a match level no blow between session fighters counts before the match is live or after it ended (from
    // CSLewin's PR #1): a fighter hit while the others were still loading or in the countdown died before it began.
    bool CombatEnabled() const {
        if (!MatchLevel()) return true;
        return IsHost() ? BlowsCount(match_.config().format, match_.phase(), match_.winner(), oneFight_)
                        : BlowsCount(Format(info_.format), MatchPhase(info_.phase), info_.winner, oneFight_);
    }
    std::string MyName() const { return OwnName(cfg_.nickname, steam::PersonaName(steam::MySteamId())); }   // the nickname, else the Steam name
    static std::string ReadWholeFile(const std::wstring& path, bool& found) {
        std::string text;
        found = false;
        if (FILE* f = _wfopen(path.c_str(), L"rb")) {
            found = true;
            text.resize(8 * 1024 * 1024);   // HSE keeps presets in its settings: cutting the file short would lose the keys after them
            text.resize(std::fread(text.data(), 1, text.size(), f));
            std::fclose(f);
        }
        return text;
    }

    static std::string ReadHseIni() {
        wchar_t appData[MAX_PATH] = {};
        bool found = false;
        if (!GetEnvironmentVariableW(L"APPDATA", appData, MAX_PATH)) return {};
        return ReadWholeFile(std::wstring(appData) + L"\\Half Sword Enhancer\\config.ini", found);
    }
    static std::string ReadWolverineIni() {
        bool found = false;
        std::string text = ReadWholeFile(ModFilePath(L"ue4ss\\Mods\\HalfWolverine\\config.ini"), found);
        return found ? text : ReadWholeFile(ModFilePath(L"Mods\\HalfWolverine\\config.ini"), found);
    }

    // The class picked in the menu; the plain fighter when nothing is picked.
    bool UnrestrictedHere() const { return lobby_.InLobby() ? lobby_.InUnrestrictedLobby() : ChoiceFromKeys(cfg_.modRule, cfg_.modClasses).classes == ClassesMode::Unrestricted; }
    // The class budget: the lobby's Class power (#2125, hsm_cpow), the usual +15 outside one.
    double PowerLimitHere() const { return lobby_.InLobby() ? ClassPowerPoints(lobby_.ClassPower()) : kRuleMaxPoints; }
    ClassSheet MyClass() const { return ClassesOff() ? ClassSheet{} : ResolveClass(cfg_.className, cfg_.classCustom).value_or(ClassSheet{}); }
    // What this machine reports under mod_rule=classes.
    std::string MyRuleSheet() const {
        const std::string mods = ue4ss::ReportMods();
        const bool hse = mods.find("HSEnhancer") != std::string::npos || enhancer::Detected();
        const bool wolverine = mods.find("HalfWolverine") != std::string::npos;
        (void)hse; (void)wolverine;
        return EncodeClass(MyClass());
    }

    // mod_rule=classes: a fighter with claws can't hold a weapon. Checked on this machine four times a second, so a weapon
    // leaves the hand as soon as it is picked up. A modified client could skip this.
    uint32_t nextClawCheck_ = 0, nextClawRead_ = 0;
    std::string loggedClass_;
    bool clawsOn_ = false;

    // Half Wolverine's claws on other players' fighters (gameplay/claw_mirror.h), in any lobby: the hits reach them anyway.
    game::ClawMirror clawMirror_;
    bool clawMirrorActive_ = false, clawsAreBone_ = true;
    uint32_t nextClawConfig_ = 0;
    void ClawMirrorTick() {
        const bool on = cfg_.clawMirror && net_ && lobby_.InLobby() && InFightLevel();
        if (!on) { if (clawMirrorActive_) { clawMirror_.Clear(adapter_); clawMirrorActive_ = false; } return; }
        clawMirrorActive_ = true;
        const uint32_t now = NowMs();
        if (DueAt(now, nextClawConfig_)) {
            nextClawConfig_ = now + 10000;
            const std::string w = ReadWolverineIni();
            const auto material = RuleIniValue(w, "Body", "Claws");
            clawsAreBone_ = !(material == "Adamantium" || (RuleIniValue(w, "Body", "Skeleton") == "Adamantium" && material != "Bone"));
        }
        clawMirror_.Tick(adapter_, lobby_, adapter_.PlayerWillie(0), clawsAreBone_, [this](steam::SteamId id) -> UObject* {
            if (IsHost()) {
                for (const RosterMember& r : roster_.members()) if (r.key == id) return AnyActor(Roster::EntityForSlot(r.slot));
                return nullptr;
            }
            // A client has no roster: the host is the lobby's owner and the others come from the host's peer map.
            const uint8_t slot = id == hostSteam_ ? kHostSlot : meshPeers_.SlotOfSteam(id);
            return slot == 0xFF ? nullptr : AnyActor(Roster::EntityForSlot(slot));
        });
    }

    void ClawWeaponTick() {
        const uint32_t now = NowMs();
        if (!lobby_.InClassesLobby() || !DueAt(now, nextClawCheck_)) return;
        nextClawCheck_ = now + 250;
        if (DueAt(now, nextClawRead_)) {
            nextClawRead_ = now + 10000;
            const std::string hseIni = enhancer::Detected() ? ReadHseIni() : std::string(), wolvIni = ReadWolverineIni();
            char line[64];
            std::snprintf(line, sizeof line, "power %.0f, %s", ClassPoints(hseIni, wolvIni) * 100, ClawsForbidWeapons(wolvIni) ? "claws" : "no claws");
            if (loggedClass_ != line) { loggedClass_ = line; HSM_LOG("rules: my class: %s", line); }
            clawsOn_ = ue4ss::ReportMods().find("HalfWolverine") != std::string::npos && ClawsForbidWeapons(ReadWolverineIni());
        }
        if (!ClawsDropWeapons(clawsOn_, clawMirrorActive_, clawMirror_.BladesOut())) return;
        if (adapter_.DropHeldWeapons(adapter_.PlayerWillie(0)) > 0) {
            HSM_LOG("rules: claws: dropped a held weapon");
            ui::Notify(notices::Id::SheatheClaws);
        }
    }

    // mod_rule=classes, host: each player's mods and settings, by this machine's copy of the rules. A player who fails is
    // warned and removed after a minute unless fixed. They can rejoin once they fit.
    static constexpr uint32_t kClassGraceMs = 15000, kClassRemoveMs = 60000;
    struct ClassWatch { uint32_t firstSeen = 0, failedAt = 0; };
    std::map<steam::SteamId, ClassWatch> classWatch_;
    uint32_t nextClassCheck_ = 0;

    // Every player checks their own settings, the host included: the host's check below only looks at other players, so an
    // edit in HSE's menu on the host's machine went unseen. HSE saves those edits straight away, so reading the file sees them.
    uint32_t nextSelfCheck_ = 0, selfFailedAt_ = 0;
    bool warnedUnrestricted_ = false, warnedHse_ = false;
    int powerLogged_ = -1;                           // the class power limit SelfRuleTick last logged
    std::set<steam::SteamId> warnedPast_;        // named once each, or it would repeat every few seconds
    void SelfRuleTick() {
        const uint32_t now = NowMs();
        // The host can allow HS Enhancer in its own lobby, and everyone in it should know.
        if (!lobby_.InClassesLobby() || lobby_.BlockHse()) warnedHse_ = false;
        else if (!warnedHse_) { warnedHse_ = true; ui::Notify(notices::Id::HostAllowsHse); }
        if (!lobby_.InUnrestrictedLobby()) warnedUnrestricted_ = false;
        else if (!warnedUnrestricted_) {   // a guest never saw the checkbox's warning
            warnedUnrestricted_ = true;
            ui::Notify(notices::Id::UnrestrictedWarn);
        }
        if (!lobby_.InClassesLobby()) {
            // A host-physics guest skips local class stats, but still needs the same notice.
            if (!toldClassesOff_ && lobby_.InLobby() && FighterLevel() && ResolveClass(cfg_.className, cfg_.classCustom) && !ChaosSheetOf(MyEntity())) {
                toldClassesOff_ = true;
                ui::Notify(notices::Id::ClassesOffHere);
                HSM_LOG("classes: this lobby's Classes row is off; my class %s is not used here", cfg_.className.c_str());
            }
            selfFailedAt_ = 0; powerLogged_ = -1; return;
        }
        if (const int power = lobby_.InUnrestrictedLobby() ? 0 : ClassPowerShown(PowerLimitHere()); power != powerLogged_) {
            powerLogged_ = power;
            if (power) HSM_LOG("classes: this lobby's class power limit is +%d (my class: %+d)", power, ClassPowerShown(ClassPoints(MyClass())));
        }
        if (!DueAt(now, nextSelfCheck_)) return;
        nextSelfCheck_ = now + 5000;
        {
            double run = 0, strength = 0;
            adapter_.ReadLiveStats(adapter_.PlayerWillie(0), run, strength);
            const std::string live = EncodeClass(LiveSheet(MyClass(), enhancer::Detected() ? ReadHseIni() : std::string(), run, strength));
            if (steam::MemberData(lobby_.id(), steam::MySteamId(), kMemberLiveKey) != live) steam::SetMemberData(lobby_.id(), kMemberLiveKey, live);
        }
        lobby_.RepublishMyCard();   // the host and everyone else see an edit within seconds, not at the next minute
        const std::string why = OnlineBlockReason(lobby_.ClassesModeHere(), lobby_.BlockHse(), PowerLimitHere());
        if (why.empty()) {
            if (selfFailedAt_) { HSM_LOG("rules: my class fits the rules again"); ui::Notify(notices::Id::ClassSelfOk); }
            selfFailedAt_ = 0;
            return;
        }
        if (!selfFailedAt_) {
            selfFailedAt_ = now | 1;
            ui::Notify(notices::ClassSelfBreaks(why));
        } else if (uint32_t(now - selfFailedAt_) >= kClassRemoveMs) {
            HSM_LOG("rules: leaving the lobby: %s", why.c_str());
            ui::Notify(notices::ClassSelfLeft(why));
            selfFailedAt_ = 0;
            lobby_.Leave();
        }
    }

    // Players check the host too, by their own copy of the rules: nothing else watches the machine running the lobby. A host
    // that fails is named, and the player leaves after a minute unless it's fixed.
    uint32_t nextHostCheck_ = 0, hostSeenAt_ = 0, hostFailedAt_ = 0;
    void HostRuleTick() {
        const uint32_t now = NowMs();
        if (!lobby_.InClassesLobby() || lobby_.IsHost()) { hostSeenAt_ = hostFailedAt_ = 0; return; }
        if (!hostSeenAt_) hostSeenAt_ = now | 1;
        if (uint32_t(now - hostSeenAt_) < kClassGraceMs || !DueAt(now, nextHostCheck_)) return;
        nextHostCheck_ = now + 5000;
        for (const game::LobbyMember& m : lobby_.members()) {
            if (m.id != lobby_.owner()) continue;
            std::vector<std::string> problems = CheckClassValue(MemberSheet(m.id), DecodeCard(m.name, m.card).mods, lobby_.InUnrestrictedLobby(), lobby_.BlockHse(), PowerLimitHere());
            if (problems.empty()) {
                if (hostFailedAt_) ui::Notify(notices::Id::ClassHostOk);
                hostFailedAt_ = 0;
            } else if (!hostFailedAt_) {
                hostFailedAt_ = now | 1;
                HSM_LOG("rules: the host breaks the class rules: %s", problems[0].c_str());
                ui::Notify(notices::ClassHostBreaks(problems[0]));
            } else if (uint32_t(now - hostFailedAt_) >= kClassRemoveMs) {
                HSM_LOG("rules: leaving the lobby: the host breaks the class rules: %s", problems[0].c_str());
                ui::Notify(notices::ClassHostLeft(problems[0]));
                hostFailedAt_ = 0;
                lobby_.Leave();
            }
            break;
        }
    }

    void ClassRuleTick() {
        const uint32_t now = NowMs();
        if (!lobby_.IsHost() || !ModRulesOn() || !DueAt(now, nextClassCheck_)) return;
        const bool classes = lobby_.InClassesLobby();
        nextClassCheck_ = now + 5000;
        for (const game::LobbyMember& m : lobby_.members()) {
            if (m.id == steam::MySteamId()) continue;
            ClassWatch& w = classWatch_[m.id];
            if (!w.firstSeen) w.firstSeen = now;
            if (uint32_t(now - w.firstSeen) < kClassGraceMs) continue;   // member data can arrive a moment after the player
            const BuildCard card = DecodeCard(m.name, m.card);
            std::vector<std::string> problems;   // the mods themselves are StepPlayerMods' to judge
            if (classes) {
                for (std::string& p : CheckClassValue(MemberSheet(m.id), card.mods, lobby_.InUnrestrictedLobby(), lobby_.BlockHse(), PowerLimitHere())) problems.push_back(std::move(p));
                if (m.card.empty()) problems.push_back("no class card");
            }
            std::optional<uint32_t> peer;
            for (const RosterMember& r : roster_.members()) if (r.key == m.id) peer = PeerOfSlot(r.slot);
            if (problems.empty()) {
                if (w.failedAt) { HSM_LOG("rules: %s fits the class rules again", m.name.c_str()); if (peer) Reply(*peer, "Your class fits the lobby's rules again."); }
                w.failedAt = 0;
                continue;
            }
            if (!w.failedAt) {
                w.failedAt = now | 1;
                HSM_LOG("rules: %s breaks the class rules: %s", m.name.c_str(), problems[0].c_str());
                ui::Notify(notices::ClassPlayerBreaks(m.name, problems[0]));
                if (peer) Reply(*peer, "Your class breaks this lobby's rules: " + problems[0] + ". Fix it within a minute.");
            } else if (peer && uint32_t(now - w.failedAt) >= kClassRemoveMs) {
                HSM_LOG("rules: removed %s: %s", m.name.c_str(), problems[0].c_str());
                ui::Notify(notices::ClassPlayerRemoved(m.name, problems[0]));
                DropMember(*peer, RejectReason::ModsNotAllowed, "Your class breaks this lobby's rules: " + problems[0]);
                classWatch_.erase(m.id);
            }
        }
    }

    // Why this machine may not go online; empty: it may. Only what this DLL can name: a ban, HS Enhancer where the host
    // blocks it (its own signature, or the UE4SS mod) and this game hasn't locked it, and the class rules for
    // mod_rule=classes. Joining a lobby that blocks it asks blockHse only when no restart can lock it (Lobby::Join). The launcher is optional,
    // and nothing outside the game folder is looked at: the host's mod rule judges the mods this machine reports.
    mutable std::string lastBlockLog_;
    void LogBlockOnce(const std::string& line) const { if (line != lastBlockLog_) { lastBlockLog_ = line; HSM_LOG("%s", line.c_str()); } }
    std::string OnlineBlockReason(ClassesMode mode, bool blockHse, double powerLimit = kRuleMaxPoints) const {
        if (bans::Banned(steam::MySteamId())) { LogBlockOnce("rules: this account is banned from HalfSwordMP"); return "This Steam account is banned from HalfSwordMP online play. You can still play alone."; }
        const bool classes = ClassesOn(mode);
        const RuleMods listed = ReadRuleMods(ue4ss::ReportMods());
        const bool hse = (enhancer::Detected() || listed.hse) && !game::modrules::HseLocked(), wolverine = listed.wolverine;
        // Blocked here and on: its keys are held from the join (modrules::HoldTick), unless they can't be this game.
        if (hse && blockHse && !game::modrules::HseHoldable()) { LogBlockOnce("rules: online blocked: HS Enhancer is on and not locked"); return "This lobby blocks HS Enhancer, and HSMMod couldn't lock it for this game (see HSMMod.log)."; }
        if (!classes) return {};                     // the class rules are for lobbies that use classes
        if (hse && !blockHse) return {};             // allowed here, so classes are off for this player: there's nothing to check
        const ClassSheet mine = MyClass();
        std::vector<std::string> broken = ClassProblems(mine, mode == ClassesMode::Unrestricted, powerLimit);
        if (ClassNeedsWolverine(mine) && !wolverine) broken.push_back("it needs Half Wolverine");
        if (wolverine && !WolverineFileMatches(ReadWolverineIni(), mine)) broken.push_back(ClassNeedsWolverine(mine) ? "pick this class again to set its Half Wolverine parts" : "this class doesn't use Half Wolverine, so turn it off and restart, or give the class some of its options");
        if (!broken.empty()) {
            LogBlockOnce("rules: online blocked: " + broken[0] + " (" + std::to_string(broken.size()) + " problem(s))");
            return "Your class breaks the rules: " + broken[0] + ".";
        }
        return {};
    }

    // Each minute: the card again, so a mod enabled after the first look shows, and a word about any player who sends none.
    void CardCheckTick() {
        const uint32_t now = NowMs();
        if (!DueAt(now, nextCardCheck_)) return;
        nextCardCheck_ = now + 60000;
        lobby_.RepublishMyCard();
        for (const game::LobbyMember& m : lobby_.members())
            if (m.card.empty() && m.id != steam::MySteamId() && cardlessWarned_.insert(m.id).second)
                ui::Notify(notices::NoClassCard(m.name));
    }
    uint32_t nextCardCheck_ = 0;
    std::set<steam::SteamId> cardlessWarned_;

    // What this machine's card says: the build a launcher named, and the mods read here rather than taken from a launcher,
    // so a custom build lists them whatever it is called. HSE started outside UE4SS shows by its own signature, and a
    // locked one as locked.
    std::string MyBuildCard() const {
        std::string mods = CardModsFrom(ue4ss::ReportMods());
        if (game::modrules::HseLocked()) mods = CardModsHseLocked(mods, enhancer::Detected());
        else if (mods.find("HSEnhancer") == std::string::npos && enhancer::Detected()) mods += mods.empty() ? "HSEnhancer" : ", HSEnhancer";
        // A class is only in force in a Classes lobby. Elsewhere the card lists the mods and names no class.
        return EncodeCard(!lobby_.InClassesLobby() ? cfg_.buildName : ClassesOff() ? std::string(kHseClassName) : ClassLabel(ClassName()), mods);
    }

    // ------------------------------------------------------------------ agent bridge (sensors/actuators)
    static constexpr const char* kAxisNames[kAxisCount] = {"MoveForward", "MoveRight", "TurnMouse", "LookMouse", "TurnGamepad",
                                                         "LookGamepad", "RightArm", "LeftArm", "RightGuard", "LeftGuard"};
    static constexpr const char* kActionNames[kActionCount] = {"GrabLeft", "GrabRight", "GuardLeft", "GuardRight", "Thrust", "ThrustGamepad",
                                                             "Jump", "CrouchKey", "CrouchHold", "Run", "SwapHands", "ToggleCameraLock",
                                                             "KeyForward", "KeyBack", "KeyLeft", "KeyRight", "Talk", "RightMouse", "ChainAttack", "Undress"};
    struct Held { float value = 0; uint32_t until = 0; };

    static std::string Vec3(const FVector& v) { char b[96]; std::snprintf(b, sizeof b, "[%.0f,%.0f,%.0f]", v.x, v.y, v.z); return b; }

    std::string FighterJson(uint8_t entity, UObject* w) {
        if (!w) return "{\"entity\":" + std::to_string(entity) + ",\"actor\":false}";
        double* hp = Field<double>(w, "Health");
        return "{\"entity\":" + std::to_string(entity) + ",\"pos\":" + Vec3(adapter_.ActorLocation(w)) + ",\"dead\":" +
               (adapter_.IsDead(w) ? "true" : "false") + ",\"health\":" + std::to_string(hp ? int(*hp) : -1) + "}";
    }

    std::string StateJson() {
        std::string j = "{\"ok\":true,\"role\":" + JsonString(net_ ? (IsHost() ? "host" : "client") : "solo") + ",\"level\":" + JsonString(currentLevel_) +
                        ",\"fight\":" + (InFightLevel() ? "true" : "false") + ",\"match_level\":" + (MatchLevel() ? "true" : "false") +
                        ",\"paused\":" + (adapter_.GamePaused() ? "true" : "false") + ",\"mode_ticking\":" + (NowMs() - lastModeTick_ < 1000 ? "true" : "false");
        j += ",\"match\":{\"phase\":" + std::to_string(info_.phase) + ",\"format\":" + std::to_string(info_.format) + ",\"status\":" +
             JsonString(StatusLine(info_, IsHost() ? HostEntity() : world_.myEntity(), oneFight_)) + "}";
        j += ",\"local\":" + FighterJson(IsHost() ? HostEntity() : world_.myEntity(), InFightLevel() ? adapter_.PlayerWillie(0) : nullptr);
        j += ",\"fighters\":[";
        bool first = true;
        auto add = [&](uint8_t e, UObject* w) { j += (first ? "" : ",") + FighterJson(e, w); first = false; };
        if (IsHost()) {
            for (const RosterMember& m : roster_.members()) add(m.entity, EntityActor(m.entity));
            for (auto& [e, ref] : bots_) add(e, EntityActor(e));
        } else {
            for (auto& [e, ref] : puppets_) add(e, adapter_.StillValid(ref.obj, ref.index) ? ref.obj : nullptr);
        }
        j += "],\"peers\":" + std::to_string(peers_.size()) + ",\"welcomed\":" + (welcomed_ ? "true" : "false") +
             ",\"roster\":" + std::to_string(roster_.size()) + ",\"willies_in_level\":" + std::to_string(InFightLevel() ? adapter_.AllWillies().size() : 0) + "}";
        return j;
    }

    std::string HandleAgent(const AgentCommand& c) {
        auto ok = [](const std::string& extra = "") { return "{\"ok\":true" + extra + "}"; };
        auto err = [](const std::string& why) { return "{\"ok\":false,\"error\":" + JsonString(why) + "}"; };
        if (c.verb == "ping") return ok();
        if (c.verb == "state") return StateJson();
        if (c.verb == "open" && c.args.size() == 1) {
            if (!IsHost() && net_) return err("clients follow the host");
            adapter_.PrepareFreeModeFight();
            HostTravel(c.args[0]);
            return ok();
        }
        if (c.verb == "axis" && c.args.size() == 3) {
            for (size_t i = 0; i < kAxisCount; ++i) if (c.args[0] == kAxisNames[i]) {
                float v = ParseArgFloat(c.args[1], -kAxisLimit, kAxisLimit), ms = ParseArgFloat(c.args[2], 0, 60000);
                if (std::isnan(v) || std::isnan(ms)) return err("bad value or duration");
                held_[i] = {v, NowMs() + uint32_t(ms)};
                return ok();
            }
            return err("unknown axis");
        }
        if (c.verb == "action" && c.args.size() == 2) {
            UObject* me = InFightLevel() ? adapter_.PlayerWillie(0) : nullptr;
            if (!me || !adapter_.BindInputs(me)) return err("no local fighter");
            for (size_t i = 0; i < kActionCount; ++i) if (c.args[0] == kActionNames[i]) {
                bool tap = c.args[1] == "tap";
                if (c.args[1] == "down" || tap) adapter_.FireAction(me, Action(i), true);
                if (c.args[1] == "up" || tap) adapter_.FireAction(me, Action(i), false);
                return ok();
            }
            return err("unknown action");
        }
        if (c.verb == "quit") { quitRequested_ = true; quitWhy_ = "agent request"; return ok(); }
        if (c.verb == "widgets") return WidgetsJson();
        if (c.verb == "pause" && c.args.size() == 1) { adapter_.SetGamePaused(c.args[0] == "on"); return ok(); }
        if (c.verb == "prof") return ue::prof::Command(c.args);
        if (c.verb == "vmhook") return agent::VmHookCommand(c.args, [this] { return InFightLevel() ? adapter_.PlayerWillie(0) : nullptr; });
        if (c.verb == "mirror") return mirror_.Command(c.args, adapter_, net_ != nullptr, InFightLevel());
        if (c.verb == "twin") return twin_.Command(c.args, adapter_, net_ != nullptr, InFightLevel());   // rev 42 (gameplay/twin.h)
        if (c.verb == "rec" && !c.args.empty() && c.args[0] == "mark") {   // rec mark <text>: a Marker event in the recording
            std::string text;
            for (size_t i = 1; i < c.args.size(); ++i) text += (text.empty() ? "" : " ") + c.args[i];
            recorder_.Marker(text);
            return recorder_.Recording() ? ok() : err("not recording (record=1 in [mod], in a fight level)");
        }
        if (c.verb == "shot") { adapter_.ConsoleCommand("HighResShot 1"); return ok(",\"note\":\"saved under Saved/Screenshots\""); }
        if (c.verb == "exec" && !c.args.empty()) {
            std::string cmd;
            for (const std::string& a : c.args) cmd += (cmd.empty() ? "" : " ") + a;
            adapter_.ConsoleCommand(cmd);
            return ok();
        }
        return err("unknown command (ping, state, open <level>, axis <name> <value> <ms>, action <name> down|up|tap, shot, exec <console command>, vmhook stats|hits|log|block|off, mirror on <delayMs> <jitterMs> <lossPct> [offsetUu] [keeptick]|stats|off, quit)");
    }

    // Held axes are re-applied every frame like a real device, through Willie's own input events.
    void ApplyHeldInput() {
        UObject* me = InFightLevel() ? adapter_.PlayerWillie(0) : nullptr;
        if (!me || !adapter_.BindInputs(me)) return;
        uint32_t now = NowMs();
        for (size_t i = 0; i < kAxisCount; ++i)
            if (held_[i].until) {
                bool live = int32_t(held_[i].until - now) > 0;
                adapter_.ApplyAxis(me, Axis(i), live ? held_[i].value : 0.f);
                if (!live) held_[i] = Held{};
            }
    }

    // In a session (or an automated -hsmauto/-hsmtest run) the mod does not wait forever for the stock level flow to
    // produce a player: a fight level that still has no local pawn after the grace period gets one from the mod (own
    // loadout, possessed by player 0). Clients take the spot the host announced; host/solo use the level's spawn
    // points. Plain single-player play is never touched (no pawn is normal there: death screens, transitions).
    // An owner-sync client waits for its level gate instead (the gate's exit spawns the announced fighter) and is
    // only the short fallback after it (LocalFighterGrace).
    void EnsureLocalFighter() {
        const bool layout = game::cryptslayout::Active();   // a shared Crypts map: nothing of the game's spawns a player there
        const uint8_t me = IsHost() ? HostEntity() : world_.myEntity();
        if ((IsHost() && ProgressionOneLifeEliminated(me)) ||
            (!IsHost() && ProgressionOneLifeEnabled() && (progressionEliminated_ || HostCountsMeDown()))) {
            noPawnSince_ = 0;                                // an eliminated player remains a spectator through this round travel
            return;
        }
        if (!localFighter_ || !(net_ || automated_ || layout) || !FighterLevel() || adapter_.PlayerWillie(0)) { noPawnSince_ = 0; return; }
        double graceMs = 0;
        if (!LocalFighterGrace(net_ && !IsHost(), levelGate_.Open(), layout, LayoutHolds(LayoutProbe(), double(NowMs() - levelLoadedAt_)), graceMs)) {
            noPawnSince_ = 0; return;
        }
        uint32_t now = NowMs();
        if (!noPawnSince_) { noPawnSince_ = now; return; }
        if (double(now - noPawnSince_) < graceMs) return;
        noPawnSince_ = now;                                   // retry spacing if the spawn fails
        game::Adapter::SpawnOptions o; o.teamInt = 1;
        std::vector<uint8_t> own;
        bool client = net_ && !IsHost();
        if (client) {
            const Spawn* sp = world_.Find(world_.myEntity());
            if (!sp) return;                                  // wait for the host's announcement
            o.at = {sp->x, sp->y, sp->z}; o.yawDeg = sp->yaw;
            const auto* assigned = sp->blobId ? clientBlobs_.AtLeast(sp->blobId) : nullptr;
            o.blob = ClientSpawnLoadout(Gear(info_.gear), lastUpload_, assigned);
        } else {
            std::vector<FVector> pts = adapter_.SpawnCandidates();
            o.at = Grounded(pts.empty() ? FVector{} : pts.front(), SpawnIgnore());
            if (adapter_.ExportPassport(own)) o.blob = &own;
        }
        HSM_LOG("session: no player pawn in %s after %.0f ms; spawning the local fighter", currentLevel_.c_str(), graceMs);
        RespawnLocalNow(o);
    }

    // -hsmauto=<level>: a host/solo instance loads that Free Mode level by itself; -hsmquit=<s>: quit after s seconds.
    // -hsmmirror=<delayMs>,<jitterMs>,<lossPct>[,<offsetUu>]: offline, "mirror on" with those numbers once per fight
    // level, 3 s after the local fighter is there (a failed attempt is retried every 10 s).
    void AutoRun() {
        uint32_t now = NowMs();
        if (!startedAt_) {
            startedAt_ = now;
            std::string cl = CommandLineUtf8();
            autoLevel_ = CmdArg(cl, "hsmauto").value_or("");
            automated_ = !autoLevel_.empty() || CmdArg(cl, "hsmtest").has_value();
            quitAfterMs_ = uint32_t(CmdArgInt(cl, "hsmquit", 0, 10, 86400)) * 1000u;
            if (std::string t = CmdArg(cl, "hsmtwin").value_or(""); !t.empty()) {   // rev 42: as -hsmmirror, for the twin bench
                twinArgs_ = {"on"};
                for (size_t at = 0; at <= t.size();) {
                    size_t comma = std::min(t.find(',', at), t.size());
                    twinArgs_.push_back(t.substr(at, comma - at));
                    at = comma + 1;
                }
                HSM_LOG("session: -hsmtwin: the twin comes on in every offline fight level (%s)", t.c_str());
            }
            std::string m = CmdArg(cl, "hsmmirror").value_or("");
            if (!m.empty()) {
                mirrorArgs_ = {"on"};
                for (size_t at = 0; at <= m.size();) {
                    size_t comma = std::min(m.find(',', at), m.size());
                    mirrorArgs_.push_back(m.substr(at, comma - at));
                    at = comma + 1;
                }
                HSM_LOG("session: -hsmmirror: the mirror comes on in every offline fight level (%s)", m.c_str());
            }
        }
        if (quitRequested_ || (quitAfterMs_ && now - startedAt_ >= quitAfterMs_)) {
            HSM_LOG("session: quitting (%s)", quitRequested_ ? quitWhy_ : "-hsmquit timer");
            quitRequested_ = false; quitAfterMs_ = 0;
            adapter_.QuitGame();
            return;
        }
        bool mayTravel = !net_ || IsHost();
        if (!autoLevel_.empty() && mayTravel && lastGameMode_ && !InFightLevel() && now - startedAt_ > 8000 && now >= nextAuto_) {
            nextAuto_ = now + 15000;
            HSM_LOG("session: -hsmauto opening %s", autoLevel_.c_str());
            adapter_.PrepareFreeModeFight();
            HostTravel(autoLevel_);
        }
        if (!twinArgs_.empty() && !twinDone_ && !net_ && InFightLevel() && !twin_.Active() && adapter_.PlayerWillie(0)) {
            if (!twinSince_) twinSince_ = now;
            if (now - twinSince_ >= 3000 && now >= nextTwin_) {
                nextTwin_ = now + 10000;
                std::string r = twin_.Command(twinArgs_, adapter_, false, true);
                twinDone_ = twin_.Active();
                HSM_LOG("session: -hsmtwin: %s", r.c_str());
            }
        } else if (!twin_.Active()) {
            twinSince_ = 0;
        }
        if (mirrorArgs_.empty() || mirrorDone_ || net_ || !InFightLevel() || mirror_.Active() || !adapter_.PlayerWillie(0)) {
            mirrorSince_ = 0;
            return;
        }
        if (!mirrorSince_) mirrorSince_ = now;
        if (now - mirrorSince_ < 3000 || now < nextMirror_) return;
        nextMirror_ = now + 10000;
        std::string r = mirror_.Command(mirrorArgs_, adapter_, false, true);
        mirrorDone_ = mirror_.Active();
        HSM_LOG("session: -hsmmirror: %s", r.c_str());
    }

    // ------------------------------------------------------------------ lobby / transport lifecycle
    void OnLobbyEntered() {
        ui::ChatClearLines();   // the last lobby's chat is not this one's
        lobbyGate_.Clear();
        auto st = std::make_unique<SteamTransport>(lobby_.IsHost() ? ValidateForHost : ValidateForClient,
                                                   [this](uint64_t id) { return lobby_.Verified(id); });
        steamNet_ = st.get();
        steamNet_->SetCoalesce(cfg_.coalesceSends, cfg_.batchSends);
        net_ = std::move(st);
        ++sessionGen_;
        if (lobby_.IsHost()) {
            for (const game::LobbyMember& m : lobby_.members()) if (m.id != steam::MySteamId()) steamNet_->AllowPeer(m.id);
            hostPending_ = true;
        } else { hostSteam_ = lobby_.owner(); steamNet_->AllowPeer(hostSteam_); }
    }

    void ResetNetwork(const char* why) {
        // Crypts: a run of a session that is over goes back to the menu (a client that left or was refused goes there anyway).
        const bool cryptsLeft = gatherSelf_ != GatherSelf::None && IsSoloLevel(currentLevel_) && (hostPeer_ == 0 || lobby_.InLobby());
        if (!migration_.Active()) { migrateBoard_ = ScoreCarry{}; migrateObjects_.clear(); }
        if (net_) { HSM_LOG("session: network reset (%s)", why); net_->Stop(); }
        steamNet_ = nullptr; net_.reset(); menuAfterResults_ = false; hostEndedRun_ = false;
        deflectSeen_.Clear();
        ++sessionGen_; reportOffer_ = ReportOffer{}; autoAttachDue_ = false;   // R2: no offer or late report outlives its session
        game::shareddice::Clear();                   // the game's own randomness again
        claims_.Stop();                              // the hooks go before any fighter does
        fx_.Stop();                                  // with its paint boxes on the stand-ins
        equip_.Stop();
        ClearScriptHooks(kStockFlowOwner);
        game::cryptscoop::RemoveScripts();
        grabs_.Stop();                               // unmarks the fighters it held, so before they go too
        props_.Stop();
        severs_.Stop();
        gore_.Stop();
        // host
        for (uint8_t slot = 1; slot < kMaxFighters; ++slot) DespawnFighter(slot);
        roster_.Clear(); director_ = HostDirector{}; hostBlobs_.Clear(); peers_.clear(); helloWatch_.Clear(); helloWaiting_.clear(); blobVersion_.fill(0); dealtBlob_.fill(0); hostExport_.clear();
        for (auto& b : ownLoadout_) b.clear();
        ownBlobId_.fill(0);
        barrelTravel_.reset(); bossBarrel_.Clear();
        picksValid_ = false; hostPending_ = false; openedAsHost_ = false; followingTravel_ = false; travelSeq_ = 0; bench_.Clear(); benchedFrom_.clear();
        for (auto& [e, ref] : bots_) adapter_.DestroyFighter(ref.obj, ref.index);
        bots_.clear(); botWatch_.Clear(); botKillAt_.clear(); botLoseLogged_ = 0; match_ = Match{}; kills_ = KillLog{}; info_ = MatchInfo{}; vanillaGrabbing_ = false; groundSeen_ = false; groundClearSeen_ = false; clearCount_ = 0; nextGroundClear_ = 0; feed_.clear(); banner_.Reset(); tints_.clear();
        keptMatch_.reset(); reloadPending_ = false;
        ownDeadPending_ = false; ownRespawn_.Reset(); dropClearPending_ = false; mapGate_.Reset();
        mirrorBlob_.clear(); roleOf_.clear(); rolesDirty_ = false; ownBlob_ = 0;
        // client
        for (auto& [e, ref] : puppets_) {
            adapter_.DestroyFighter(ref.obj, ref.index);   // a stand-in: its weapons go too
        }
        puppets_.clear(); world_ = ClientWorld{}; clientBlobs_.Clear(); clientAssembler_ = BlobAssembler{}; lastUpload_.clear();
        modMapHost_.reset(); modMapChecked_ = false; modMapApproved_.clear(); pendingTravel_.reset();
        hostPeer_ = 0; welcomed_ = false; snappedOwn_ = false; hellosSent_ = 0;
        hostSteam_ = 0; meshOn_ = false; meshPeers_.Clear(); meshHearing_.Clear(); meshMasks_.Clear(); peerMapDirty_ = false;
        peerPingOn_ = false; meshDedupe_.Clear(); pings_.Clear(); pongs_.Clear(); pingTables_.clear(); nextPingTable_ = 0;
        routeLinks_.Clear(); routePlanner_.Clear(); nextRoutePlan_ = 0;
        for (MsgBudget& b : meshBudget_) b = MsgBudget{};
        meshRx_ = meshDropped_ = meshRelaySkipped_ = 0;
        voice_.Stop(); voiceState_ = {}; voiceSeq_ = 0; voiceDrops_ = VoiceDrops{}; voiceRelayed_ = 0; voiceCutLogs_ = 0;
        voteState_ = VoteStateMsg{}; voteWasActive_ = voteDirty_ = false; voteSentAt_ = 0;
        detour_.Clear(); pairKeys_.Clear(); detourEpoch_ = 0; detourDirty_ = false; detourStats_ = DetourStats{}; detourLoggedEpoch_ = -1;
        meshDirectTx_ = meshDupes_ = 0;
        reservations_.Clear();
        RestoreFoes();
        adapter_.RestoreScenario();
        progVote_.Cancel(); progState_ = ProgVoteMsg{}; progStateAt_ = 0; progHubSince_ = 0; progAutoDone_ = false;
        progHubListSeen_ = false;   // no hub visit any more: the fight list's one shot is back
        progressionPaidThisFight_ = false;   // no Progression fight is open any more: its purse is undecided again
        progressionEliminations_.Clear();    // One life applies only through the rounds of one fight
        progressionEliminated_ = false;
        SetMyWillie(nullptr);                    // the permanent input hooks must stop swallowing this pawn's look
        held_.fill(Held{});
        hostLoss_ = HostLossMonitor(NowMs());
        // owner sync
        standIns_.Clear(); grabs_.Clear(); chests_.Clear(); boxes_.Clear(); abyss_.Clear(adapter_); streams_.Clear(); lives_.clear(); respawnQueue_.clear();
        lateDue_ = false; lateOwned_.clear();
        // host physics: back to owner sync until a host says otherwise (Welcome, MatchInfo)
        syncMode_ = nextSync_ = clientNextSync_ = SyncMode::Owner; standIns_.SetReplica(false);
        capture_ = InputCapture{}; replicaLook_ = {}; inputCadence_.Reset(); inputsTx_ = 0; inputSending_.reset();
        ResetLeases(); ownLeased_ = false; nativeButtons_ = 0; ResetHostDelay();
        PhotoReset();   // #2624: photo mode ends with the session
        rouletteView_ = {}; rouletteBody_.clear(); rouletteShot_ = 0;
        seekerHeld_.store(false); if (seekerBlind_) { adapter_.SetBlind(false); seekerBlind_ = false; }   // Hide and Seek: nobody stays blind after the session
        ownDeathReported_ = false; nextKeepAlive_ = 0; streamsDropped_ = claimsRejected_ = 0;
        lifeBook_.Clear(); poseLink_.SetSendDeltas(cfg_.poseDelta); clientLife_.fill(0); staleLife_ = 0;
        vote_.Clear(); pendingDrops_.clear(); rejected_.reset(); rejectedDetail_.clear();
        modListSent_ = ~0u; sessionMods_ = SessionModsMsg{}; sessionModsSeen_ = false; sessionModsDirty_ = true; hostRuleSet_ = false; nextModTick_ = 0;
        if (cryptsLeft) { gatherMenuAt_ = NowMs() + 1000; HSM_LOG("crypts: the session is over; leaving the Crypts run"); }
        gather_.Stop(); gatherClock_ = GatherClock{}; gatherSelf_ = GatherSelf::None; battleMap_.clear(); gatherKits_.clear(); freshKits_.clear(); entryKits_.clear();
        gatherKit_.clear(); gatherKitSent_.clear(); gatherClockSentAt_ = kitSnapAt_ = 0; kitReadFails_ = 0; gatherRunSeq_ = 0;
        kitSnapNever_ = true; gatherOpening_ = false; gatherMinuteWarned_ = false; togetherAlive_ = false;
    }

    // ------------------------------------------------------------------ travel / levels
    // Our own OpenLevel bypasses the travel hook, so a level the host opens itself (Start match, -hsmauto, the bridge,
    // Progression back to the hub) must be announced to the lobby here, after the GI settings for it are set.
    void HostTravel(const std::string& level) {
        if (!OnOpenLevel(level, true, "") && IsSoloLevel(level)) return;   // single-player content: refused, see OnOpenLevel
        game::OpenLevel(lastGameMode_, level, true, "");
    }

    // Modded maps: what clients are told about the level the host opens (empty path for a stock map). Nothing is sent but
    // the map path and the pak's name, size and SHA-256.
    static ModMapMsg HostModMapFor(const std::string& level) {
        const HostModMapResult r = game::modmaps::HostMessage(level);
        if (r.state == HostModMap::Stock) return ModMapMsg{};
        if (r.state == HostModMap::HashPending) HSM_LOG("maps: the pak of %s is still being hashed; clients get the map path only", level.c_str());
        return r.msg;
    }

    // Client: the host's modded-map message, and the check of it against the paks on this machine.
    void ModMapTick() {
        if (!modMapHost_ || modMapChecked_) return;
        const ModMapVerdict v = game::modmaps::Decide(*modMapHost_);
        if (v == ModMapVerdict::Pending) return;
        modMapChecked_ = true;
        if (v == ModMapVerdict::NoMap) { modMapApproved_.clear(); pendingTravel_.reset(); return; }
        if (v == ModMapVerdict::Ok) {
            modMapApproved_ = modMapHost_->path;
            HSM_LOG("maps: host's modded map %s is available here", modMapHost_->path.c_str());
            if (pendingTravel_) { Travel tr = *pendingTravel_; pendingTravel_.reset(); FollowTravel(tr); }
            return;
        }
        const std::string line = ModMapJoinLine(*modMapHost_, v);
        HSM_LOG("maps: cannot join, %s", line.c_str());
        pendingTravel_.reset(); modMapApproved_.clear(); modMapHost_.reset();
        const bool fight = InFightLevel();
        EndMigrationOnLeave("modded map missing");
        welcomed_ = false;                             // the lobby's onLeft must not open the menu a second time
        if (steamMode()) lobby_.Leave();
        ResetNetwork("modded map missing");
        ui::Notify(notices::Plain(NoticeKind::Error, "LOBBY", line, "rejected"));
        notice_ = line;
        if (fight) game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    void FollowTravel(const Travel& tr) {
        if (followingTravel_ && tr.seq == travelSeq_ && pendingLevel_ == tr.level) return;
        benchedFrom_.clear();                         // the host has moved on: a lobby wait is over (session/hsm_bench.h MigrationReopenLevel)
        // Back in the lobby already (a BACK TO LOBBY of this guest, then the host's): the menu is not opened again, only confirmed.
        if (IsMenuLevel(tr.level) && IsMenuLevel(currentLevel_) && net_ && welcomed_) {
            travelSeq_ = tr.seq; pendingLevel_ = tr.level;
            HSM_LOG("client: following host to %s (travel #%u): already in the menu; staying", tr.level.c_str(), tr.seq);
            if (!readyHeld_) SendReady();
            return;
        }
        // Already here (the host re-sends its travel after our Hello): confirm instead of reloading.
        const std::string& here = currentLevel_;
        if (tr.seq == travelSeq_ && !here.empty() && tr.level.find(here) != std::string::npos) {
            if (!readyHeld_) SendReady();             // a held Ready goes once the rooms are in (ReadyHoldTick)
            return;
        }
        RememberFoes();
        // The multiplayer career in or out before the host's settings land: a load keeps this machine's settings and the
        // travel's go on top; a save writes the career as Progression left it.
        if (cfg_.progressionSave) saveGuard_.CareerTravel(adapter_, CareerTravelOf(tr.level, tr.settings), false, cfg_.progressionSlot);
        size_t applied = game::ApplyGameSettings(tr.settings);
        fightSettings_ = tr.settings;
        travelSeq_ = tr.seq; pendingLevel_ = tr.level;
        HSM_LOG("client: following host to %s (%zu settings applied)", tr.level.c_str(), applied);
        followingTravel_ = true;
        game::OpenLevel(lastGameMode_, tr.level, tr.absolute, tr.options);
        // The host's shared Crypts: this level builds the rooms the host's director places (crypts_layout.cpp, coop mode). The rooms of
        // an earlier run are forgotten here: the host sends the new run's after this Travel, never before.
        const bool shared = net_ && !IsHost() && GatherOn() && gatherClock_.together() && IsSoloLevel(tr.level);
        game::cryptslayout::ArmCoop(shared);
        if (shared) { cryptRooms_.Clear(); cryptBuilt_.Clear(); cryptAckSent_ = 0; game::cryptsloot::Reset(); }
    }

    bool CellarErrand(const std::string& level) {
        if (FindMap(level) != FindMap("Map_Arena_Cellar") || !steamMode() || !lobby_.Progression() || IsServer() ||
            !cfg_.progressionSave || !saveGuard_.Blocking() || !saveGuard_.CareerLoaded() ||
            adapter_.FreeModeActive() || adapter_.CareerGameMode() != 2) return false;
        UObject* gi = adapter_.GameInstance();
        bool split = false, crash = false;
        if (!gi || !GetBool(gi, "Progression Multiplayer", split) || split || !GetBool(gi, "Crash Open", crash) || crash) return false;
        int64_t won = -1, total = -1, due = -1, amount = -1;
        return adapter_.CareerCombatMode() == 1 && adapter_.GetCareerInt("Combatants Amount", amount) && amount == 0 &&
               adapter_.GetCareerInt("Rounds Won", won) && won == 0 && adapter_.GetCareerInt("Rounds to WIn", total) && total == 0 &&
               adapter_.GetCareerInt("Due Reward", due) && due == 5;
    }

    bool BarrelTravelHere() const {
        return barrelTravel_ == travelSeq_ && openedAsHost_ && IsHost() && lastTravel_ && lastTravel_->seq == travelSeq_ &&
               FindMap(currentLevel_) == FindMap("Map_Arena_Cellar") && FindMap(lastTravel_->level) == FindMap(currentLevel_);
    }

    bool OwnBarrelTravel() {
        return BarrelTravelHere() && CellarErrand(lastTravel_->level);
    }

    bool OnOpenLevel(const std::string& level, bool absolute, const std::string& options) {
        pauseLiftArmed_ = false;                       // the old level's world is going away
        ShowProfilerMessage(ue::prof::StopCapture());   // before the old level's functions are freed
        bool joined = steamMode() ? lobby_.InLobby() : net_ != nullptr;
        // The procedural dungeon (Game Mode 6, the Seer's "Go to Hell"; build 26568321) is single-player content: every
        // machine would build its own dungeon from unseeded draws (BP_Procedural_Dungeon_Director.cpp:408), and the level has
        // no match setup (BP_LevelManager.cpp:758). Refused for the host (no travel is sent) and a client alike.
        // A Crypts gather (#3199) opens it on purpose, each machine its own run: the game may open it again during that run
        // (a fall out of the world, BP_Procedural_Block_Master.cpp:393), and the run goes on.
        if (joined && IsSoloLevel(level) && !SharedHostOpen(level)) {   // the host's shared run travels everyone: below
            const bool run = gatherOpening_ || (InCryptsRun() && gatherSelf_ == GatherSelf::Gathering);
            if (!SoloLevelAllowed(level, run)) {
                if (GatherOn()) HSM_LOG("crypts: %s not opened: during a gather only this machine's own Crypts run opens", level.c_str());
                else HSM_LOG("session: %s is single-player content (the procedural dungeon); not opened while in a lobby - leave the lobby to play it solo", level.c_str());
                return false;
            }
            if (!gatherOpening_) {
                gatherSelf_ = GatherSelf::Opening; gatherOpening_ = true;
                SendGatherNote(GatherNote::Loading);
                HSM_LOG("crypts: the game opens the Crypts again (%s); the run goes on, the kit so far kept", level.c_str());
            }
            return true;                               // this machine only: no Travel for the lobby
        }
        if (joined && GatherOn()) {
            // Together: the host's levels are everyone's, the shared Crypts and whatever follows it (a Travel); the host
            // leaving the shared Crypts ends the run early (TogetherHostLeaves). A client's own level is its own, as Apart.
            if (!IsHost() || !gatherClock_.together()) return GatherLevelOpen(level);
            if (!IsSoloLevel(level)) TogetherHostLeaves(level);   // the shared Crypts is the dungeon level; any other level is a leave
        }
        // The Innkeeper accepts with relative travel. A crash reload already cleared Crash Open but travels absolute.
        const bool barrel = joined && IsHost() && cfg_.progressionBarrel && !absolute && options.empty() &&
                            FindMap(currentLevel_) == FindMap(kHubLevel) && CellarErrand(level);
        if (joined && IsHost() && !barrel && !IsMenuLevel(level) && adapter_.EndErrandMode())
            HSM_LOG("session: %s opened as an errand (Game Mode 2); a session plays it as a normal fight", level.c_str());
        // The host's multiplayer career in or out, before its settings are captured for the travel: a load keeps the
        // fight's settings (StartProgression set them) and brings the career's Day Time, which the clients then light by.
        if (joined && IsHost() && !IsServer() && cfg_.progressionSave)
            saveGuard_.CareerTravel(adapter_, CareerTravelOf(level, game::CaptureGameSettings()), true, cfg_.progressionSlot);
        if (!joined || IsHost()) {                     // remembered even before hosting, for late joiners
            Travel t; t.level = level; t.absolute = absolute; t.options = options; t.settings = game::CaptureGameSettings();
            lastTravel_ = t;
        }
        fightSettings_.clear();
        if (!joined) {
            return true;
        }
        if (IsHost()) {
            Travel& t = *lastTravel_; t.seq = ++travelSeq_;
            openedAsHost_ = true;
            barrelTravel_ = barrel ? std::optional<uint32_t>(t.seq) : std::nullopt;
            bossBarrel_.Clear();
            if (barrel) HSM_LOG("progression: following the Cellar barrel for travel #%u", t.seq);
            for (uint8_t e : bench_.Lifted(travelSeq_)) {   // a travel ends every guest's wait in the lobby (session/hsm_bench.h): it comes along
                match_.Return(e); infoDirty_ = true;
                HSM_LOG("host: entity %u is back from the lobby with travel #%u", unsigned(e), t.seq);
            }
            fightSettings_ = t.settings;
            const uint64_t seed = NewLevelSeed();   // shared dice: a fresh seed for every level the host opens
            game::shareddice::SetSeed(seed);
            nextSync_ = WantedSyncMode();   // the new level's sync mode: in a MatchInfo ahead of the Travel
            EndLeases("level change");   // ahead of the Travel: every fighter is its owner's in the new level
            if (net_) {
                BroadcastInfo(NowMs());
                net_->Broadcast(kChanReliable, Encode(HostModMapFor(level)), true);   // modded maps: before the Travel, so a client can refuse in time
                net_->Broadcast(kChanReliable, Encode(dice::LevelSeedMsg{t.seq, seed}), true);   // before the Travel: it is set by the time the level's BeginPlay runs
                net_->Broadcast(kChanReliable, Encode(t), true);
            }
            const MatchConfig shown = lobby_.config();
            const MapInfo* shownMap = FindMap(level);   // the Crypts map by its name, not the level's file name
            lobby_.SetPublicState(IsMenuLevel(level) ? "menu" : "playing",
                                  shownMap && shownMap->crypts ? std::string(shownMap->display) : level.substr(level.find_last_of('/') + 1),
                                  lobby_.Progression() ? "" : ModeNameFor(shown, lobby_.PlayerCount(), lobby_.MaxPlayers()));
            HSM_LOG("host: travel #%u to %s (%zu settings) sent to lobby", t.seq, level.c_str(), t.settings.size());
            return true;
        }
        if (IsMenuLevel(level)) return true;           // clients can always go back to the menu
        HSM_LOG("client: in a lobby - waiting for the host to start the fight (leave the lobby to play solo)");
        return false;
    }

    void OnLevelLoaded() {
        followingTravel_ = false;
        game::GameCheckSweep();   // the classes this level brought in
        abyss_.Clear(adapter_);   // its tiles went with the old level
        const bool fromFight = InFightLevel();
        currentLevel_ = ObjectName(OuterOf(OuterOf(lastGameMode_)));   // GameMode -> PersistentLevel -> World
        game::cryptslayout::OnLevel(lastGameMode_, adapter_, NowMs());   // a table of rooms the loader was armed with is built here (nothing arms one yet)
        readyHeld_ = false;
        if (InFightLevel()) benchedFrom_.clear();
        progressionHub_ = InFightLevel() && currentLevel_.find("Hub") != std::string::npos && !adapter_.FreeModeActive();
        if (progressionHub_) {
            HSM_LOG("session: %s is the Progression hub; no fighters, the game keeps its own input", currentLevel_.c_str());
            // A host elected in the Tavern can number the next fight like the previous one. Keep the receipt
            // across a reconnect to a fight, and retire it only on a completed multiplayer Tavern visit.
            if (steamMode() ? lobby_.InLobby() : net_ != nullptr) progResultOnce_ = {};
            progressionEliminated_ = false;              // a Tavern/new fight resets the client's carried spectator state
            progHubListSeen_ = false;   // a new hub visit: the fight list's diagnostics and refill get their one shot again (#621)
            // The multiplayer career is written as the last fight left it (its purse paid): a crash loses that fight at most.
            if (cfg_.progressionSave && (steamMode() ? lobby_.InLobby() : net_ != nullptr)) saveGuard_.CareerHubLoaded(adapter_);
        }
        HSM_LOG("session: level loaded (%s)", currentLevel_.c_str());
        if (fromFight && IsMenuLevel(currentLevel_) && steamMode() && lobby_.InLobby()) {   // BACK TO LOBBY, or the host's own return: the lobby page opens
            lobbyPageUntil_ = std::max(NowMs(), 1u) + 30000;
            HSM_LOG("session: back in the menu with the lobby kept; the lobby page opens");
        }
        gatherOpening_ = false; gatherMenuAt_ = 0;      // Crypts: the run's level (or the menu) is in
        if (net_ && GatherOn() && IsMenuLevel(currentLevel_) && gatherSelf_ != GatherSelf::None && gatherSelf_ != GatherSelf::Gathering) {
            // Waiting here: the note closes the host's load window opened by the Loading note sent on the way.
            if (gatherSelf_ == GatherSelf::Opening) { gatherSelf_ = GatherSelf::Waiting; HSM_LOG("crypts: the Crypts did not open; waiting in the menu"); }
            SendGatherNote(GatherNote::Waiting);
        }
        if (SharedCryptsHere())
            HSM_LOG("crypts: %s loaded: the shared Crypts (%u s left)", currentLevel_.c_str(), gatherClock_.LeftMs(NowMs()) / 1000);
        else if (IsSoloLevel(currentLevel_) && GatherOn())
            HSM_LOG("crypts: %s loaded: this machine's own Crypts run (%u s left); no fighters synced", currentLevel_.c_str(), gatherClock_.LeftMs(NowMs()) / 1000);
        else if (IsSoloLevel(currentLevel_))
            HSM_LOG("session: %s is single-player content (the procedural dungeon): not a match level, no fighters synced, the game keeps its own flow", currentLevel_.c_str());
        game::CryptsProbeLevel(cfg_.cryptsProbe, IsSoloLevel(currentLevel_), lastGameMode_, NowMs());
        CryptsCoopLevel();
        levelLoadedAt_ = NowMs();
        SetMyWillie(nullptr);                        // the old world's fighter is gone; the next tick names the new one
        ResetSpectateForLevel();                    // never carry a camera actor or target pointer across a world
        peerSilence_.LevelLoaded(NowMs());   // the clients load too, and send nothing meanwhile
        ui::ChatDrop("level change");   // the new level's controller starts with the game's input
        agent::VmHookFlush();
        mirror_.OnLevel();
        twin_.OnLevel();
        mirrorDone_ = false; mirrorSince_ = 0;
        game::PaintDeferLevelChanged();
        if (ScriptHookActive()) ResolveScriptHooks();   // the level's Blueprint classes and overrides are loaded now
        snappedOwn_ = false; picksValid_ = false;
        held_.fill(Held{});                          // agent-held axes do not carry into the next level
        groundOffset_.reset(); foesStopped_ = false;
        if (FighterLevel() && !fightSettings_.empty()) {   // a session fight: the mode its travel set, whatever the load did
            const std::string changed = game::ChangedGameSettings(fightSettings_);
            if (!changed.empty())
                HSM_LOG("session: the level load changed the fight's settings (%s); set back (%zu)", changed.c_str(),
                        game::ApplyGameSettings(fightSettings_));
        }
        // The Fenced-ring fight of this level (its travel settings carry lose condition 3): GuardFence's post hook on
        // the level manager re-sets it once the level's own load reset wipes it (~2.5 s past the re-assert above).
        fenceFight_ = FighterLevel() && LoseConditionOf(fightSettings_) == hsm::kLoseConditionFence;
        fenceLogged_ = false;
        if (fenceFight_) HSM_LOG("scenario: fenced ring fight on %s (lose condition 3 from the travel; fence_fix=%d)", currentLevel_.c_str(), int(cfg_.fenceFix));
        oneFight_ = InFightLevel() && !adapter_.FreeModeActive();   // a client has the host's GI settings (Travel) by now
        // Players are built for the lobby's tier whatever their gear (both sides read it from the Steam lobby; the host's
        // force_strength rules, a client has it from MatchInfo); MatchInfo keeps it current. 0.8.0-pre20, #294 #295 #301.
        {
            const bool lobbyMatch = steamMode() && lobby_.InLobby() && MatchLevel() && !lobby_.Progression();   // the Tavern's co-op fights keep their builds
            const MatchConfig lc = lobbyMatch ? lobby_.config() : MatchConfig{};
            adapter_.SetBuild(ForcedWeight(lc), lobbyMatch && (IsHost() ? ForcesBuild(cfg_.forceStrength, lc) : info_.forceStrength != 0), int(lc.tier));   // the Bodies row Own: no forced build
        }
        adapter_.SetBare(steamMode() && lobby_.InLobby() && MatchLevel() && !lobby_.Progression() &&
                         (IsBare(lobby_.config()) || ScenarioBare(lobby_.config())));   // Brawl and Tag, the Brawling scenario: no gear on any body
        adapter_.SetBlossfechten(MatchLevel() && ScenarioBlossfechten(lobby_.config()));   // the Blossfechten scenario: no armour on any body, right hand only
        if (!InFightLevel()) { RestoreFoes(); adapter_.RestoreScenario(); }
        progState_ = ProgVoteMsg{};                     // a vote from the old level is over
        if (FighterLevel()) scenarioLogAt_ = NowMs() + 4000;   // the combat events' spike log, once the level has begun play
        inputFixAt_ = net_ && FighterLevel() ? NowMs() + 1500 : 0;
        inputFixRepeat_ = false;   // a load before the 4.5 s repeat left it set: the next level got one restore, not two
        respawnInput_.Clear();
        menuInputAt_ = InFightLevel() ? 0 : NowMs() + 500; menuInputRepeat_ = false;
        if (net_ && MatchLevel() && !bugHintShown_ && !bugHintAt_) bugHintAt_ = NowMs() + 8000;   // once the fight is under way
        probeSince_ = FighterLevel() ? std::max(NowMs(), 1u) : 0;
        hitKind_.clear(); fighterOfFrame_.clear(); otherActorOffset_.clear(); normalImpulseOffset_.clear(); hitProbe_.Clear(); hitProbe_.SetOn(cfg_.helpImprove);   // the old level's classes and functions are gone
        spawnIgnore_.clear();
        // The sync mode is fixed for the level: the host's pick at the travel, which its clients heard before the Travel.
        if (net_) SetSyncMode(IsHost() ? nextSync_ : clientNextSync_);
        // Host side: every actor of the old level is gone.
        for (Fighter& f : fighters_) { f.actor.Clear(); f.input.ReleaseAll(); }
        director_.OnLevel(FighterLevel(), NowMs(), travelSeq_);
        serverTravelling_ = false; serverAnchor_.reset(); serverPawnSeenAt_ = serverStripAt_ = 0; serverStripped_ = 0; anchorSearch_.OnLevel(NowMs());
        if (net_ && !IsHost()) hostLoss_.Reset(NowMs());   // the load itself froze the loop: that silence is not the host's (N1)
        // A reload that keeps the match (HostReloadKeepMatch): the host holds on to it until everyone is in again.
        if (reloadPending_ && IsHost() && MatchLevel() && currentLevel_ == reloadLevel_ && match_.phase() != MatchPhase::Idle) {
            keptMatch_ = match_; keptRoles_ = roleOf_;
        } else if (reloadPending_) {
            HSM_LOG("reset: %s loaded instead of %s; the match is not kept", currentLevel_.c_str(), reloadLevel_.c_str());
        }
        reloadPending_ = false;
        bots_.clear(); botWatch_.Clear(); botKillAt_.clear(); botLoseLogged_ = 0; match_ = Match{}; kills_ = KillLog{}; sidesValid_ = false; wave_ = 0; info_ = MatchInfo{}; vanillaGrabbing_ = false; groundSeen_ = false; groundClearSeen_ = false; clearCount_ = 0; nextGroundClear_ = 0; feed_.clear(); banner_.Reset();
        tints_.clear();
        if (currentLevel_.find("Ambush") != std::string::npos)
            HSM_LOG("maps: the Forest arena (%s) loaded", currentLevel_.c_str());
        ownDeadPending_ = false; ownRespawn_.Reset(); dropClearPending_ = false; mapGate_.Reset(); ownDiedAt_ = 0; mirrorBlob_.clear(); roleOf_.clear(); rolesDirty_ = false; ownBlob_ = 0;
        // Client side: puppets died with the level; the host re-announces them after Ready.
        world_.OnLevel(); puppets_.clear();
        ownLeased_ = false; nativeButtons_ = 0; ResetLeases(); ResetHostDelay();   // the bodies went with the level
        PhotoReset();   // #2624: and photo mode with them (its screen went with the level)
        seekerHeld_.store(false); seekerBlind_ = false;   // Hide and Seek: the new level has a camera manager of its own
        levelGate_.OnLevel(game::SteadyNowMs()); nextGateProbe_ = 0; managerProbed_ = false; recreate_.Clear(); lostSlots_.clear(); spawnRetry_.Clear(); divergedPuppets_.clear();
        // Owner sync, client: the stock pawn the level gives player 0 is replaced by the dressed fighter the host
        // announces, once the level's own start-up cleanup is over (ClientGateOpen).
        if (net_ && !IsHost() && FighterLevel()) ownDeadPending_ = true;
        // Owner sync: every stand-in died with the level (the feeds stay: their owners keep streaming).
        for (uint8_t e = 1; e <= kMaxWillies; ++e) { standIns_.Detach(e); severs_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e); }
        deflectSeen_.Clear();                        // a new level: every sender's knock count starts afresh
        gore_.Clear();
        grabs_.Clear();
        props_.Clear();                              // every prop actor died with the level
        lives_.clear(); gaveUp_.clear(); ownDeathReported_ = false; respawnQueue_.clear();
        lateDue_ = false; lateOwned_.clear();
        if (!net_) return;
        if (SoloHere()) return;                      // a Crypts run: nothing to share, no Ready (its InCrypts note says it is in)
        if (IsHost()) { ShareHostLoadout(); return; }
        if (welcomed_) UploadLoadout();             // before Ready, so the host never spawns us in a stale loadout
        if (game::cryptslayout::Pending() > 0 && !game::cryptslayout::CoopLive()) {    // a shared Crypts map: Ready once its rooms are in (ReadyHoldTick); the co-op rooms are not known yet, the host holds the fighter instead
            readyHeld_ = travelSeq_ != 0;
            if (readyHeld_) HSM_LOG("client: Ready held until the shared Crypts rooms are in (%d loading)", game::cryptslayout::Pending());
            return;
        }
        if (travelSeq_) SendReady();
    }

    void SendReady() {
        if (!net_ || !hostPeer_) return;
        Ready r; r.travelSeq = travelSeq_; r.level = pendingLevel_;
        net_->Send(hostPeer_, kChanReliable, Encode(r), true);
    }

    // What the level gate and the fighter grace read of a shared Crypts map: whether this level is one, and its rooms
    // still loading.
    static LevelProbe LayoutProbe() {
        LevelProbe p;
        p.layout = game::cryptslayout::Active();
        p.layoutPending = game::cryptslayout::Pending();
        return p;
    }

    // Client, a shared Crypts map: the Ready held at the level load goes once no room is loading, or at kLayoutMaxWaitMs.
    void ReadyHoldTick() {
        if (!readyHeld_) return;
        if (!net_ || IsHost()) { readyHeld_ = false; return; }
        const uint32_t since = NowMs() - levelLoadedAt_;
        if (LayoutHolds(LayoutProbe(), double(since))) return;
        readyHeld_ = false;
        HSM_LOG("client: shared Crypts rooms %s after %.1f s; Ready sent", game::cryptslayout::Pending() > 0 ? "still loading (timed out)" : "in", since / 1000.0);
        SendReady();
    }

    // ------------------------------------------------------------------ host
    struct Fighter { ActorRef actor; InputApplier input; uint32_t inputsRx = 0, lastInputAt = 0; uint8_t lockTarget = 0; };   // input: host physics, its player's
    struct Peer { uint8_t slot = 0; uint64_t key = 0; BlobAssembler blobs, changeBlobs; LoadoutChangeLimiter changeLimit; uint32_t helloAt = 0; ChatRateLimiter chat; MsgBudget budget; std::string name, modBuild;
                   uint32_t reportShareAt = 0; bool reportShared = false;
                   PlayerMods mods; bool sameBuild = false; ChallengeTracker challenge; bool heldDropLogged = false; };   // mod rules: held until its ModList passes
    static constexpr uint32_t kHelloRepeatMs = 5000;

    // ------------------------------------------------------------------ mod rules (gameplay/mod_rules.h, docs/PLAN_MOD_RULES.md)
    // Host: a joiner is held (no fighter) until its ModList passes the lobby's rule; afterwards each new ModList and each
    // rule change is checked again, with kModRuleGraceMs to fix it. Same HSMMod build as the host: code challenges every
    // 60..180 s (session/hsm_mod_challenge.h). Steam sessions only: the mod scans run there (ui/menu.cpp Tick).
    bool ModRulesOn() const { return game::modrules::Enabled() && steamMode(); }

    bool ModHeld(uint8_t slot) const {
        const std::optional<uint32_t> id = PeerOfSlot(slot);
        if (!id) return false;
        auto it = peers_.find(*id);
        return it != peers_.end() && it->second.mods.held;
    }

    void OnModList(Peer& p, const ModListMsg& m) {
        p.mods.haveList = true;
        p.mods.report = m.report;
        NormalizeReport(p.mods.report);
        p.mods.official = m.official;
        sessionModsDirty_ = true;
        HSM_LOG("host: slot %u mods (%s build, %s): %s", p.slot, p.sameBuild ? "same" : "other", OfficialName(m.official), ReportLogLine(p.mods.report).c_str());
        nextModTick_ = NowMs();   // decide on the next tick
    }

    void ModRulesTick() {
        if (!net_ || !ModRulesOn()) return;
        const uint32_t now = NowMs();
        if (!DueAt(now, nextModTick_)) return;
        nextModTick_ = now + 250;
        const ModReport& own = game::modrules::Own();
        const ModRule rule = game::modrules::HostRule(lobby_);
        // The rule applies at once: the host's own report and build only loosen it (its cheats allowed; official-only off
        // once the update check finds this build unofficial), so nothing still running here admits a player the finished
        // checks would refuse. The chat line about a change waits for the scan.
        if (!hostRuleSet_ || !(rule == hostRule_)) {
            if (hostRuleSet_ && own.complete) ServerSay("Mod rules now: " + RuleSummary(rule) + ".");
            HSM_LOG("host: mod rules %s: %s", hostRuleSet_ ? "changed" : "in force", RuleSummary(rule).c_str());
            hostRule_ = rule; hostRuleSet_ = true;
            lobby_.hostClasses = rule.classes;
        }
        std::vector<std::pair<uint32_t, PlayerModVerdict>> removes;
        for (auto& [id, p] : peers_) {
            const PlayerModVerdict v = StepPlayerMods(p.mods, hostRule_, p.sameBuild, now);
            switch (v.step) {
                case PlayerModStep::Wait: break;
                case PlayerModStep::Admit:
                    HSM_LOG("host: slot %u passed the mod rules (%s) after %u ms", p.slot, RuleSummary(hostRule_).c_str(), unsigned(now - p.mods.heldSinceMs));
                    if (game::modrules::ChallengeEnabled() && p.sameBuild && game::modrules::CodeSize()) p.challenge.Start(now);
                    else HSM_LOG("host: slot %u: no code challenges (%s)", p.slot, !game::modrules::ChallengeEnabled() ? "mod_challenge=0" : !p.sameBuild ? "another HSMMod build" : "own code unreadable");
                    net_->Send(id, kChanReliable, Encode(sessionMods_), true);
                    break;
                case PlayerModStep::Warn:
                    HSM_LOG("host: slot %u no longer fits the mod rules: %s (removed in %llu s unless fixed)", p.slot, v.detail.c_str(), (unsigned long long)(kModRuleGraceMs / 1000));
                    Reply(id, v.detail + " Fix it within " + std::to_string(kModRuleGraceMs / 1000) + " s or you leave the lobby.");
                    break;
                case PlayerModStep::Clear:
                    HSM_LOG("host: slot %u fits the mod rules again", p.slot);
                    Reply(id, "Your mods fit the lobby's rules again.");
                    break;
                case PlayerModStep::Remove: removes.push_back({id, v}); continue;
            }
            if (!p.challenge.active()) continue;
            if (p.challenge.Tick(now) == ChallengeOutcome::Timeout) HSM_LOG("host: slot %u: code challenge %u unanswered (%u failure(s))", p.slot, p.challenge.id(), p.challenge.fails());
            if (p.challenge.ShouldRemove()) {
                PlayerModVerdict r; r.step = PlayerModStep::Remove; r.reason = RejectReason::ModifiedClient;
                r.detail = "Your HSMMod failed the host's code check. Reinstall the release and join again.";
                removes.push_back({id, r});
                continue;
            }
            if (p.challenge.Due(now)) SendChallenge(id, p, now);
        }
        for (const auto& [id, v] : removes) {
            auto it = peers_.find(id);
            if (it == peers_.end()) continue;
            HSM_LOG("host: removing slot %u (reason %d, %s): %s", it->second.slot, int(v.reason), it->second.mods.held ? "before its fighter" : "mid-lobby", v.detail.c_str());
            DropMember(id, v.reason, v.detail);
        }
        if (game::modrules::OwnVersion() != sessionModsOwnVersion_) { sessionModsOwnVersion_ = game::modrules::OwnVersion(); sessionModsDirty_ = true; }
        if (sessionModsDirty_) {
            sessionModsDirty_ = false;
            SessionModsMsg m = BuildSessionMods(SessionReports());
            if (!(m.entries == sessionMods_.entries) || m.truncated != sessionMods_.truncated) {
                sessionMods_ = std::move(m);
                std::vector<uint8_t> encoded;
                for (const auto& [id, p] : peers_) if (!p.mods.held) {
                    if (encoded.empty()) encoded = Encode(sessionMods_);
                    net_->Send(id, kChanReliable, encoded, true);
                }
                HSM_LOG("host: session mods: %zu item(s)%s", sessionMods_.entries.size(), sessionMods_.truncated ? " (cut)" : "");
            }
        }
    }

    // The reports SessionMods unites: every admitted player's, and the host's own when it plays (a role=server host is
    // not a player: its mods are its own business).
    std::vector<SlotReport> SessionReports() const {
        std::vector<SlotReport> reports;
        const ModReport& own = game::modrules::Own();
        if (own.complete && localFighter_) reports.push_back({kHostSlot, &own});
        for (const auto& [id, p] : peers_) if (p.mods.haveList && !p.mods.held) reports.push_back({p.slot, &p.mods.report});
        return reports;
    }

    void SendChallenge(uint32_t id, Peer& p, uint32_t now) {
        ModChallengeMsg m; m.id = ++challengeSeq_;
        SecureRandom(m.nonce, sizeof m.nonce);
        uint8_t r[16]; SecureRandom(r, sizeof r);
        uint64_t seed = 0, gap = 0;
        for (int i = 0; i < 8; ++i) { seed = seed << 8 | r[i]; gap = gap << 8 | r[8 + i]; }
        m.ranges = PickRanges(seed, game::modrules::CodeSize());
        Sha256Digest expect{};
        if (m.ranges.empty() || !game::modrules::Answer(m, expect)) { HSM_LOG("host: code challenges off for slot %u (own answer failed)", p.slot); p.challenge.Stop(); return; }
        p.challenge.Sent(m.id, expect, now, gap);
        net_->Send(id, kChanReliable, Encode(m), true);
    }

    void OnModAnswer(uint32_t id, Peer& p, const ModAnswerMsg& a) {
        const ChallengeOutcome o = p.challenge.OnAnswer(a, NowMs(), net_->RoundTripMs(id));
        if (o == ChallengeOutcome::Ok && p.challenge.passes() > 1) return;   // the first pass is logged, then only trouble
        HSM_LOG("host: slot %u: code challenge %u %s%s (%u pass(es), %u failure(s))", p.slot, a.id, ChallengeOutcomeName(o),
                a.status == AnswerStatus::Unable ? " (it could not read its own code)" : "", p.challenge.passes(), p.challenge.fails());
    }

    // Client: the host's code challenge, answered over this DLL as it is mapped (Unable when it cannot be read).
    void AnswerChallenge(const ModChallengeMsg& m) {
        if (!hostPeer_) return;
        ModAnswerMsg a; a.id = m.id;
        if (!game::modrules::Answer(m, a.digest)) { a.status = AnswerStatus::Unable; a.digest = Sha256Digest{}; HSM_LOG("client: code challenge %u: could not read my own code", m.id); }
        net_->Send(hostPeer_, kChanReliable, Encode(a), true);
    }

    void SendModList() {
        modListSent_ = game::modrules::OwnVersion();
        ModListMsg m; m.official = modListOfficial_ = game::modrules::OwnOfficial(); m.report = game::modrules::Own();
        net_->Send(hostPeer_, kChanReliable, Encode(m), true);
        HSM_LOG("client: sent my mod list (%s build): %s", OfficialName(m.official), ReportLogLine(m.report).c_str());
    }

    void OnSessionMods(const SessionModsMsg& m) {
        sessionModsSeen_ = true;
        if (m.entries == sessionMods_.entries && m.truncated == sessionMods_.truncated) return;
        sessionMods_ = m;
        std::string names;
        for (const SessionModEntry& e : m.entries) {
            if (e.item.kind == ModKind::Ue4ssStock) continue;
            if (!names.empty()) names += ", ";
            names += e.item.name;
        }
        HSM_LOG("client: session mods (%zu): %s%s", m.entries.size(), names.empty() ? "none" : names.c_str(), m.truncated ? " (cut)" : "");
    }

    void BecomeHost() {
        roster_.ReserveHostSlot(!localFighter_);
        roster_.Clear();
        if (localFighter_) roster_.Add(kHostKey, MyName());
        director_ = HostDirector{}; if (localFighter_) director_.OnJoin(0, NowMs());
        director_.OnLevel(InFightLevel(), NowMs(), 0);
        hostExport_.clear(); ShareHostLoadout();
        // The sync mode: the lobby's pick, from the next map on (OnOpenLevel). A host taking over mid-fight (a migration)
        // keeps the level's mode until the map is opened again.
        if (!InFightLevel()) SetSyncMode(WantedSyncMode());
        nextSync_ = syncMode_;              // what MatchInfo announces until the next travel picks again
        if (localFighter_) HSM_LOG("host: hosting as slot 0 (up to %d fighters), %s", kMaxPlayers, SyncName(syncMode_));
        else HSM_LOG("server: no local fighter, slot 0 reserved (up to %d clients), %s", kMaxPlayers, SyncName(syncMode_));
        if (!localFighter_ && !serverReadyLogged_) { serverReadyLogged_ = true; HSM_LOG("hsm: server ready"); }
        StartOwner();
    }

    // The script VM hook: Blueprint-to-Blueprint calls (hits, damage) never reach ProcessEvent; this hooks the VM's executor.
    // UE4SS hooks the same function and patches it with the game running, so while UE4SS is on its way this hook waits
    // for UE4SS's (session/hsm_hook_order.h: hooked first, HSMMod crashed 0.7 to 0.9 s after a late UE4SS loaded). A
    // session that starts gets the hook at once (`now`). Fails closed: on an unverified build the hooks stay inert and the
    // log says why.
    void InstallVmHook(bool now) {
        if (vmHookDone_ || !selfTestOk_) return;
        uint64_t since = 0;
        VmHookWait w;
        w.phase = ue4ss::LoadPhase(&since);
        w.foreignHook = ScriptExecutorForeignHooked();
        w.waitedMs = NowMs() - vmHookAskedAt_;
        w.sinceLoadedMs = uint32_t(std::min<uint64_t>(since, 0xFFFFFFFFull));
        if (!now && !VmHookMayInstall(w)) {
            if (!vmHookWaitLogged_) {
                vmHookWaitLogged_ = true;
                HSM_LOG("session: script VM hook waits for UE4SS's own (UE4SS %s)", w.phase == Ue4ssPhase::Pending ? "is not loaded yet" : "has not hooked yet");
            }
            return;
        }
        // An unknown exe whose script VM moved reads it from reflection once script functions are loaded: until then,
        // ask again on the next tick (or the next session start) instead of giving the hook up.
        if (ScriptVmPending()) return;
        vmHookDone_ = true;
        if (vmHookWaitLogged_)
            HSM_LOG("session: script VM hook goes in after %u ms: %s", w.waitedMs,
                    w.foreignHook ? "UE4SS's hook is in" : now ? "a session is starting" : "UE4SS did not hook in time");
        const bool vmHook = InstallScriptHook();
        HSM_LOG("session: script VM hook %s", vmHook ? "installed" : "unavailable");
        // Swapped-out armour outlives the paint tasks that read it (T5), in single player too; paint_defer=0 turns it off.
        if (vmHook && cfg_.paintDefer) game::InstallPaintDefer();
        else if (!cfg_.paintDefer) HSM_LOG("session: armour paint guard off (paint_defer=0)");
        // The map's Blueprint random numbers agree across a session (the seed comes with each travel); inert until one is set.
        game::shareddice::Install();
    }
    bool VmHookReady() { InstallVmHook(true); return ScriptHookActive(); }

    // Owner sync is the only sync mode and it needs the script VM hook (claims, the stock flow guard). Without it no
    // session starts: the host leaves its lobby / closes the transport, a joiner leaves the host's.
    bool ScriptHookMissing() {
        if (VmHookReady()) return false;
        HSM_LOG("session: the script VM hook is unavailable; multiplayer needs it (host sync was removed in 0.8.0), leaving the session");
        const char* msg = "Multiplayer cannot start: this game build is not supported by HSMMod (script VM hook unavailable). Update HSMMod.";
        ui::Notify(notices::Id::ScriptHookMissing);
        notice_ = msg;
        const bool fight = InFightLevel();
        EndMigrationOnLeave("no script VM hook");
        welcomed_ = false;
        if (steamMode()) lobby_.Leave();
        ResetNetwork("no script VM hook");
        if (fight) game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
        return true;
    }

    // Owner sync on this machine: a fresh stream clock, and the claims hooks with what they need to know of the session.
    void StartOwner() {
        InstallVmHook(true);   // the parts below ask once whether the hook is in
        streams_.Start(game::SteadyNowMs());
        standIns_.SetPlayout(cfg_.playoutQuantile, cfg_.playoutMarginMs, cfg_.standinLeadMs, cfg_.playoutRateSlew);   // rev 42 (Phase 2)
        frameFloor_ = sync::FrameFloor(cfg_.minFps);
        standIns_.SetRttOf([this](uint8_t e) { return RttToOwner(e); });
        claims_.SetClaimCheck(cfg_.claimCheck);
        claims_.SetBlowSpeedCap(cfg_.blowSpeedCap);
        inputBatch_.Clear();
        for (sync::InputTimeline& t : timelines_) t.Clear();
        streams_.SetEpochOf([this](uint8_t e) { return leases_.Epoch(e); });   // rev 32: hand-off leases
        streams_.SetWeaponIdOf([this](UObject* a) { return game::hands::g_weaponPropId ? props_.IdOf(a) : uint64_t(0); });   // rev 52
        GuardStockFlow();
        GuardFence();
        game::cryptscoop::SetModFighterTest([this](const UObject* o) { return IsModFighter(o); });
        game::cryptscoop::InstallScripts();   // the shared Crypts keeps its rooms and its remote players (inert elsewhere)
        game::Claims::Env env;
        env.ownedEntity = [this](const UObject* w) { return OwnedEntityOf(w); };
        env.checkBody = [this](uint8_t e, game::ReplayBody& b, double now) { return CheckReplayBody(e, b, now); };
        env.ownedActor = [this](uint8_t e) { return OwnedActorOf(e); };
        env.send = [this](const combat::HitClaim& c0) {
            if (HostPhysics() && !IsHost()) return;   // host physics: every blow is the host's own
            HitClaimMsg m{c0};
            auto& c = m.claim;
            c.victimLife = LifeOf(c.victim);
            if (IsHost()) RouteHostClaim(kHostSlot, c, game::SteadyNowMs());
            else if (net_ && hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                MeshCopy(MsgType::HitClaim, c.victim, bytes, true);   // to the victim's owner
                if (cfg_.combatCopies) {   // rev 42: once more unreliably, so a lost packet waits for no resend (dropped by id)
                    net_->Send(hostPeer_, kChanUnreliable, bytes, false);
                    MeshCopy(MsgType::HitClaim, c.victim, bytes, false);
                }
                if (meshOn_ && !meshPeers_.Peers().empty()) MeshCopy(MsgType::HitFx, c.victim, Encode(HitFxMsg{c}), true);
            }
        };
        env.allowed = [this](uint8_t attacker, uint8_t victim) {
            return CombatEnabled() &&
                   HitAllowed(true, KnownTeam(attacker), KnownTeam(victim), IsHost() ? match_.config().friendlyFire : info_.friendlyFire);
        };
        env.prop = [this](UObject* actor, game::ObjectSync::Touch& out) { return props_.PropOf(actor, out); };
        env.propActor = [this](uint64_t id) { return props_.ActorOf(id); };
        env.myEntity = [this]() { return IsHost() ? HostEntity() : world_.myEntity(); };
        env.sendRemote = [this](const sync::RemoteWriteMsg& m) { SendRemote(m); };
        env.armorGate = cfg_.stuckArmorGate;
        if (!claims_.Start(adapter_, standIns_, streams_, std::move(env)))
            HSM_LOG("session: WARNING owner sync without the script VM hook: blows between this machine and stand-ins do nothing");
        claims_.SetAudit(cfg_.helpImprove);
        // Blood and wounds on fighters simulated here, shown on every other machine's stand-in of them.
        game::FxSync::Env fenv;
        fenv.ownedEntity = [this](const UObject* w) { return OwnedEntityOf(w); };
        fenv.ownedActor = [this](uint8_t e) { return OwnedActorOf(e); };
        fenv.gearChanged = [this](uint8_t e) { RetintEntity(e); };
        fenv.stripOff = [this] { return steamMode() && StripOffHere(lobby_.InLobby(), lobby_.Progression(), lobby_.config().stripOff); };   // #1931
        fenv.biteOff = [this] { return steamMode() && BiteOffHere(lobby_.InLobby(), lobby_.Progression(), lobby_.config().biteOff); };
        fenv.playerFighter = [this](const UObject* w) { const uint8_t e = OwnedEntityOf(w); return e != 0 && !bots_.count(e); };   // the Biting row: players only
        fenv.spawnMissingArmor = cfg_.armorOnSpawn;   // [mod] armor_on_spawn (#4237)
        fenv.noteSpawn = [this] { props_.NoteSpawn(); };   // armour came off: the loose piece is looked for now, not at the next census
        fenv.send = [this](const combat::PaintFxMsg& m) {
            if (!net_) return;
            if (IsHost() && combat::IsStripRequest(m)) {   // to the fallen fighter's owner only
                if (std::optional<uint32_t> to = PeerOfSlot(OwnerSlotOf(m.entity, leases_.holders()))) net_->Send(*to, kChanReliable, Encode(m), true);
            } else if (IsHost()) net_->Broadcast(kChanReliable, Encode(m), true);
            else if (hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                if (!combat::IsStripRequest(m)) MeshCopy(MsgType::PaintFx, 0, bytes, true);   // a strip request goes through the host
            }
        };
        fx_.Start(adapter_, standIns_, std::move(fenv));
        // Weapons drawn and sheathed by fighters simulated here, matched by every other machine's stand-in of them.
        game::EquipSync::Env eenv;
        eenv.send = [this](const combat::EquipStateMsg& m) {
            if (!net_) return;
            if (IsHost()) net_->Broadcast(kChanReliable, Encode(m), true);
            else if (hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                MeshCopy(MsgType::Equip, 0, bytes, true);
            }
        };
        eenv.gearChanged = [this](uint8_t e) { RetintEntity(e); };
        equip_.Start(adapter_, standIns_, std::move(eenv));
        game::Severs::Env sev;
        sev.ownedEntity = [this](const UObject* w) { return OwnedEntityOf(w); };
        sev.checkBody = [this](uint8_t e, game::ReplayBody& b, double now) { return CheckReplayBody(e, b, now); };
        sev.ownedActor = [this](uint8_t e) { return OwnedActorOf(e); };
        sev.sendSever = [this](const combat::SeverClaim& c0) {
            combat::SeverClaimMsg m{c0};
            auto& c = m.claim;
            c.victimLife = LifeOf(c.victim);
            if (IsHost()) RouteHostSever(kHostSlot, c, game::SteadyNowMs());
            else if (net_ && hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                MeshCopy(MsgType::SeverClaim, c.victim, bytes, true);
            }
        };
        sev.sendNotice = [this](const combat::SeverClaim& c0) {
            combat::SeverNoticeMsg m{c0};
            auto& c = m.claim;
            c.victimLife = LifeOf(c.victim);
            if (IsHost()) RouteHostNotice(kHostSlot, c);
            else if (net_ && hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                MeshCopy(MsgType::SeverNotice, c.victim, bytes, true);
            }
        };
        sev.sendStuck = [this](const combat::StuckBladeMsg& m) {
            if (IsHost()) RouteHostStuck(kHostSlot, m);
            else if (net_ && hostPeer_) {
                const auto bytes = Encode(m);
                net_->Send(hostPeer_, kChanReliable, bytes, true);
                MeshCopy(MsgType::StuckBlade, m.victim, bytes, true);
            }
        };
        sev.allowed = [this](uint8_t attacker, uint8_t victim) {
            return CombatEnabled() && HitAllowed(true, KnownTeam(attacker), KnownTeam(victim), IsHost() ? match_.config().friendlyFire : info_.friendlyFire);
        };
        sev.nativeShown = [this](uint8_t e, uint8_t part) { gore_.NoteNativeSever(e, part); };
        sev.nativeLost = [this](uint8_t e, uint8_t part) { gore_.NoteNativeLost(e, part); };
        severs_.Start(adapter_, standIns_, streams_, std::move(sev));
        game::StandInGore::Env gore;
        gore.standInActor = [this](uint8_t e) { return standIns_.ActorOf(e); };
        gore_.Start(adapter_, std::move(gore));
        standIns_.SetDeadBones([this](uint8_t e) { return gore_.DeadBones(e); });
        standIns_.SetHeldWeapons([this](uint8_t e) { return severs_.HeldWeapons(e); });   // its blades held in my fighter
        standIns_.SetHeldBones([this](uint8_t e) { return grabs_.HeldBones(e); });        // its bones held by my fighter's grab
        standIns_.SetStuckBones([this](uint8_t e) { return severs_.StuckBones(e); });      // its bones my blades are stuck in
        standIns_.SetGrabNoSnap(cfg_.grabDrag);
        adapter_.SetLean(cfg_.driveLean);
        hostDelay_.Configure(cfg_.hostInputDelay);
        game::GrabSync::Env genv;
        genv.standInEntity = [this](const UObject* w) { return standIns_.EntityOf(w); };
        genv.standInActor = [this](uint8_t e) { return standIns_.ActorOf(e); };
        genv.dead = [this](uint8_t e) { const VitalsMsg* v = standIns_.Vitals(e); return v && (v->flags & 1); };
        genv.grappler = [this](uint8_t e) { return EntityHasGrappler(e); };
        genv.down = [this](uint8_t e) { const VitalsMsg* v = standIns_.Vitals(e); return v && ((v->flags & 7) || v->health <= 0.f); };
        genv.send = [this](const std::vector<uint8_t>& b, bool reliable) {
            const uint8_t chan = reliable ? kChanReliable : kChanUnreliable;
            if (!net_) return;
            if (IsHost()) net_->Broadcast(chan, b, reliable);
            else if (hostPeer_) { net_->Send(hostPeer_, chan, b, reliable); MeshCopy(MsgType::GrabState, 0, b, reliable); }
        };
        genv.drag = cfg_.grabDrag;
        genv.sendBreak = [this](uint8_t held, uint8_t grabber, uint8_t hand) {
            sync::RemoteWriteMsg m;
            m.kind = sync::RemoteKind::GrabBreak; m.from = held; m.target = grabber; m.bone = hand; m.seq = ++remoteSeq_;
            SendRemote(m);
        };
        grabs_.Start(adapter_, std::move(genv));
        game::ObjectSync::Env penv;
        penv.host = IsHost();
        penv.mySlot = [this] { return IsHost() ? kHostSlot : mySlot_; };
        penv.ownedEntity = [this](const UObject* w) { return OwnedEntityOf(w); };
        penv.send = [this](const std::vector<uint8_t>& b, bool reliable) {
            if (!net_) return;
            const auto chan = reliable ? kChanReliable : kChanUnreliable;
            if (IsHost()) net_->Broadcast(chan, b, reliable);
            else if (hostPeer_) {
                net_->Send(hostPeer_, chan, b, reliable);
                MsgType t;
                // States and events also go straight to the mesh peers; leases and announces stay with the host.
                if (PeekType(b.data(), b.size(), t) && (t == MsgType::BodyState || t == MsgType::ObjectEvent)) MeshCopy(t, 0, b, reliable);
            }
        };
        // Stand-in hands matched to their owners' poses (pickups, leftover weapons): Equip's view of each hand, gore's cut-off hands.
        penv.equipToken = [this](uint8_t e, int hand, uint8_t& token) { return equip_.OwnerToken(e, hand, token); };
        penv.mayBeDraw = [this](uint8_t e, uint32_t cls) { return equip_.MayBeDraw(e, cls); };
        penv.mayBeSheathe = [this](uint8_t e, int hand) { return equip_.MayBeSheathe(e, hand); };
        penv.deadBones = [this](uint8_t e) { return gore_.DeadBones(e); };
        penv.handsChanged = [this](uint8_t e) { equip_.Replan(e); RetintEntity(e); };   // a pickup or drop on a stand-in
        // Level props: the host censuses a fight level from its first tick in it; a client matches once its level gate is open.
        penv.syncStructures = cfg_.syncStructures;
        penv.structureFollowBroken = cfg_.structureFollowBroken;
        penv.structureShareHeld = cfg_.structureShareHeld;
        penv.structureFollowMoving = cfg_.structureFollowMoving;
        penv.censusSnapshot = cfg_.propCensusSnapshot;
        penv.structureRestLock = cfg_.structureRestLock;
        penv.structureBridgesFollow = cfg_.structureBridgesFollow;
        penv.structureGameBreak = cfg_.structureGameBreak;
        penv.levelWeaponsSync = cfg_.levelWeaponsSync;
        penv.travel = [this] { return travelSeq_; };
        penv.cryptsLoot = [this] {
            return game::cryptscoop::Armed() || game::cryptslayout::CoopArmed() || game::cryptslayout::CoopLive() || info_.gear == uint8_t(Gear::Crypts);
        };
        penv.fightLevel = [this] { return FighterLevel() && (IsHost() || levelGate_.Open()); };
        penv.roomsToBuild = [this] {
            return !IsHost() && game::cryptslayout::CoopLive() && (cryptRooms_.Known() == 0 || cryptBuilt_.Prefix() < cryptRooms_.Known());
        };
        const bool hostNow = penv.host;
        props_.Start(adapter_, standIns_, std::move(penv));
        // The new host after a migration: the objects the old host announced (every machine heard them) keep their ids.
        if (hostNow && !migrateObjects_.empty()) { props_.AdoptKnown(migrateObjects_); migrateObjects_.clear(); }
    }

    // Owner sync: the game's single-player win/lose flow must not run in a session match. "Event Lose Match" on a
    // player fighter (ours, every stand-in and every mod-spawned fighter have Player set) starts the give-up countdown
    // that ends in UI_Lose, which pauses the game and leads to "return to tavern / another fight" (build 26568321:
    // Event_Lose_Match, Willie_BP.cpp:16134-16224; it is a DoOnce per Willie, so one ring-out is one call, and Death
    // (:14124-14210) sets DED before it calls it, which is why RingOut's IsDead test drops that second entry);
    // "Force Finish Match" opens UI_NextFIght; "Call Minus Enemy" (:12334, also a DoOnce) counts a dead non-player down
    // to the stock win screen and sets "Match Won (Player)" (TickStockFlags mirrors that flag). The session's match
    // referee decides instead. Non-player fighters (host bots) still run Event Lose Match for its "Give Up" /
    // AI "My Give Up" state (Give Up for all but zombies, Skeletron and sleepers; zombies get the AI flag only); its
    // Call Minus Enemy is blocked. Dying (:14428) and Death also reach HS Game Mode.Minus Enemy directly (:14476, :12347),
    // past this hook. Since build 26737211 Minus Enemy's win is "Win Match" (BP_HalfSwordGameMode.cpp:118), which
    // BP_GameManager's ReceiveTick also calls every 2 s in Game Mode 1 once no fighter off Team Int 1 is standing
    // (BP_GameManager.cpp:342-383): it would set Match Won and Match Won (Player) in a Duel's round gap, where
    // TickStockFlags leaves them as the game has them. Blocking it stops every route at one place; TickStockFlags stays.
    // Active only while stockFlowGuard_ (owner sync, in a match level, joined); host sync never registers it.
    static constexpr const char* kStockFlowOwner = "stockflow";
    void GuardStockFlow() {
        ClearScriptHooks(kStockFlowOwner);
        auto block = [this](const char* what) {
            return [this, what](ScriptCall& c) {
                if (!stockFlowGuard_) return false;
                // The stock loss event can set Give Up after our entry hook, then call Minus Enemy before the next scan.
                if (progression_ && std::strcmp(what, "Call Minus Enemy") == 0) NoteBotLoseMatch(c.self(), true);
                if (std::strcmp(what, "Event Lose Match") == 0) {
                    bool player = false;
                    if (!GetBool(c.self(), "Player", player) || !player) { NoteBotLoseMatch(c.self()); return false; }
                    RingOut(c.self(), winByWillie_ == c.self() ? "a lose volume or the Win by rule" : "a lose volume");   // the Pit, Yard and Slums volumes, the fence bags; WinByTick's first blood / knockdown
                }
                if (++stockFlowBlocked_ % 50 == 1) HSM_LOG("session: blocked stock \"%s\" during an owner-sync match (%u so far)", what, stockFlowBlocked_);
                return true;
            };
        };
        // Literal names, one call each: tools/check_reflection.py verifies HookScript names against the game.
        int n = HookScript(kStockFlowOwner, "Willie_BP_C", "Event Lose Match", block("Event Lose Match"));
        n += HookScript(kStockFlowOwner, "Willie_BP_C", "Force Finish Match", block("Force Finish Match"));
        n += HookScript(kStockFlowOwner, "Willie_BP_C", "Call Minus Enemy", block("Call Minus Enemy"));
        HSM_LOG("session: stock win/lose flow guard %s (%d function(s) hooked now)", ScriptHookActive() ? "on" : "NOT ACTIVE (no script VM hook)", n);
    }

    // The Fenced-ring scenario's fence (#706): the scenario sets "Current Lose Condition" 3 before the travel, but on
    // every level load BP_LevelManager_C::Clean_Up_and_Spawn_Actors (Free Mode on) resets Combat Mode and Lose
    // Condition ~2.5 s after OnLevelLoaded's re-assert, then destroys the BP_Fence_Bags unless the condition is 3 at
    // that moment. The wipe sits ahead of Spawn Combatants in the same pass, so a post hook on that function re-sets
    // the 3 after the wipe and before the fence check. Registered with the stock flow guard (owner sync; the level's
    // Blueprint classes resolve at each level load) and inert unless fenceFight_ — only the loaded fight's own travel
    // settings carry lose condition 3 — and fence_fix is on. Play Mode is left alone: ten other systems key off it.
    static constexpr const char* kFenceOwner = "fence";
    void GuardFence() {
        ClearScriptHooks(kFenceOwner);
        if (!cfg_.fenceFix) return;
        // Literal names: tools/check_reflection.py verifies HookScript names against the game.
        int n = HookScript(kFenceOwner, "BP_LevelManager_C", "Spawn Combatants", nullptr, [this](ScriptCall&) {
            if (!cfg_.fenceFix || !fenceFight_) return;
            if (adapter_.KeepFenceLoseCondition() && !fenceLogged_) {
                fenceLogged_ = true;
                HSM_LOG("scenario: lose condition 3 re-set after the level manager (fence kept)");
            }
            // The map's script builds the fence only at Play Mode 0, and a session fight runs at Play Mode 1, so there is
            // none yet: build the one the script would (pre24 tester feedback; every machine builds its own, the ring-out
            // is each machine's own body's, RingOut).
            if (!adapter_.FenceBagsExist()) {
                FencePlacement f;
                if (!FencePlacementFor(currentLevel_, f)) { HSM_LOG("scenario: fenced ring on %s, which has no fence placement", currentLevel_.c_str()); return; }
                UObject* fence = adapter_.SpawnFenceBags({f.x, f.y, f.z}, f.radius);
                HSM_LOG("scenario: fence %s at (%.0f, %.0f, %.0f) radius %.0f (%d bags, a ring-out past %.0f cm from its centre)",
                        fence ? "built" : "FAILED to build", f.x, f.y, f.z, f.radius, FenceBagsFor(f.radius), f.radius * kFenceSphereScale);
            }
        });
        HSM_LOG("session: fenced-ring guard %s (%d function(s) hooked now)", ScriptHookActive() ? "on" : "NOT ACTIVE (no script VM hook)", n);
    }

    // A ring-out (sync audit items 35, 41): a level's lose volume (Pit, Yard, Slums, the fence bags: Event Lose Match;
    // Cutting: UI_Lose) touched by a player fighter simulated here. Only that machine reports it: a stand-in's touch is
    // still blocked and dropped, so one ring-out is one report. It ends the fight the way G does: a give-up whose death
    // credits the last attacker (Progression co-op: the fight is lost; bot formats: the fighter dies).
    void RingOut(UObject* w, const char* how) {
        const uint8_t e = OwnedEntityOf(w);
        if (!stockFlowGuard_ || !e || bots_.count(e)) return;
        const uint32_t now = NowMs();
        if (adapter_.IsDead(w) || !EntityAlive(e) || (ringOutAt_.count(e) && now - ringOutAt_[e] < kRingOutEveryMs)) return;
        const MatchInfo mi = Extrapolate(info_, infoAt_, now);
        const bool fought = mi.phase == uint8_t(MatchPhase::Live) || mi.phase == uint8_t(MatchPhase::SuddenDeath);
        if (!fought || (IsRoundFormat(Format(mi.format)) && InRoundGap(mi))) return;
        ringOutAt_[e] = now;
        const bool coop = oneFight_ && mi.format == uint8_t(Format::PlayersVsBots);
        HSM_LOG("match: #%u rang out (%s)%s", e, how, coop ? ": the fight is lost" : "");
        if (!IsBotFormat(Format(mi.format)) || coop) {
            if (IsHost()) HandleGiveUp(e, now);
            else if (hostPeer_) { GiveUpMsg g; g.entity = e; net_->Send(hostPeer_, kChanReliable, Encode(g), true); }
        }
        if (!coop) adapter_.TriggerDeath(w);   // the normal death path credits the attacker
    }
    // The entity of a fighter this machine simulates (owner sync): its own fighter, and on the host its bots.
    // Host physics: on the host every session fighter (its clients' too), on a client none. A hand-off: the fighters this
    // machine holds too; my own not while another machine holds it (a client holding nothing then).
    uint8_t OwnedEntityOf(const UObject* w) {
        if (!w) return 0;
        if (!IsHost() && (HostPhysics() || MyFighterHanded() || ownLeased_)) return 0;
        if (w == myWillie_.load()) return MyFighterHanded() || ownLeased_ ? 0 : MyEntity();
        if (IsHost())
            for (auto& [e, ref] : bots_) if (ref.obj == w && adapter_.StillValid(ref.obj, ref.index)) return e;
        if (IsHost() && (HostPhysics() || leases_.Any()))
            for (uint8_t slot = 1; slot < kMaxFighters; ++slot)
                if (const ActorRef& a = fighters_[slot].actor; a.obj == w && HostDrives(Roster::EntityForSlot(slot)) &&
                    (HostPhysics() || taken_[Roster::EntityForSlot(slot)]) && adapter_.StillValid(a.obj, a.index))
                    return Roster::EntityForSlot(slot);
        if (!IsHost() && leases_.Any())
            for (auto& [e, ref] : puppets_) if (ref.obj == w && HeldHere(e) && taken_[e] && adapter_.StillValid(ref.obj, ref.index)) return e;
        return 0;
    }
    // My own fighter as an (object, index) pair, so a level change that frees it (the menu after a fight) is seen as stale
    // instead of read through (public #43: a StuckBlade right after the load reached ObjectIndex on the old world's Willie).
    void SetMyWillie(UObject* w) {
        if (!w && myWillie_.load()) capture_.ReleaseControls(false);   // SendInputs still runs while there is no pawn to send releases
        myWillie_.store(w);
        myWillieIndex_.store(w ? ue::ObjectIndex(w) : -1);   // w is the engine's current pawn, read this frame
    }
    // The player's own fighter is the game's, built from this machine's save before the mod sees it, and under owner sync
    // it is the body that is simulated: CopyPassport only builds the fighters the mod spawns, so pre20 left it at the
    // save's build (a Free Mode Weight 2.0 still lifted a 0.5 one, not the other way round). Once per body and build.
    // The game mode's "Match Won" and "Player DED" follow the referee's match state, for every format (StockFlagsFor,
    // match/hsm_match_won.h): the game's own give-up (the kneel on G, the dropped weapon, the voice lines) keys on them, and
    // they were left as the first match left them. Read with the clocks run on, as GiveUpTick does, so the key and the
    // flags agree on where a break ends.
    void TickStockFlags() {
        if (!stockFlowGuard_ || !(lastGameMode_ && ObjectAt(lastGameModeIndex_) == lastGameMode_ && adapter_.World() == lastGameMode_)) return;
        UObject* own = adapter_.PlayerWillie(0);
        const bool alive = own && !adapter_.IsDead(own) && !ownDeadPending_ && EntityAlive(MyEntity());
        const MatchInfo mi = Extrapolate(info_, infoAt_, NowMs());
        const StockMatchFlags want = StockFlagsFor(mi, alive, oneFight_);
        bool now = false;
        if (want.matchWon != MatchWonFlag::Leave) {
            const bool set = want.matchWon == MatchWonFlag::Set;
            if (GetBool(lastGameMode_, "Match Won", now) && now != set) {
                SetBool(lastGameMode_, "Match Won", set);
                HSM_LOG("session: game mode Match Won %d -> %d (%s, format %u) (%u)", int(now), int(set),
                        set ? (CoopFightWon(mi, oneFight_) ? "fight won, waiting for G" : "break between waves") : "round or wave being fought",
                        unsigned(mi.format), ++wonSet_);
            }
        }
        if (want.clearPlayerDed && GetBool(lastGameMode_, "Player DED", now) && now) {
            SetBool(lastGameMode_, "Player DED", false);
            HSM_LOG("session: the game mode still had Player DED set with my fighter alive; cleared (%u)", ++dedCleared_);
            respawnInput_.Extra(NowMs());   // #3490: the game's death flow ran on it after the respawn's restore; restore once more
        }
    }
    // Under host physics the fighters of the guests are real here, and here's the only place their classes can run.
    struct GuestClass { game::Adapter::ClassTracks tracks; std::optional<ClassSheet> sheet; uint32_t readAt = 0; bool read = false; std::string logged; double loggedSpeed = 1.0; };
    std::array<GuestClass, kMaxFighters> guestClasses_{};
    uint32_t nextGuestStats_ = 0;
    // What a player reports as their class, cut to the longest a class can be: it's untrusted.
    std::string MemberSheet(uint64_t id) const { return steam::MemberData(lobby_.id(), id, "hsm_sheet").substr(0, kMaxClassValue + 1); }
    std::string ReportedSheet(uint8_t e) {
        for (const game::LobbyMember& m : lobby_.members()) {
            uint8_t slot = 0xFF;
            if (IsHost()) { for (const RosterMember& r : roster_.members()) if (r.key == m.id) slot = uint8_t(r.slot); }
            else slot = m.id == hostSteam_ ? kHostSlot : meshPeers_.SlotOfSteam(m.id);
            if (slot != 0xFF && Roster::EntityForSlot(slot) == e) return MemberSheet(m.id);
        }
        return {};
    }
    // Tag's Tagger speed row (#1408): the run and walk bonus of whoever is "it", 1.0 for everyone else and in every other format. The machine
    // that simulates the body applies it (ClassStatsTick for my own fighter, GuestClassTick for a guest's under host physics), from the row
    // and from who is "it" now: the host's own state, a client's from the MatchInfo. The bonus rides the class stats, so it goes off the
    // moment the fuse is passed on and never compounds with a class.
    double TaggerSpeedOf(uint8_t entity) const {
        if (!cfg_.taggerSpeed || entity == 0) return 1.0;
        if (IsHost()) return TaggerSpeedMultiplier(match_.config().format, tag_.active() ? tag_.it() : uint8_t(0), entity, match_.config().taggerSpeedPct);
        if (!IsTag(Format(info_.format)) || info_.tagIt != entity) return 1.0;   // the row is read from the lobby only for "it"
        return TaggerSpeedMultiplier(Format(info_.format), info_.tagIt, entity, lobby_.config().taggerSpeedPct);
    }
    double loggedTagSpeed_ = 1.0;
    // Chaos's stats for a fighter this round (#2151; match/hsm_chaos_stats.h): the host's own state, a client's from the MatchInfo. Every
    // machine works out the same sheet, and the one that simulates the body applies it in place of a picked class (ClassStatsTick for my own
    // fighter, GuestClassTick for a guest's under host physics). Unverified in game.
    std::optional<ClassSheet> ChaosSheetOf(uint8_t entity) const {
        if (IsHost()) return ChaosClassFor(match_.config().format, match_.phase(), RoleIdOf(entity), entity, uint32_t(match_.round()));
        uint8_t role = kRoleFighter;
        for (const FighterEntry& f : info_.fighters) if (f.entity == entity) role = f.role;
        return ChaosClassFor(Format(info_.format), MatchPhase(info_.phase), role, entity, info_.round);
    }
    std::string chaosStatsShown_;
    void ChaosStatsNotice() {                             // tells the player what the round dealt them, once per deal
        const std::optional<ClassSheet> chaos = ChaosSheetOf(MyEntity());
        const std::string line = chaos ? ChaosStatsLine(*chaos) : std::string();
        if (line == chaosStatsShown_) return;
        chaosStatsShown_ = line;
        if (line.empty()) return;
        HSM_LOG("chaos: my stats this round: %s", line.c_str());
        ui::Notify(notices::ChaosStats(line));
    }
    void GuestClassTick() {
        if (!IsHost() || !HostPhysics()) return;
        const bool classes = lobby_.InClassesLobby();   // Each guest reports their own sheet. ClassesOff() is about the host.
        const bool tagging = cfg_.taggerSpeed && IsTag(match_.config().format);
        const bool chaosOn = IsChaos(match_.config().format) && match_.phase() != MatchPhase::Idle;   // Chaos (#2151): the round's own stats for every guest
        if (!classes && !tagging && !chaosOn) return;
        const uint32_t now = NowMs();
        const bool statsDue = DueAt(now, nextGuestStats_);
        if (statsDue) nextGuestStats_ = now + 100;
        for (uint8_t slot = 1; slot < kMaxFighters; ++slot) {
            const uint8_t e = Roster::EntityForSlot(slot);
            UObject* const w = EntityActor(e);
            if (!w) continue;
            GuestClass& g = guestClasses_[slot];
            if (!classes) g.sheet.reset();
            else if (!g.read || now - g.readAt >= 1000) {
                g.read = true; g.readAt = now;
                g.sheet = GuestClassOnHost(ReportedSheet(e), true, UnrestrictedHere(), PowerLimitHere());
            }
            const std::optional<ClassSheet> chaos = ChaosSheetOf(e);   // Chaos: in place of the guest's own class
            const bool own = g.sheet && !chaos;
            if (own && g.sheet->noPain) adapter_.ClearPain(w);
            if (own && g.sheet->noDislocation) adapter_.HoldNoDislocation(w);
            const double speed = tagging ? TaggerSpeedOf(e) : 1.0;
            if (!statsDue || (!own && !chaos && !g.tracks.who && speed == 1.0)) continue;
            g.tracks.lightenHeld = true;
            adapter_.ApplyClassStats(w, ClassWithSpeed(chaos ? *chaos : own ? *g.sheet : ClassSheet{}, speed), g.tracks);
            if (speed != g.loggedSpeed) {
                g.loggedSpeed = speed;
                HSM_LOG("tag: host physics: entity %u runs and walks x%.2f%s", unsigned(e), speed, speed == 1.0 ? " (not it)" : " (it)");
            }
            if (own) adapter_.ApplyClassWeight(w, adapter_.BuildOn() ? adapter_.ForcedBuild() : kDefaultWeight, *g.sheet, g.tracks);
            if (!classes && !chaos) continue;
            const std::string line = (chaos ? "chaos (" + ChaosStatsLine(*chaos) + ")" : own ? ClassSummary(*g.sheet) : std::string("plain")) + " on " + ObjectName(w);
            if (line != g.logged) { g.logged = line; HSM_LOG("classes: host physics: e%u's class: %s", e, line.c_str()); }
        }
    }
    // Every player's class as everyone sees it, from what each one reports, which is held to the rules here. Once a second: the game sets the
    // look again at each spawn and reset. Bots have no class. A sheet that isn't here yet or breaks the rules shows nothing: no class to go by.
    std::array<std::string, kMaxWillies + 1> classTags_{}, classLookLogged_{};
    uint32_t nextClassLook_ = 0;
    void ClassLookTick() {
        const uint32_t now = NowMs();
        if (!DueAt(now, nextClassLook_)) return;
        nextClassLook_ = now + 1000;
        classTags_ = {};
        if (!MatchLevel() || !lobby_.InClassesLobby() || (!cfg_.classTags && !cfg_.classLook)) return;
        const uint64_t hostPlayer = IsHost() ? steam::MySteamId() : hostSteam_;
        for (const FighterEntry& f : info_.fighters) {
            if (!f.steamId || f.entity == 0 || f.entity > kMaxWillies) continue;
            const auto member = std::find_if(lobby_.members().begin(), lobby_.members().end(), [&](const game::LobbyMember& m) { return m.id == f.steamId; });
            if (member == lobby_.members().end()) continue;
            const std::optional<ClassSheet> sheet = GuestClassOnHost(MemberSheet(member->id), true, lobby_.InUnrestrictedLobby(), PowerLimitHere());
            if (!sheet) continue;
            const std::string tag = ClassTagLine(ClassNameFromPeer(DecodeCard(member->name, member->card).build, *sheet), *sheet);
            classTags_[f.entity] = tag;
            UObject* const w = IsHost() ? EntityActor(f.entity) : ClientActor(f.entity);
            if (!cfg_.classLook || !w || !ClassLookApplies(adapter_.BuildOn(), RoleOf(f.entity).weight >= 0.0, adapter_.IsZombieBody(w))) continue;
            const double muscles = ClassLookMuscles(*sheet, !HostPhysics() || f.steamId == hostPlayer);
            if (!adapter_.SetMusclesLook(w, muscles)) continue;
            const std::string line = tag + " on " + ObjectName(w);
            if (line != classLookLogged_[f.entity]) { classLookLogged_[f.entity] = line; HSM_LOG("classes: look: e%u muscles %.2f: %s", f.entity, muscles, line.c_str()); }
        }
    }
    // Whether a fighter's class has Grappler, from what its player reports, which the host holds to the rules. Read once a second: this is asked every step of a hold.
    struct GrapplerSeen { bool has = false; uint32_t readAt = 0; bool read = false; };
    std::array<GrapplerSeen, kMaxWillies + 1> grapplerSeen_{};
    bool EntityHasGrappler(uint8_t e) {
        if (e == 0 || e > kMaxWillies || !lobby_.InClassesLobby() || lobby_.InUnrestrictedLobby()) return false;
        GrapplerSeen& seen = grapplerSeen_[e];
        const uint32_t now = NowMs();
        if (seen.read && now - seen.readAt < 1000) return seen.has;
        seen.read = true; seen.readAt = now; seen.has = false;
        const auto sheet = GuestClassOnHost(ReportedSheet(e), true, false, PowerLimitHere());
        seen.has = sheet && sheet->grappler;
        return seen.has;
    }
    // The picked class on this machine's own fighter, fighting alone or in a Classes lobby.
    game::Adapter::ClassTracks classTracks_;
    uint32_t nextClassStats_ = 0;
    std::string loggedClassStats_;
    bool warnedClassReplica_ = false;
    bool toldClassesOff_ = false;   // #4580: the Classes-off notice, once per lobby
    void ClassStatsTick() {
        const uint32_t now = NowMs();
        if (!ClassRunsOnMyFighter(HostPhysics(), IsHost(), MyFighterHanded())) {
            if (!warnedClassReplica_) {
                warnedClassReplica_ = true;
                HSM_LOG("classes: my fighter is simulated elsewhere (host physics or held): the host applies my class's stats, and they aren't checked here");
                const std::optional<ClassSheet> mine = ResolveClass(cfg_.className, cfg_.classCustom);
                if (lobby_.InClassesLobby() && HostPhysics() && mine && ClassLosesPartsOnGuest(*mine)) ui::Notify(notices::Id::HostPhysicsParts);
            }
            return;
        }
        warnedClassReplica_ = false;
        const std::optional<ClassSheet> picked = ResolveClass(cfg_.className, cfg_.classCustom);
        const std::optional<ClassSheet> chaos = ChaosSheetOf(MyEntity());   // Chaos (#2151): the round's own stats, in place of a picked class
        const bool applies = !chaos && picked && ClassAppliesHere(lobby_.InLobby(), lobby_.InClassesLobby()) &&
                             !ClassesOff() && ClassProblems(*picked, UnrestrictedHere(), PowerLimitHere()).empty();
        UObject* const me = adapter_.PlayerWillie(0);
        if (applies && picked->noPain) adapter_.ClearPain(me);
        if (applies && picked->noDislocation) adapter_.HoldNoDislocation(me);
        if (!DueAt(now, nextClassStats_)) return;
        nextClassStats_ = now + 100;
        const double speed = TaggerSpeedOf(MyEntity());              // Tag: "it" runs and walks faster (the class's own stats stay on top)
        if (!applies && !chaos && !classTracks_.who && speed == 1.0) return;   // nothing was ever changed: the game's fighter, untouched
        if (!me) return;
        classTracks_.lightenHeld = HostPhysics() && IsHost();
        adapter_.ApplyClassStats(me, ClassWithSpeed(chaos ? *chaos : applies ? *picked : ClassSheet{}, speed), classTracks_);
        if (speed != loggedTagSpeed_) {
            loggedTagSpeed_ = speed;
            HSM_LOG("tag: my run and walk x%.2f%s", speed, speed == 1.0 ? " (not it)" : " (I am it)");
        }
        if (applies) {
            adapter_.ApplyClassWeight(me, adapter_.BuildOn() ? adapter_.ForcedBuild() : kDefaultWeight, *picked, classTracks_);   // the lobby's fair build is the base
        }
        const std::string line = (chaos ? "chaos (" + ChaosStatsLine(*chaos) + ")" : std::string(applies ? cfg_.className : "none")) + " on " + ObjectName(me);
        if (line != loggedClassStats_) {
            loggedClassStats_ = line;
            HSM_LOG("classes: applied %s (the game's own: strength %.2f, run %.2f, bone snapping %.2f)", line.c_str(), classTracks_.strength.base, classTracks_.run.base, classTracks_.bones.base);
        }
        // Nothing in the game changes these two, so something else did. HS Enhancer is already refused here: this is for anything else.
        if (BaseStatCheckApplies(lobby_.InClassesLobby(), lobby_.BlockHse()) && classTracks_.strength.seen && classTracks_.run.seen && !ClassBasesFair(classTracks_.strength.base, classTracks_.run.base)) {
            HSM_LOG("rules: leaving the lobby: fighter base stats changed (strength %.3f, run %.3f)", classTracks_.strength.base, classTracks_.run.base);
            const std::string line2 = "Your fighter's base stats aren't the game's, so you left the lobby. Something other than your class changed them.";
            const bool fight = InFightLevel();
            EndMigrationOnLeave("base stats changed");
            welcomed_ = false;
            ui::Notify(notices::Id::LeftBaseStats);
            lobby_.Leave();
            ResetNetwork("base stats changed");
            notice_ = line2;
            if (fight) game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
        }
    }
    void TickOwnBuild() {
        if (!adapter_.BuildOn() || RoleOf(MyEntity()).weight >= 0.0) { ownBuildActor_ = nullptr; return; }   // a role's build was set at the spawn
        UObject* w = MyWillieLive();
        if (!w || (w == ownBuildActor_ && adapter_.ForcedBuild() == ownBuildWeight_)) return;
        ownBuildActor_ = w; ownBuildWeight_ = adapter_.ForcedBuild();
        adapter_.ApplyBuildLive(w);
    }
    UObject* MyWillieLive() {
        UObject* w = myWillie_.load();
        return w && adapter_.StillValid(w, myWillieIndex_.load()) ? w : nullptr;
    }
    // Sever, FX, grab and claim messages mean something only inside the fight this machine is in; before the Welcome, in a
    // menu or the hub they name fighters of a world that is gone or not yet built.
    static bool IsFightMsg(MsgType t) {
        return t == MsgType::HitClaim || t == MsgType::SeverClaim || t == MsgType::SeverNotice || t == MsgType::StuckBlade ||
               t == MsgType::PaintFx || t == MsgType::Equip || t == MsgType::GrabState || t == MsgType::RemoteWrite;
    }
    bool FightMsgsOpen() const { return hsm::FightMsgsOpen(IsHost(), welcomed_, FighterLevel()); }
    game::ReplayBody::State CheckReplayBody(uint8_t e, game::ReplayBody& body, double nowMs) {
        using Body = game::ReplayBody::State;
        const bool returning = ownLeased_ && e == MyEntity() && !MyFighterHanded();
        const bool pending = !HostPhysics() && (returning || (HeldHere(e) && !taken_[e]));
        if (!body.actor && !pending) return Body::Ready;
        if (HostPhysics() || !FightMsgsOpen() || !CombatEnabled()) return Body::Lost;
        if (!IsHost() && e == MyEntity() && ownDeadPending_) return Body::Lost;
        UObject* w = pending ? (returning ? MyWillieLive() : HeldActor(e)) : OwnedActorOf(e);
        if (!w || (pending && standIns_.ActorOf(e) != w)) return Body::Lost;
        if (!body.actor) body = {w, IdentityOf(w), LifeOf(e), leases_.Epoch(e), body.untilMs};
        if (w != body.actor || body.life != LifeOf(e) || body.epoch != leases_.Epoch(e) || std::max(nowMs, game::SteadyNowMs()) >= body.untilMs ||
            !util::CacheEntryCurrent(body.id, w, ObjectAt(body.id.index), [w] { return IdentityOf(w); }) || IsGarbage(w)) return Body::Lost;
        return pending ? Body::Waiting : Body::Ready;
    }
    UObject* OwnedActorOf(uint8_t e) {
        if (!e || (!IsHost() && (HostPhysics() || MyFighterHanded() || ownLeased_))) return nullptr;
        if (e == MyEntity()) return MyFighterHanded() || ownLeased_ ? nullptr : MyWillieLive();
        if (IsHost() && e >= 2 && e <= kMaxFighters && HostDrives(e) && (HostPhysics() || taken_[e])) return EntityActor(e);
        if (!IsHost() && HeldHere(e) && taken_[e]) return ClientActor(e);
        return IsHost() && e >= kFirstBotEntity ? EntityActor(e) : nullptr;
    }

    // ------------------------------------------------------------------ host physics (0.9.0)
    // One simulation: the host's. Every client's fighter is a real Willie on the host, played from that client's input
    // through the Willie's own input events (Adapter::BindInputs); no machine but the host streams anything. On a client
    // every fighter, its own included, is a replica of the host's (StandIns::SetReplica). The mode is fixed per level: the
    // host's pick at the travel (OnOpenLevel), sent in MatchInfo ahead of the Travel; a joiner takes the Welcome's.
    bool HostPhysics() const { return syncMode_ == SyncMode::Host; }
    // Hand-off (sync/hsm_handoff.h): under owner sync the machine whose fighter grabbed or stabbed another fighter holds
    // that one too while they are coupled. MySlot: this machine's roster slot (kNoSlot before the Welcome).
    uint8_t MySlot() const { return IsHost() ? kHostSlot : welcomed_ ? mySlot_ : kNoSlot; }
    // Vanilla fighter grabs need both bodies in one simulation. Host physics already has that; owner sync opts into the
    // existing owner-authoritative hand-off only when the host's lobby rule says so. Item grabs remain stock/local.
    bool VanillaGrabbingRule() const { return vanillaGrabbing_; }
    bool FighterGrabHandoff() const {
        return sync::FighterGrabHandoffEnabled(VanillaGrabbingRule(), HostPhysics(), cfg_.handOff);
    }
    bool HandoffAllowedFor(uint8_t why) const {
        if (HostPhysics()) return false;
        if (cfg_.handOff) return true;
        return VanillaGrabbingRule() && why == sync::kCoupleGrab;
    }
    // Another machine holds my fighter: it is a replica here, as under host physics, and what I press is played there.
    bool MyFighterHanded() const { return !HostPhysics() && MyEntity() && leases_.Active(MyEntity()); }
    // This machine holds another's fighter: a live fighter here, played from its player's input.
    bool HeldHere(uint8_t e) const { return !HostPhysics() && MySlot() != kNoSlot && leases_.Active(e) && leases_.Holder(e) == MySlot(); }
    // Host: a client's fighter is simulated here (every one under host physics; one held here).
    bool HostDrives(uint8_t e) const { return HostPhysics() || HeldHere(e); }
    bool ClientHanded(uint8_t slot) const { return slot >= 1 && slot < kMaxFighters && leases_.Active(Roster::EntityForSlot(slot)); }
    static const char* SyncName(SyncMode m) { return m == SyncMode::Host ? "host physics" : "owner sync"; }
    SyncMode WantedSyncMode() const {
        // Progression co-op has no Sync row (hsm_lobby_scene.h): it stays on owner sync, whatever the row last said.
        if (!IsServer() && steamMode() && lobby_.InLobby() && lobby_.Progression()) return SyncMode::Owner;
        const MatchConfig c = IsServer() ? ServerMatchConfig() : steamMode() && lobby_.InLobby() ? lobby_.config() : MatchConfig{};
        return c.hostPhysics ? SyncMode::Host : SyncMode::Owner;
    }
    void ClearReplicaGuards() {
        capture_.OnAction(Action::GuardLeft, false);
        capture_.OnAction(Action::GuardRight, false);
    }
    void SetSyncMode(SyncMode m) {
        if (m != syncMode_) {
            replicaLook_ = {};
            lock_.Drop(); lockTarget_ = 0;
            ClearReplicaGuards();
        }
        if (m != syncMode_) HSM_LOG("session: %s from this level on (was %s)", SyncName(m), SyncName(syncMode_));
        syncMode_ = m;
        standIns_.SetReplica(HostPhysics() && !IsHost());
    }
    // What only a machine that simulates fighters or objects sends: under host physics no client does.
    static bool ClientSimMsg(MsgType t) {
        switch (t) {
            case MsgType::Pose: case MsgType::Vitals: case MsgType::HitClaim: case MsgType::HitFx: case MsgType::SeverClaim:
            case MsgType::SeverNotice: case MsgType::StuckBlade: case MsgType::PaintFx: case MsgType::Equip: case MsgType::GrabState:
            case MsgType::BodyState: case MsgType::ObjectAnnounce: case MsgType::ObjectEvent: case MsgType::PropLease:
            case MsgType::DeathReport: case MsgType::RemoteWrite:
                return true;
            default:
                return false;
        }
    }
    // The entity this client simulates: its own under owner sync, none under host physics or while handed (a replica).
    uint8_t ClientOwnEntity() const { return HostPhysics() || MyFighterHanded() ? 0 : world_.myEntity(); }

    // Another player's input, played on its fighter here (host physics, a hand-off; mouse deltas spread over my frames,
    // InputApplier::Tick).
    void DriveFighter(InputApplier& in, UObject* w, float dt) {
        if (!adapter_.BindInputs(w)) return;
        in.Target(w);
        InputApplier::Step s = in.Tick(dt * 1000.f);
        if (in.TakeStaleNotice())
            HSM_LOG("input: %s stream stale after %.0f ms (seq %u); host replay neutralised", ObjectName(w).c_str(), in.silenceMs(), in.lastSeq());
        // Not played on the host (sync audit item 15): the camera lock flips the host's own setting (Willie_BP.cpp:18062-18064).
        // Build 26568321's M / N / O debug keys (:17801-17824) are no Action at all, so they are never replayed.
        // Update aim before the game reads it. Guard edges are already replayed through the game's guard axes.
        if (!in.stale()) adapter_.KeepRemoteFighter(w, in.latest().controlYaw, in.latest().controlPitch);
        auto played = [](Action a) { return a != Action::ToggleCameraLock && a != Action::GuardLeft && a != Action::GuardRight; };
        for (Action a : s.released) if (played(a)) adapter_.FireAction(w, a, false);
        for (Action a : s.pressed) if (played(a)) adapter_.FireAction(w, a, true);
        // The client's mouse axes come scaled by its own look settings; the game multiplies by mine again (item 16).
        float sens = 1.f; bool invert = false;
        if (adapter_.MouseLook(sens, invert) && std::fabs(sens) > 0.01f) {
            s.axes[size_t(Axis::TurnMouse)] /= sens;
            s.axes[size_t(Axis::LookMouse)] /= invert ? -sens : sens;
        }
        // Quiet axes (hsm_input.h kQuietMs): an axis the game already holds at 0 is not fed; each event is a ProcessEvent
        // into a Blueprint handler, the look handlers the dearest (lag notes, KNOWN_ISSUES 0.8.0-pre14). drive_lean adds
        // a held guard (hsm_drivelean.h); the move, arm and look axes are fed as before (the reasons are there).
        if (cfg_.driveLean) { LeanFeed& lean = leanFeed_[&in]; lean.Target(w); lean.Trim(s.axes, s.skip); }
        for (size_t i = 0; i < kAxisCount; ++i) {
            if (s.skip[i]) { ++driveSkipped_; continue; }
            ++driveFed_;
            adapter_.ApplyAxis(w, Axis(i), s.axes[i]);
        }
    }
    void ReleaseDrivenInput(UObject* w, const InputApplier& in, const InputApplier::Step& s, bool driven) {
        if (w) for (Action act : s.released)
            if (act != Action::ToggleCameraLock && act != Action::GuardLeft && act != Action::GuardRight)
                adapter_.FireAction(w, act, false);
        if (!driven) return;
        leanFeed_.erase(&in);
        if (!w) return;
        // The release of a short tap can still be queued when the lease or connection ends.
        adapter_.ApplyAxis(w, Axis::LeftGuard, 0.f);
        adapter_.ApplyAxis(w, Axis::RightGuard, 0.f);
    }
    // Host: a client's held buttons let go (it left; its body stays for a rejoin).
    void ReleaseInputs(uint8_t slot) {
        if (slot == 0 || slot >= kMaxFighters) return;
        InputApplier::Step s = fighters_[slot].input.ReleaseAll();
        fighters_[slot].lockTarget = 0;
        const InputApplier& in = fighters_[slot].input;
        if (in.replayed() + in.maskFixes()) HSM_LOG("input: e%u left: %u button edge(s) played from the counts, %u from the held mask", unsigned(slot) + 1u, in.replayed(), in.maskFixes());
        const ActorRef& a = fighters_[slot].actor;
        ReleaseDrivenInput(a.obj && adapter_.StillValid(a.obj, a.index) ? a.obj : nullptr, in, s, HostPhysics());
    }

    // ------------------------------------------------------------------ hand-off (rev 32, sync/hsm_handoff.h)
    // Peer to peer: the machine whose fighter grabbed or stabbed another fighter asks that fighter's owner for it; the
    // owner grants it (a lease, written through the host, which only relays and checks). The holder then simulates
    // both bodies, the held one from its player's input (RelayInput), and gives it back the moment they part.
    UObject* AnyActor(uint8_t e) { return IsHost() ? EntityActor(e) : ClientActor(e); }
    UObject* HeldActor(uint8_t e) { return AnyActor(e); }
    InputApplier& HeldInput(uint8_t e) { return IsHost() ? fighters_[e - 1].input : heldInput_[e]; }

    // A hand of a held to grab (R/L Grab Pressed) within reach of b's body.
    bool GrabOn(UObject* a, UObject* b, bool keep) {
        bool r = false, l = false;
        GetBool(a, "R Grab Pressed", r); GetBool(a, "L Grab Pressed", l);
        if (!r && !l) return false;
        FVector pa, pb;
        if (!adapter_.BoneLocation(a, "pelvis", pa) || !adapter_.BoneLocation(b, "pelvis", pb) ||
            sync::HandOffDist({pa.x, pa.y, pa.z}, {pb.x, pb.y, pb.z}) > sync::kCoupleNearUu) return false;
        static const char* const kBodyBones[] = {"pelvis", "spine_02", "spine_03", "neck_01", "head", "upperarm_l", "upperarm_r", "lowerarm_l",
                                                 "lowerarm_r", "hand_l", "hand_r", "thigh_l", "thigh_r", "calf_l", "calf_r"};
        std::vector<sync::HandOffPoint> body;
        for (const char* bone : kBodyBones) if (FVector p; adapter_.BoneLocation(b, bone, p)) body.push_back({p.x, p.y, p.z});
        const double reach = keep ? sync::kGrabKeepUu : sync::kGrabReachUu;
        for (int side = 0; side < 2; ++side) {
            FVector h;
            if ((side == 0 ? r : l) && adapter_.BoneLocation(a, side == 0 ? "hand_r" : "hand_l", h) && sync::HandOn({h.x, h.y, h.z}, body, reach))
                return true;
        }
        return false;
    }
    // a's native grab has latched on b's body: Grabbed R/L and the held component is b's mesh (Willie_BP ReceiveTick,
    // GrabSync::ReadHands). Only a live body here can be latched: a stand-in's never is, so the ask goes on GrabOn.
    bool GrabLatched(UObject* a, UObject* b) {
        UObject* mesh = adapter_.Mesh(b);
        if (!mesh) return false;
        for (int side = 0; side < 2; ++side) {
            bool g = false;
            if (!(side == 0 ? GetBool(a, "Grabbed R", g) : GetBool(a, "Grabbed L", g)) || !g) continue;
            UObject** comp = side == 0 ? Field<UObject*>(a, "Grab Component R") : Field<UObject*>(a, "Grab Component L");
            if (comp && *comp == mesh) return true;
        }
        return false;
    }
    // Held here: still coupled? A latched native grab either way round, a stuck blade either way, or a hand to grab
    // within keep reach (CoupledWhy). The grab can latch only once the body is live here, frames after the take, and
    // the hand that asked has often slid off it by then: no "parted" within kLatchMs of the take (0.8.0-pre13 session:
    // 38 hand-offs, most given back the frame they came, every switch neutralising and reviving the body).
    static constexpr double kLatchMs = 600.0, kReAskMs = 500.0;
    bool StillCoupled(UObject* b, UObject* v, double now, uint8_t e) {
        if (GrabLatched(b, v) || GrabLatched(v, b)) return true;
        if (CoupledWhy(b, v, true)) return true;
        return now - leaseSince_[e] < kLatchMs;
    }
    // New handoffs look from a to b. An existing one stays coupled in either direction.
    uint8_t CoupledWhy(UObject* a, UObject* b, bool keep) {
        auto stuckIn = [&](UObject* x, UObject* y) {
            for (UObject* t : adapter_.StuckTargets(x)) if (t == y) return true;
            return false;
        };
        uint8_t why = 0;
        if ((keep || cfg_.handOff) && (stuckIn(a, b) || (keep && stuckIn(b, a)))) {
            if (keep) return sync::kCoupleStuck;
            why |= sync::kCoupleStuck;
        }
        if (GrabOn(a, b, keep) || (keep && GrabOn(b, a, keep))) why |= sync::kCoupleGrab;
        return why;
    }
    bool StandInDead(uint8_t e) { const VitalsMsg* v = standIns_.Vitals(e); return v && (v->flags & 1); }

    // Every frame: give back what parted, then ask for what my fighters (mine; the host's bots too) grabbed or stabbed.
    void HandOffTick(double now) {
        if (HostPhysics() || !net_ || MySlot() == kNoSlot || !FighterLevel()) return;
        for (uint8_t e = 1; e <= kMaxFighters; ++e) {
            if (!HeldHere(e)) continue;
            const sync::Lease l = leases_.Of(e);
            UObject* v = HeldActor(e);
            UObject* b = AnyActor(l.by);
            if (!v) { WriteLease(e, kNoSlot, 0, 0, "no body here"); continue; }
            // Even while grip restoration is pending, give the lease back if the fighters part.
            // Only a fighter taken here can report a death or receive native input.
            if (!taken_[e]) TakeFighter(e);
            if (taken_[e] && adapter_.IsDead(v)) { ReportHeldDeath(e, v, now); continue; }   // kept until its respawn
            if (!b) { WriteLease(e, kNoSlot, 0, 0, "no grabber here"); continue; }
            if (!StillCoupled(b, v, now, e)) WriteLease(e, kNoSlot, 0, 0, "they parted");
        }
        if (!FighterGrabHandoff()) return;   // default: custom owner-sync pull; vanilla fighter grabs opt into hand-off
        std::vector<std::pair<uint8_t, UObject*>> home;
        if (UObject* me = MyWillieLive(); me && !MyFighterHanded() && !adapter_.IsDead(me)) home.push_back({MyEntity(), me});
        if (IsHost())
            for (auto& [e, ref] : bots_) if (adapter_.StillValid(ref.obj, ref.index) && !adapter_.IsDead(ref.obj)) home.push_back({e, ref.obj});
        for (auto& [h, hw] : home)
            for (uint8_t e = 1; e <= kMaxWillies; ++e) {
                if (e == h || e == MyEntity() || HeldHere(e) || (IsHost() && e >= kFirstBotEntity)) continue;
                UObject* ow = AnyActor(e);
                if (!ow || standIns_.ActorOf(e) != ow || StandInDead(e)) continue;
                const uint8_t why = CoupledWhy(hw, ow, false);
                if (!why) { if (asking_[e] == h) asking_[e] = 0; continue; }
                if (now - askedAt_[e] < sync::kAskEveryMs || now < reAskAt_[e] || now < reAskAt_[h]) continue;
                if (e >= kFirstBotEntity) {
                    // A bot is the host's alone: my fighter goes to the host, which then has both bodies.
                    if (IsHost() || h != MyEntity() || leases_.Active(h) || leases_.HoldsAny(MySlot())) continue;
                    askedAt_[e] = now;
                    WriteLease(h, kHostSlot, e, why, "coupled to a bot");
                    continue;
                }
                if (leases_.Active(e) || leases_.HoldsAny(sync::LeaseOwner(e))) continue;   // held already, or its machine holds one
                askedAt_[e] = now; asking_[e] = h;
                sync::HandOffAskMsg a; a.victim = e; a.by = h; a.why = why;
                if (IsHost()) { if (std::optional<uint32_t> to = PeerOfSlot(sync::LeaseOwner(e))) net_->Send(*to, kChanReliable, Encode(a), true); }
                else if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(a), true);
            }
    }
    // The owner of the victim: grant it, or not (sync::JudgeAsk; my fighter alive, in a fight).
    void AnswerAsk(const sync::HandOffAskMsg& m, uint8_t askerSlot) {
        const double now = game::SteadyNowMs();
        const bool askingBack = asking_[m.by] == m.victim && now - askedAt_[m.by] < 2 * sync::kAskEveryMs;
        sync::AskVerdict v = sync::JudgeAsk(leases_, m, askerSlot, MySlot(), askingBack);
        UObject* me = MyWillieLive();
        if (v == sync::AskVerdict::Grant && (!HandoffAllowedFor(m.why) || HostPhysics() || !FighterLevel() || !me || adapter_.IsDead(me) || m.victim != MyEntity()))
            v = sync::AskVerdict::Wrong;
        if (v != sync::AskVerdict::Grant) {
            if (++asksRefused_ <= 20 || asksRefused_ % 100 == 0)
                HSM_LOG("%s: hand-off ask for entity %u by entity %u (slot %u) refused (%d)", IsHost() ? "host" : "client", m.victim, m.by, askerSlot, int(v));
            return;
        }
        WriteLease(m.victim, askerSlot, m.by, m.why, "asked");
    }
    // This machine writes a lease (an owner's grant, a holder's give-back, the host as referee): applied here, then sent.
    void WriteLease(uint8_t e, uint8_t holder, uint8_t by, uint8_t why, const char* reason) {
        const sync::Lease was = leases_.Of(e);
        sync::HandOffMsg m; m.entries = {leases_.Write(e, holder, by, why)};
        SendLease(m, kNoSlot);
        OnLeaseChanged(e, was, reason);
    }
    void SendLease(const sync::HandOffMsg& m, uint8_t exceptSlot) {
        if (!net_) return;
        if (!IsHost()) { if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(m), true); return; }
        const std::vector<uint8_t> b = Encode(m);
        for (const auto& [peer, p] : peers_) if (p.slot != exceptSlot) net_->Send(peer, kChanReliable, b, true);
    }
    // Host: a client's lease entries, checked (sync::LeaseWriteOk; no chains), applied and relayed. A refused one: the
    // writer gets the table as it is.
    void HostLeaseIn(uint8_t slot, const sync::HandOffMsg& m) {
        sync::HandOffMsg ok;
        bool refused = false;
        for (const sync::LeaseEntry& in : m.entries) {
            const sync::Lease cur = leases_.Of(in.entity);
            bool good = sync::LeaseWriteOk(slot, in, cur) && FighterLevel();
            if (good && in.lease.Active())
                good = HandoffAllowedFor(in.lease.why) && (in.lease.holder == kHostSlot || PeerOfSlot(in.lease.holder)) && !leases_.Active(Roster::EntityForSlot(in.lease.holder)) &&
                       !leases_.HoldsAny(slot);
            if (!good) { refused = true; continue; }
            sync::Lease was;
            if (leases_.Apply(in, &was)) { ok.entries.push_back(in); OnLeaseChanged(in.entity, was, "written by a client"); }
        }
        if (!ok.entries.empty()) SendLease(ok, slot);
        if (refused) {
            if (++leasesRefused_ <= 20 || leasesRefused_ % 100 == 0) HSM_LOG("host: a hand-off lease from slot %u refused; it gets the table", slot);
            if (std::optional<uint32_t> to = PeerOfSlot(slot)) net_->Send(*to, kChanReliable, Encode(leases_.Snapshot()), true);
        }
    }
    // Client: lease entries relayed by the host (newer only), or its whole table (as it is).
    void ClientLeaseIn(const sync::HandOffMsg& m) {
        if (!m.full) {
            for (const sync::LeaseEntry& in : m.entries) { sync::Lease was; if (leases_.Apply(in, &was)) OnLeaseChanged(in.entity, was, "relayed"); }
            return;
        }
        std::array<bool, kMaxFighters + 1> listed{};
        for (const sync::LeaseEntry& in : m.entries) { listed[in.entity] = true; sync::Lease was; if (leases_.Set(in, &was)) OnLeaseChanged(in.entity, was, "the host's table"); }
        for (uint8_t e = 1; e <= kMaxFighters; ++e) {
            if (listed[e]) continue;
            sync::LeaseEntry none; none.entity = e;
            sync::Lease was;
            if (leases_.Set(none, &was)) OnLeaseChanged(e, was, "the host's table");
        }
    }
    // A lease changed here: take the fighter, give it back, or follow its stream from another machine. My own fighter
    // switches in OwnHandOffTick.
    void OnLeaseChanged(uint8_t e, const sync::Lease& was, const char* reason) {
        const sync::Lease& l = leases_.Of(e);
        const double now = game::SteadyNowMs();
        std::erase_if(lateOwned_, [e](const LateOwned& entry) { return entry.entity == e; });
        if (was.holder != l.holder) claims_.DropReplays(e);   // discard work routed under the old owner
        poseIds_.TakePending(e, l.epoch, pendingPoseIds_);
        deflectSeen_.Reset(e);   // another machine now sends this fighter's knocks, with its own count
        if (!was.Active() && l.Active()) leaseSince_[e] = now;
        if (was.Active() && !l.Active()) reAskAt_[e] = now + kReAskMs;
        if (HeldHere(e)) { if (!taken_[e]) TakeFighter(e); }
        else if (taken_[e]) GiveBackFighter(e);
        else if (e != MyEntity()) standIns_.ResetFeed(e);   // its stream comes from another machine now: another clock
        if (l.Active())
            HSM_LOG("%s: entity %u held by slot %u (%s with entity %u, epoch %u; %s)", IsHost() ? "host" : "client", e, l.holder, sync::CoupleName(l.why),
                    l.by, l.epoch, reason);
        else if (was.Active())
            HSM_LOG("%s: entity %u back with its owner after %.2f s (epoch %u; %s)", IsHost() ? "host" : "client", e, (now - leaseSince_[e]) / 1000.0,
                    l.epoch, reason);
    }
    // Held here: the stand-in becomes a live fighter (FighterRig::Revive), played from its player's input.
    void TakeFighter(uint8_t e) {
        UObject* w = HeldActor(e);
        if (!w) { HSM_LOG("hand-off: entity %u is held here but has no body here", e); return; }
        if (!standIns_.Release(e)) return;
        adapter_.EnsureBrain(w);
        if (IsHost()) fighters_[e - 1].input.DropDeltas(); else heldInput_[e] = InputApplier{};
        grabs_.Forget(e);
        taken_[e] = true;
        heldDeathSent_[e] = false;
        heldRx_[e] = heldDrives_[e] = 0;
    }
    // Given back: what its player held is let go here, and it is a stand-in of its owner's stream again.
    void GiveBackFighter(uint8_t e) {
        taken_[e] = false;
        UObject* w = HeldActor(e);
        InputApplier::Step s = HeldInput(e).ReleaseAll();
        ReleaseDrivenInput(w, HeldInput(e), s, heldDrives_[e] != 0);
        standIns_.Detach(e);
        standIns_.ResetFeed(e);
        if (w) standIns_.Attach(e, w);
        // Its player's input while held here: frames that came (Input / RelayInput) against frames it was driven.
        HSM_LOG("%s: entity %u given back: %u input frame(s) came from its player, driven %u frame(s), %u quiet axis event(s) skipped, %zu button(s) let go",
                IsHost() ? "host" : "client", e, heldRx_[e], heldDrives_[e], HeldInput(e).skipped(), s.released.size());
    }
    // My own fighter while another machine holds it: a replica of the holder's stream, as under host physics, and what I
    // press is played there; back, it plays here again from what I hold now.
    void OwnHandOffTick(UObject* me, uint8_t mine) {
        if (!me || !mine) return;
        const char* who = IsHost() ? "host" : "client";
        const bool leased = MyFighterHanded();
        if (leased && (!ownLeased_ || standIns_.ActorOf(mine) != me)) {
            if (!ownLeased_) { severs_.LetGo(mine); grabs_.Forget(mine); }
            standIns_.Detach(mine);
            standIns_.ResetFeed(mine);   // the holder's stream of it, from its next pose
            standIns_.Attach(mine, me, true);
            if (!ownLeased_) HSM_LOG("%s: slot %u holds my fighter (hand-off, epoch %u): a replica of its stream until it gives it back", who,
                                     leases_.Holder(mine), leases_.Epoch(mine));
            ownLeased_ = true;
        } else if (!leased && ownLeased_) {
            if (!standIns_.Release(mine)) return;
            ownLeased_ = false;
            ClearReplicaGuards();   // the local fighter reads guard axes, never the synthetic buttons
            // What I pressed while it was held never reached my fighter: the difference is played now.
            const uint32_t held = capture_.buttons(), diff = held ^ nativeButtons_;
            int fired = 0;
            const game::fetchlink::Replaying replaying;   // Fetch's recorder saw these when they were pressed
            for (size_t i = 0; i < kActionCount; ++i) {
                const Action a = Action(i);
                if (!((diff >> i) & 1u) || a == Action::ToggleCameraLock) continue;
                adapter_.FireAction(me, a, ((held >> i) & 1u) != 0);
                ++fired;
            }
            nativeButtons_ = held;
            HSM_LOG("%s: my fighter is mine again (hand-off over, epoch %u; native state restored, %d button(s) caught up)", who,
                    leases_.Epoch(mine), fired);
        }
    }
    // Client holder: a held fighter died here; the host referees it (once per lease).
    void ReportHeldDeath(uint8_t e, UObject* v, double now) {
        if (IsHost() || heldDeathSent_[e] || !hostPeer_ || !adapter_.IsDead(v)) return;
        heldDeathSent_[e] = true;
        DeathReport r; r.victim = e; r.killer = LastAttacker(e, now); r.victimLife = LifeOf(e);
        net_->Send(hostPeer_, kChanReliable, Encode(r), true);
        HSM_LOG("client: entity %u died while held here; reported to the host (last blow from entity %u)", e, r.killer);
    }
    // Compare local replay and native contact times on the same machine.
    uint8_t LastAttacker(uint8_t v, double now) {
        if (v <= kMaxFighters && nativeHits_[v].first && now - nativeHits_[v].second < 5000.0) {
            const auto newer = claims_.RecentAttacker(v, now, nativeHits_[v].second);
            return newer ? newer : nativeHits_[v].first;
        }
        return claims_.RecentAttacker(v, now);
    }
    // Host: a slot left; a lease it held, or of its fighter, ends.
    void FreeSlotLeases(uint8_t slot) {
        for (uint8_t e = 1; e <= kMaxFighters; ++e)
            if (leases_.Active(e) && (leases_.Holder(e) == slot || sync::LeaseOwner(e) == slot)) WriteLease(e, kNoSlot, 0, 0, "a player left");
    }
    // Host: every hand-off ends (the bodies are going away); everyone starts the next level from a clear table.
    void EndLeases(const char* why) {
        lateDue_ = false; lateOwned_.clear();
        for (uint8_t e = 1; e <= kMaxFighters; ++e) if (taken_[e]) GiveBackFighter(e);
        const bool any = leases_.Any();
        leases_.Clear();
        if (net_) net_->Broadcast(kChanReliable, Encode(leases_.Snapshot()), true);
        if (any) HSM_LOG("host: every hand-off ended (%s)", why);
    }
    void ForgetPoseStream(uint8_t e) {
        poseIds_.Forget(e);
        pendingPoseIds_.Forget(e);
        poseLink_.ForgetEntity(e);
    }
    void ResetLeases() {
        if (!HostPhysics()) ClearReplicaGuards();
        leases_.Clear();
        poseIds_.Clear();
        pendingPoseIds_.Clear();
        poseLink_.Clear();
        taken_ = {}; heldDeathSent_ = {}; askedAt_ = {}; asking_ = {}; leaseSince_ = {}; nativeHits_ = {}; reAskAt_ = {};
        heldRx_ = {}; heldDrives_ = {};
        for (InputApplier& in : heldInput_) in = InputApplier{};
    }
    bool MayCacheClientPose(const uint8_t* d, const PoseMsg& m, sync::PoseFrame& frame, bool viaHost) {
        if (HostPhysics() || AdmitPoseEpoch(d, m, leases_.Epoch(m.entity), frame, viaHost ? &pendingPoseIds_ : nullptr)) return true;
        ++streamsDropped_;
        return false;
    }
    // Client: a Pose or Vitals against the leases known here: another epoch is from before a switch. My own fighter's
    // comes in only while another machine holds it; a fighter held here streams from here.
    bool ClientStreamGate(uint8_t e, uint8_t epoch) {
        if (HostPhysics()) return true;
        if (epoch != leases_.Epoch(e)) { ++streamsDropped_; return false; }
        if (e == MyEntity()) return MyFighterHanded();
        return !HeldHere(e);
    }

    // My input. While another machine plays my fighter (host physics, a hand-off) movement and actions never reach my
    // replica (that machine's copy plays them); the look axes and the camera lock stay mine, so the camera answers at
    // once. Otherwise it is captured all the same (a hand-off starts from what is held) and plays here as usual;
    // nativeButtons_ keeps what my fighter itself last got, for the hand-back. Clients send it to the host always; the
    // host sends its own to a client holding its fighter (HostSendOwnInput).
    void BindClientInputHooks() {
        hooksBound_ = true;
        for (const auto& [fn, b] : adapter_.Bindings()) {
            game::InputBinding bind = b;
            HookFunction(fn, [this, bind](UObject* obj, UFunction* f, void* params) {
                if ((!net_ && !twin_.Active()) || obj != myWillie_.load()) return false;   // rev 42: the twin bench reads it offline
                if (bind.isAxis && IsLookAxis(Axis(bind.index)) && freecam::SwallowLook(spectating_ != 0, obj, spectateBody_.load())) {   // the dead body while watching: the game's camera input is ignored, the mouse turns our camera; a body that came back (round reset, CHANGE LOADOUT) keeps its look
                    const float v = game::Adapter::ReadAxisParam(f, params);
                    (Axis(bind.index) == Axis::TurnMouse ? spectateLookX_ : spectateLookY_) += v;
                    return true;
                }
                if (seekerHeld_.load()) {              // Hide and Seek: a seeker stands still while the others hide
                    const freecam::HeldInput held = freecam::HoldInput(true, bind.isAxis, bind.pressed);
                    if (held == freecam::HeldInput::Drop) return true;
                    if (held == freecam::HeldInput::Zero) game::Adapter::WriteAxisParam(f, params, 0.f);   // then on as usual: captured and played as zero
                }
                if (photoOn_.load()) {                 // #2624: the game's photo mode is open: my fighter's own input is held
                    const freecam::HeldInput held = freecam::PhotoInput(true, photoFree_.load(), bind.isAxis, bind.isAxis && IsLookAxis(Axis(bind.index)), bind.pressed);
                    if (held == freecam::HeldInput::Drop) return true;
                    if (held == freecam::HeldInput::Zero) game::Adapter::WriteAxisParam(f, params, 0.f);   // then on as usual: captured and played as zero
                }
                if (replayingDelayed_) return false;   // the host's own delayed input, played again (HostInputDelayTick)
                // ownLeased_ stays true while restoring a hand-off's native grip references, even after its wire
                // lease ends. Keep capturing input without playing it on that still-neutralised stand-in.
                const bool replica = HostPhysics() && !IsHost();
                const bool hostPlays = replica || MyFighterHanded() || ownLeased_;
                if (bind.isAxis) {
                    const Axis a = Axis(bind.index);
                    const float value = game::Adapter::ReadAxisParam(f, params);
                    if (hostPlays) capture_.OnReplicaAxis(a, value);
                    else capture_.OnAxis(a, value);
                    if (replica) {
                        if (cfg_.hostInputRecovery) replicaLook_.OnAxis(a, value);
                        return !ReplicaLocalAxis(a);
                    }
                    // Host input delay: not the look axes (they turn the host's own camera as well as aim, Willie_BP.cpp:18261-18431).
                    if (LocalDelays() && !IsLookAxis(a)) { delayedIn_.PushAxis(NowMs(), uint8_t(bind.index), value); return true; }
                    return hostPlays && !(a == Axis::TurnMouse || a == Axis::LookMouse || a == Axis::TurnGamepad || a == Axis::LookGamepad);
                }
                capture_.OnAction(Action(bind.index), bind.pressed);
                if (replica) return !ReplicaLocalAction(Action(bind.index));
                if (LocalDelays() && Action(bind.index) != Action::ToggleCameraLock && Action(bind.index) != Action::Talk) {
                    delayedIn_.PushAction(NowMs(), uint8_t(bind.index), bind.pressed);
                    return true;
                }
                if (!hostPlays) { const uint32_t bit = 1u << bind.index; nativeButtons_ = bind.pressed ? nativeButtons_ | bit : nativeButtons_ & ~bit; }
                return hostPlays && Action(bind.index) != Action::ToggleCameraLock;
            });
        }
        HSM_LOG("%s: input hooks on %zu function(s) (host physics and hand-offs)", IsHost() ? "host" : "client", adapter_.Bindings().size());
    }
    // Host physics, the host's own input (hsm_inputdelay.h): while a delay is set the hook above holds back the host
    // pawn's buttons and movement (not the look axes, the camera lock or the talk key) and this plays them again that
    // much later, through the same adapter calls DriveFighter uses. The delay follows the clients' median input lag.
    // 0.9.1-beta2: input delay removed. Neither mode holds back anyone's input; the INI keys are ignored.
    bool HostDelays() const { return false; }
    // Rev 42 (owner sync): the match input delay holds back my own buttons and movement the same way, while I play my own
    // fighter in a fight (not while another machine holds it: those go there as they are).
    bool OwnerDelays() const { return false; }
    bool LocalDelays() const { return HostDelays() || OwnerDelays(); }
    // Owner sync: plays the held input matchDelayMs_ late (everything at once when the delay ends: nothing is lost).
    void OwnerInputDelayTick(UObject* me) {
        if (!me) { delayedIn_.Clear(); delayPawn_ = nullptr; return; }
        if (me != delayPawn_) { delayedIn_.Clear(); delayPawn_ = me; }
        const int delay = OwnerDelays() ? int(matchDelayMs_) : 0;
        if (delay <= 0 && delayedIn_.Empty()) return;
        ReplayDelayed(me, delayedIn_.Take(NowMs(), delay));
        if (delay <= 0) delayedIn_.Clear();
    }
    // The match input delay (hsm_inputdelay.h): picked by the host when a match starts (input_delay in its HSMMod.ini),
    // published as the lobby's hsm_delay, and taken by every machine when a fight level starts; 0 between fights.
    void PickMatchDelay() {
        const int frames = 0;   // 0.9.1-beta2: input delay removed
        nextMatchDelayMs_ = MatchDelayFramesToMs(frames);
        if (steamMode()) steam::SetLobbyData(lobby_.id(), "hsm_delay", std::to_string(nextMatchDelayMs_));
        HSM_LOG("host: match input delay %u ms (%d frame(s); input delay removed in 0.9.1-beta2)", unsigned(nextMatchDelayMs_), frames);
    }
    void AdoptMatchDelay() {
        uint16_t ms = 0;
        if (ms != matchDelayMs_ || ms > 0) HSM_LOG("session: match input delay %u ms for this %s", unsigned(ms), inFight_ ? "fight" : "menu");
        matchDelayMs_ = ms;
        if (!ms) FlushDelayed();
    }
    // #4865: the delay ends (the fight is over): what is still held back is played now on the same body, so a key let go
    // in the last frames is not left pressed (a Key Left whose release was dropped keeps walking the fighter sideways).
    void FlushDelayed() {
        UObject* me = InFightLevel() ? adapter_.PlayerWillie(0) : nullptr;
        if (me && me == delayPawn_ && !delayedIn_.Empty()) ReplayDelayed(me, delayedIn_.Take(NowMs(), 0));
        delayedIn_.Clear();
    }

    // ---- rev 42: the input timelines (sync/hsm_inputline.h) ------------------------------------------------------------
    // Each owned fighter's input frames go out with the times they execute, the newest few in every packet, to the host
    // and every mesh peer (the host relays them like a Pose). Here they are measured, not played: how early each frame
    // arrives against its execution time (input margin) and how often a frame would have had to be predicted. That is
    // what input-driven stand-ins (docs/PLAN_COMPETITIVE_NETCODE.md Phase 4) would face; stand-ins are still driven by the pose stream.
    void SendInputBatch(uint8_t entity, const InputFrame& f) {
        if (!cfg_.inputTimeline || HostPhysics() || !entity || !net_ || !streams_.Started()) return;   // input_timeline: off by default
        const InputBatch b = inputBatch_.Add(entity, f, streams_.ClockMs(game::SteadyNowMs()), matchDelayMs_);
        const std::vector<uint8_t> bytes = Encode(b);
        if (IsHost()) net_->Broadcast(kChanUnreliable, bytes, false);
        else {
            if (hostPeer_) net_->Send(hostPeer_, kChanUnreliable, bytes, false);
            if (meshOn_) for (const auto& link : meshPeers_.Peers()) net_->Send(link.peer, kChanUnreliable, bytes, false);
        }
        ++inputBatchesTx_;
    }
    void OnInputBatch(const InputBatch& m, double arrivalMs) {
        double offset = 0;
        if (!ValidEntity(m.entity) || !standIns_.StreamOffset(m.entity, offset)) return;   // no pose yet: its clock is unknown
        std::vector<double> margins;
        timelines_[m.entity].Push(m, sync::OwnerClockAt(arrivalMs, offset, RttToOwner(m.entity)), &margins);
        if (sync::FighterNetStats* st = standIns_.NetStats(m.entity)) for (double x : margins) st->margin.Add(game::SteadyNowMs(), x);
        ++inputBatchesRx_;
    }
    void ShadowTimelines(double nowMs) {
        const double cadence = 1000.0 / double(std::max(1, cfg_.inputHz));
        for (uint8_t e = 1; e <= kMaxWillies; ++e) {
            sync::InputTimeline& t = timelines_[e];
            double offset = 0;
            if (t.Buffered() == 0 && !standIns_.ActorOf(e)) continue;
            if (!standIns_.StreamOffset(e, offset)) continue;
            const sync::TimelineStep st = t.Step(sync::OwnerClockAt(nowMs, offset, RttToOwner(e)), cadence);
            if (!st.have) continue;
            if (sync::FighterNetStats* ns = standIns_.NetStats(e)) ns->predicted.Add(nowMs, st.mainPredicted ? 1.0 : 0.0);   // the delayed track
        }
    }
    // A Deflect is applied once: the newest seq per sender (wrap-aware), so its unreliable copy is dropped.
    // The memory is reset per sender entity wherever its occupant, lease or body changes (P0-8), and on a new level or session.
    bool DeflectFresh(const sync::RemoteWriteMsg& m) { return deflectSeen_.Fresh(m.from, m.seq, game::SteadyNowMs()); }

    // ---- rev 42: late send (HSMMod.ini late_send) --------------------------------------------------------------------
    // The game-mode tick runs before the physics step, so a pose read there is the previous step's and waits there for
    // most of a frame. With late_send the owner streams are read and sent from the first widget tick of the frame, which
    // runs after the world (and its physics) has ticked. A frame without a widget tick sends at the next game-mode tick.
    struct LateOwned { uint8_t entity; UObject* obj; int32_t index; };
    void StreamOwned(double now, float dt, const std::vector<std::pair<uint8_t, UObject*>>& owned) {
        if (!cfg_.lateSend) { StreamNow(now, dt, owned); return; }
        if (lateDue_) LateStreamTick();   // no widget ticked since the last frame: send what was due then
        lateOwned_.clear();
        for (const auto& [e, w] : owned) lateOwned_.push_back(LateOwned{e, w, ue::ObjectIndex(w)});
        lateDt_ = dt;
        lateDue_ = true;
    }
    void StreamNow(double now, float dt, const std::vector<std::pair<uint8_t, UObject*>>& owned) {
        streams_.Tick(adapter_, now, dt, owned, [this, now](const std::vector<uint8_t>& b) {
            // Rev 58: a Pose goes to each receiver as a delta against the frame it last acknowledged (protocol/hsm_pose_link.h).
            const bool pose = poseLink_.Prepare(b);
            auto to = [&](uint32_t p) { net_->Send(p, kChanUnreliable, pose ? poseLink_.For(p, now) : b, false); };
            if (IsHost()) {
                if (!pose) { net_->Broadcast(kChanUnreliable, b, false); return; }
                for (const auto& [p, peer] : peers_) to(p);
                return;
            }
            if (hostPeer_) to(hostPeer_);
            if (meshOn_) for (const auto& link : meshPeers_.Peers()) to(link.peer);   // Pose and Vitals also go straight to the other clients
            DetourSend(b);                        // ...and through a relay where the host planned one (key frames: the relay re-sends them as they are)
        });
    }
    void OnPoseAck(uint32_t peer, const PoseAckMsg& a) {
        poseLink_.OnAck(peer, a, game::SteadyNowMs(), [this](const PoseAckMsg::Entry& e) {
            streams_.FirstPoseAck(e.entity, e.epoch, e.ts);
        });
    }
    // The end of every tick (FlushAtEnd): this machine's pose acknowledgements, then whatever the transport held for one
    // packet per peer. Once a minute a line on the pose deltas (rev 58) when any pose went out or came in.
    void TickEndNet() {
        if (!net_) return;
        const double now = game::SteadyNowMs();   // the pose link's one clock (StreamNow, Receive, OnAck)
        poseLink_.Acks(now, [this](uint32_t peer, const std::vector<uint8_t>& b) { net_->Send(peer, kChanUnreliable, b, false); });
        if (now - poseStatsLogMs_ >= 60000.0) {
            poseStatsLogMs_ = now;
            const PoseDeltaLink::Stats& s = poseLink_.GetStats();
            if (s.keySent + s.deltaSent + s.keyIn + s.deltaIn) {
                const double sent = double(s.keyBytesSent + s.deltaBytesSent), asKeys = double(s.keyBytesSent + s.deltaKeyBytes);
                HSM_LOG("net: pose_delta=%d: sent %llu deltas + %llu key frames (%.0f%% of the bytes as key frames would be); got %llu deltas + %llu key frames, "
                        "%llu without their baseline (asked for a key frame), %llu bad; acks %llu sent, %llu got (last minute)",
                        poseLink_.SendDeltas() ? 1 : 0, (unsigned long long)s.deltaSent, (unsigned long long)s.keySent, asKeys > 0 ? 100.0 * sent / asKeys : 100.0,
                        (unsigned long long)s.deltaIn, (unsigned long long)s.keyIn, (unsigned long long)s.missingIn, (unsigned long long)s.badIn,
                        (unsigned long long)s.acksSent, (unsigned long long)s.acksIn);
            }
            poseLink_.ResetStats();
        }
        net_->FlushSends();
    }
public:
    void ConfigureBenches() { mirror_.SetPlayout(cfg_.playoutQuantile, cfg_.playoutMarginMs, cfg_.standinLeadMs); }   // rev 42
    void LateStreamTick() {
        if (!lateDue_) return;
        lateDue_ = false;
        if (!net_ || !streams_.Started()) return;
        std::vector<std::pair<uint8_t, UObject*>> owned;
        for (const LateOwned& o : lateOwned_) if (adapter_.StillValid(o.obj, o.index) && OwnedActorOf(o.entity) == o.obj)
            owned.push_back({o.entity, o.obj});
        ++lateSends_;
        StreamNow(game::SteadyNowMs(), lateDt_, owned);
        if (net_) net_->FlushSends();   // a widget tick may come after the game mode's tick ended: nothing waits for the next one
    }
private:

    // ---- rev 42: the twin bench (gameplay/twin.h), offline: my input frames feed it, DriveFighter plays them ----------
    void TwinTick(float dt) {
        if (!twin_.Active()) return;
        if (net_) { twin_.Command({"off"}, adapter_, true, InFightLevel()); return; }   // offline bench only
        UObject* me = InFightLevel() ? adapter_.PlayerWillie(0) : nullptr;
        SetMyWillie(me);   // the input hook captures my fighter's input while the twin runs
        if (me && !hooksBound_ && adapter_.BindInputs(me)) BindClientInputHooks();
        twinAccum_ += dt;
        if (twinAccum_ >= 1.f / float(cfg_.inputHz)) { twinAccum_ = 0; twin_.Feed(TakeInputFrame()); }
        twin_.Tick(adapter_, dt, [this](InputApplier& in, UObject* w, float d) { DriveFighter(in, w, d); });
        if (!twin_.Active()) SetMyWillie(nullptr);
    }

    // ---- rev 42: chat /net, the connection panel (sync/hsm_netstats.h NetPanel) --------------------------------------
    bool NetCommandLine(const std::string& line) {
        if (line != "/net") return false;
        std::vector<sync::PanelRow> rows;
        const double now = game::SteadyNowMs();
        for (uint8_t e = 1; e <= kMaxWillies; ++e) {
            if (!standIns_.ActorOf(e)) continue;
            sync::PanelRow r;
            r.name = RosterNameOf(e);
            r.rttMs = RttToOwner(e);
            if (steamNet_) {
                const uint8_t owner = OwnerSlotOf(e, leases_.holders());
                uint32_t peer = 0;
                if (IsHost()) { if (std::optional<uint32_t> p = PeerOfSlot(owner)) peer = *p; }
                else peer = owner == kHostSlot ? hostPeer_ : meshPeers_.PeerOfSlot(owner);
                steam::LinkInfo li;
                if (peer && steam::Link(steamNet_->SteamOf(peer), li)) { r.relayed = li.relayed ? 1 : 0; if (li.quality >= 0) r.quality = li.quality; }
            }
            if (sync::FighterNetStats* st = standIns_.NetStats(e)) {
                if (st->staleness.Count(now)) r.staleP50 = st->staleness.Quantile(now, 0.5);
                if (st->margin.Count(now)) r.lateShare = st->margin.ShareBelow(now, 0.0);
                if (st->predicted.Count(now)) r.predictedShare = 1.0 - st->predicted.ShareBelow(now, 0.5);
            }
            rows.push_back(r);
        }
        for (const std::string& l : sync::NetPanel(matchDelayMs_, cfg_.lateSend, rows)) { HSM_LOG("session: %s", l.c_str()); ui::ShowLine("HSMMod", style::kBone, l); }
        return true;
    }

    // The round trip to the machine that owns entity e, ms (0 unknown or mine). A client reaches another client's fighter
    // through the mesh when it has a direct link, else through the host (about two legs).
    double RttToOwner(uint8_t e) {
        if (!net_) return 0;
        const uint8_t owner = OwnerSlotOf(e, leases_.holders());
        if (owner == 0xFF) return 0;
        if (IsHost()) {
            if (owner == kHostSlot) return 0;
            const std::optional<uint32_t> p = PeerOfSlot(owner);
            return p ? double(net_->RoundTripMs(*p)) : 0.0;
        }
        if (owner == kHostSlot) return hostPeer_ ? double(net_->RoundTripMs(hostPeer_)) : 0.0;
        if (const uint32_t p = meshPeers_.PeerOfSlot(owner))
            if (const uint32_t r = net_->RoundTripMs(p)) return double(r);
        return hostPeer_ ? 2.0 * double(net_->RoundTripMs(hostPeer_)) : 0.0;
    }
    void ResetHostDelay() { delayedIn_.Clear(); hostDelay_.Suspend(); hostDelayLogged_ = false; delayPawn_ = nullptr; }
    void HostInputDelayTick(UObject* me) {
        if (!HostPhysics()) { OwnerInputDelayTick(me); return; }   // rev 42: owner sync's match delay
        if (hostDelay_.Off() || !me || !net_) {
            if (me && !delayedIn_.Empty()) ReplayDelayed(me, delayedIn_.Take(NowMs(), 0));
            ResetHostDelay();
            return;
        }
        const uint32_t now = NowMs();
        if (me != delayPawn_) { delayedIn_.Clear(); delayPawn_ = me; }   // a new body: nothing held for the old one
        if (hostDelay_.Due(now)) {
            std::vector<uint32_t> rtts;   // the clients with a fighter here
            for (const auto& [peer, p] : peers_)
                if (p.slot >= 1 && p.slot < kMaxFighters && fighters_[p.slot].actor.obj) rtts.push_back(net_->RoundTripMs(peer));
            hostDelay_.Evaluate(now, rtts, cfg_.inputHz);
            if (hostDelay_.delayMs() > 0 && !hostDelayLogged_) {
                hostDelayLogged_ = true;
                HSM_LOG("host: input delay on: %d ms (%s, target %d ms, %d client(s)); my buttons and movement are played that much later, turning and aiming are not",
                        hostDelay_.delayMs(), hostDelay_.ModeName(), hostDelay_.targetMs(), hostDelay_.clients());
            }
        }
        const int delay = hostDelay_.delayMs();
        if (delay <= 0 && delayedIn_.Empty()) return;
        ReplayDelayed(me, delayedIn_.Take(now, delay));
        if (delay <= 0) delayedIn_.Clear();
    }
    void ReplayDelayed(UObject* me, const DelayedInput::Out& o) {
        const game::fetchlink::Replaying replaying;   // Fetch's recorder saw these when they were pressed
        replayingDelayed_ = true;   // the hook lets these through
        for (const auto& [act, pressed] : o.actions) {
            adapter_.FireAction(me, Action(act), pressed);
            const uint32_t bit = 1u << act;
            nativeButtons_ = pressed ? nativeButtons_ | bit : nativeButtons_ & ~bit;
        }
        for (size_t i = 0; i < kAxisCount; ++i) if (o.feed[i]) adapter_.ApplyAxis(me, Axis(i), o.axes[i]);
        replayingDelayed_ = false;
    }
    void SendInputs(float dt) {
        if (!inputCadence_.Due(dt, cfg_.inputHz) || !hostPeer_) return;
        const InputFrame frame = TakeInputFrame();   // always drain mouse deltas, including while no input is sent
        SendInputBatch(ClientOwnEntity(), frame);   // rev 42: the other machines' timelines read it, sent or not
        const bool handOff = cfg_.handOff || VanillaGrabbingRule();
        const bool sending = !cfg_.inputOnDemand || InputStreamNeeded(HostPhysics(), handOff, MyFighterHanded());
        if (!inputSending_ || *inputSending_ != sending) {
            HSM_LOG("input: stream %s (host_physics=%d hand_off=%d handed=%d input_on_demand=%d); capture drained",
                    sending ? "active" : "suppressed", HostPhysics() ? 1 : 0, handOff ? 1 : 0,
                    MyFighterHanded() ? 1 : 0, cfg_.inputOnDemand ? 1 : 0);
            inputSending_ = sending;
        }
        if (!sending) return;
        net_->Send(hostPeer_, kChanUnreliable, Encode(frame), false);
        ++inputsTx_;
    }
    // Host: while a client holds my fighter, what I press is played there, as a client's Input is on the host.
    void HostSendOwnInput(float dt) {
        if (!inputCadence_.Due(dt, cfg_.inputHz)) return;
        RelayInput r; r.entity = HostEntity(); r.frame = TakeInputFrame();   // taken always: no deltas pile up meanwhile
        if (!ownLeased_ && MyWillieLive()) SendInputBatch(HostEntity(), r.frame);   // rev 42
        if (!MyFighterHanded() || !net_) return;
        if (std::optional<uint32_t> to = PeerOfSlot(leases_.Holder(r.entity))) { net_->Send(*to, kChanUnreliable, Encode(r), false); ++inputsTx_; }
    }
    InputFrame TakeInputFrame() {
        InputFrame f = capture_.Take(NowMs());
        float sens = 1.f; bool invert = false;   // my look settings, not the host's (sync audit item 16; DriveRemoteFighter)
        if (adapter_.MouseLook(sens, invert)) {
            float& x = f.axes[size_t(Axis::TurnMouse)];
            float& y = f.axes[size_t(Axis::LookMouse)];
            x = std::clamp(x * sens, -kAxisLimit, kAxisLimit);
            y = std::clamp(y * (invert ? -sens : sens), -kAxisLimit, kAxisLimit);
        }
        adapter_.ControlRotation(0, f.controlYaw, f.controlPitch);
        f.lockTarget = HostPhysics() && !IsHost() ? lockTarget_ : 0;
        return f;
    }

    // Willie_BP normally refreshes Current Control Rotation in its tick. The replica skips that tick but the
    // native look handlers still use the cached value to limit yaw relative to the pelvis (#4888).
    void ReplicaCamera(UObject* me, float dt, float& yaw, float& pitch) {
        if (cfg_.hostInputRecovery && replicaLook_.NeedsInput() && !lockTarget_ && !spectating_ && !ownDeadPending_
            && !seekerHeld_.load() && !photoOn_.load() && !ui::MenuTyping() && !ui::PanelOpen() && !modPanel_
            && !adapter_.SettingsVisit().Active() && !loadoutVisit_ && GameWindowInput()) {
            float sens = 1.f; bool invert = false;
            adapter_.MouseLook(sens, invert);
            float y = yaw, p = pitch;
            if (replicaLook_.Step(y, p, sens, invert, dt)) {
                if (adapter_.GameScreenOpen() || adapter_.IsDead(me) || !adapter_.SetControlRotation(0, y, p)) {
                    replicaLook_ = {};
                } else {
                    yaw = y; pitch = p;
                    if (!lookRecoveryLogged_) {
                        HSM_LOG("client: recovered stalled host-physics camera input");
                        lookRecoveryLogged_ = true;
                    }
                }
            }
        } else replicaLook_ = {};
        if (FRotator* current = Field<FRotator>(me, "Current Control Rotation")) *current = FRotator{pitch, yaw, 0};
    }

    // Host physics, client side: the game's lock-on (sync/hsm_lockon.h) for my replica, whose own tick, where the game
    // runs it, is blocked; the host's copy of my fighter has none (Adapter::KeepRemoteFighter). Guarding with the camera
    // lock on, the camera turns towards the fighter in front; the host gets my yaw as always, so my fighter turns with it
    // on every screen, and the frame names the target for the host's log.
    void ClientLockOn(UObject* me, float dt) {
        bool camera = false, fallen = false;
        if (cfg_.hostLockOn) {
            if (UObject* gi = adapter_.GameInstance()) GetBool(gi, "Camera Lock On", camera);
            GetBool(me, "Fallen", fallen);
        }
        const double* strength = Field<double>(me, "Lock on Strength");
        const uint32_t guards = (1u << size_t(Action::GuardLeft)) | (1u << size_t(Action::GuardRight));
        const bool active = cfg_.hostLockOn && lockon::Active(camera, (capture_.buttons() & guards) != 0, fallen, strength ? *strength : 0.0);
        float yaw = 0, pitch = 0;
        const bool haveRot = adapter_.ControlRotation(0, yaw, pitch);
        if (haveRot) ReplicaCamera(me, dt, yaw, pitch);
        else replicaLook_ = {};
        if (lock_.Due(active && haveRot, double(dt) * 1000.0)) {
            uint8_t found = 0;
            FVector body{}, eye{};
            if (adapter_.BoneLocation(me, "spine_05", body) && adapter_.CameraLocation(eye)) {
                std::vector<lockon::Candidate> cands;
                const bool ff = IsHost() ? match_.config().friendlyFire : info_.friendlyFire;
                const int8_t myTeam = KnownTeam(world_.myEntity());
                for (uint8_t e = 1; e <= kMaxWillies; ++e) {
                    UObject* w = e == world_.myEntity() ? nullptr : standIns_.ActorOf(e);
                    bool down = false;
                    FVector at{};
                    if (!w || adapter_.IsDead(w) || (GetBool(w, "Fallen", down) && down) || !adapter_.BoneLocation(w, "spine_05", at)) continue;   // a fallen fighter's beacon is off
                    // Downed, knocked out or at 0 health: the stand-in's beacon is off too (owner_sync.cpp, downShown: dead || flags & 6 || health <= 0).
                    if (const VitalsMsg* v = standIns_.Vitals(e); v && ((v->flags & 1u) != 0 || (v->flags & 6u) != 0 || v->health <= 0.f)) continue;
                    if (!HitAllowed(true, myTeam, KnownTeam(e), ff)) continue;   // a teammate with friendly fire off is no target
                    cands.push_back({e, {at.x, at.y, at.z}});
                }
                found = lockon::Pick({body.x, body.y, body.z}, {eye.x, eye.y, eye.z}, lockon::Forward({yaw, pitch}), cands);
            }
            lock_.Found(found);
        }
        if (const uint8_t t = lock_.target()) {
            UObject* w = standIns_.ActorOf(t);
            FVector head{}, at{};
            if (!w || !adapter_.BoneLocation(me, "head", head) || !adapter_.BoneLocation(w, "spine_05", at)) lock_.Drop();
            else {
                const lockon::Rot r = lockon::Slew({yaw, pitch}, {head.x, head.y, head.z}, {at.x, at.y, at.z}, double(dt), strength ? *strength : 0.0);
                adapter_.SetControlRotation(0, float(r.yaw), float(r.pitch));
            }
        }
        if (lock_.target() != lockTarget_) {
            lockTarget_ = lock_.target();
            if (lockTarget_) HSM_LOG("client: lock-on on (target e%u)", lockTarget_); else HSM_LOG("client: lock-on off");
        }
    }

    // Host physics, client side: nothing is simulated here. My fighter is a replica like every other (its tick blocked,
    // moved onto the host's stream of it); what I press goes to the host.
    void ClientReplicaTick(UObject* me, float dt) {
        const double now = game::SteadyNowMs();
        const uint8_t mine = world_.myEntity();
        if (me && mine && !ownDeadPending_ && standIns_.ActorOf(mine) != me) {
            replicaLook_ = {}; lookRecoveryLogged_ = false;
            standIns_.Detach(mine);
            standIns_.Attach(mine, me);
            // A new replica can inherit UI-only input on the initial spawn as well as on a respawn.
            if (cfg_.hostInputRecovery && !respawnInput_.Watching(NowMs())) respawnInput_.Arm(NowMs());
            HSM_LOG("client: my fighter is a replica of the host's (host physics)");
        }
        if (me && !hooksBound_ && adapter_.BindInputs(me)) BindClientInputHooks();
        if (me) adapter_.TickLookSensitivity(me, dt);   // its tick is blocked: the look axes would stay at 0 (#137)
        if (me) ClientLockOn(me, dt); else { replicaLook_ = {}; lock_.Drop(); lockTarget_ = 0; }
        SendInputs(dt);
        const std::vector<std::pair<uint8_t, UObject*>> none;
        Timed(kPumpServo, [&] { standIns_.Tick(adapter_, now, dt, {}); });
        Timed(kPumpClaims, [&] { claims_.Tick(now); });
        Timed(kPumpSevers, [&] { severs_.Tick(now, none); });
        Timed(kPumpGore, [&] { gore_.Tick(now); });
        Timed(kPumpGrabs, [&] { grabs_.Tick(now, dt, none); });
        chests_.Tick(now, StandInActors());
        boxes_.Tick(now, StandInActors(), none);
        Timed(kPumpProps, [&] { props_.Tick(now, none); });
        Timed(kPumpEquip, [&] { equip_.Tick(now, none); });
        fx_.Tick(claims_.BoltProbe());
    }

    void HostTick(float dt) {
        CrossbowTick();
        EndlessBoltsTick();
        InfectedTick();
        RouletteBodyTick();
        HideSeekBodyTick();
        SetMyWillie(inFight_ && localFighter_ && !SoloHere() ? adapter_.PlayerWillie(0) : nullptr);   // owner-authority checks read this, not the engine; not a Crypts run's player
        Timed(kPumpNet, [&] {
            NetEvent ev;
            while (net_->Poll(ev)) {
                if (ev.kind == NetEvent::Connected) { HSM_LOG("host: peer %u connected", ev.peer); helloWatch_.Connected(ev.peer, NowMs()); }
                else if (ev.kind == NetEvent::Disconnected) {
                    helloWatch_.Forget(ev.peer); helloWaiting_.erase(ev.peer);   // a rejoin logs again
                    poseLink_.ForgetPeer(ev.peer);
                    std::erase_if(pendingDrops_, [&](const auto& d) { return d.first == ev.peer; });
                    OnClientLeft(ev.peer);
                } else HostReceive(ev);
            }
        });
        if (peerMapDirty_) SendPeerMap();
        if (detourDirty_) SendRouteTables();
        // Steam peers have no transport timeout: a joined peer silent for 15 s is gone (N6).
        // Clients without the keep-alive are only timed in fight levels, while they have a live fighter (public #8, #9, #10).
        const auto streams = [this](uint32_t peer) {
            auto it = peers_.find(peer);
            return it != peers_.end() && (match_.phase() == MatchPhase::Idle || match_.Alive(Roster::EntityForSlot(it->second.slot)));
        };
        for (uint32_t peer : peerSilence_.Expired(NowMs(), FighterLevel(), streams)) {
            auto it = peers_.find(peer);
            if (it == peers_.end() || (it->second.key >> 63)) continue;
            HSM_LOG("host: steam peer %u silent for %u s; dropping slot %u", peer, PeerSilenceMonitor::kSilentMs / 1000, it->second.slot);
            net_->Disconnect(peer);
            OnClientLeft(peer);
        }
        // M5: a peer that connected and sent no Hello holds a slot for nothing — unless it is still a Steam lobby
        // member: a slow join's Hello arrives after kHelloMs and the drop would abort its rendezvous for good (#708).
        std::vector<uint32_t> reArmed;
        for (uint32_t peer : helloWatch_.Expired(NowMs(), [this](uint32_t p) { return LobbyMemberStillJoining(p); }, &reArmed)) {
            if (peers_.count(peer)) continue;
            if (std::find(reArmed.begin(), reArmed.end(), peer) != reArmed.end()) {
                if (helloWaiting_.insert(peer).second)
                    HSM_LOG("host: peer %u sent no Hello within %u s but is still in the lobby; waiting", peer, HelloWatch::kHelloMs / 1000);
                continue;
            }
            HSM_LOG("host: peer %u sent no Hello within %u s of connecting; dropping it", peer, HelloWatch::kHelloMs / 1000);
            net_->Disconnect(peer);
        }
        for (uint8_t slot : reservations_.Expire(NowMs())) {
            bool back = std::any_of(peers_.begin(), peers_.end(), [&](const auto& kv) { return kv.second.slot == slot; });
            if (const RosterMember* m = roster_.BySlot(slot); m && !back) { HSM_LOG("host: slot %u did not rejoin in time", slot); RemoveMember(slot, m->key); }
        }
        ModerationTick();
        ModRulesTick();
        ProgVoteTick();
        if (IsServer()) { ServerFlowTick(); ServerAnchorTick(); }
        if (director_.fight()) SpawnDue();
        HostGatherTick();
        Timed(kPumpMatch, [&] { HostMatchTick(); });
        OwnerHostTick(dt);
    }

    // Owner sync, host side: stream its own fighter and its bots, drive every client's stand-in, keep the line warm.
    // Severs, stuck blades and gore (phase 4a) ride on claims and vitals; grabs and dropped weapons (phase 4b) ride on
    // GrabState and ObjectSync's leases; level props on the host's census and the same leases.
    void OwnerHostTick(float dt) {
        const double now = game::SteadyNowMs();
        std::vector<std::pair<uint8_t, UObject*>> owned;
        UObject* me = MyWillieLive();
        OwnHandOffTick(me, HostEntity());
        if (me && ownLeased_) adapter_.TickLookSensitivity(me, dt);   // a replica while a client holds it: its tick is blocked
        if (me && !hooksBound_ && adapter_.BindInputs(me)) BindClientInputHooks();
        HostInputDelayTick(me);
        HostSendOwnInput(dt);
        if (me && !ownLeased_) owned.push_back({HostEntity(), me});
        for (auto& [e, ref] : bots_) if (adapter_.StillValid(ref.obj, ref.index)) owned.push_back({e, ref.obj});
        Timed(kPumpHandOff, [&] { HandOffTick(now); });
        // Host physics: every client's fighter is simulated here, from its input, and streamed like the host's own; a
        // hand-off: those held here, for now.
        if (HostPhysics() || leases_.Any()) {
            Timed(kPumpDrive, [&] {
                for (uint8_t slot = 1; slot < kMaxFighters; ++slot)
                    if (UObject* w = HostDrives(Roster::EntityForSlot(slot)) &&
                                     (HostPhysics() || taken_[Roster::EntityForSlot(slot)]) ? FighterActor(slot) : nullptr) {
                        DriveFighter(fighters_[slot].input, w, dt);
                        owned.push_back({Roster::EntityForSlot(slot), w});
                        if (!HostPhysics()) ++heldDrives_[Roster::EntityForSlot(slot)];
                    }
            });
            if (owned.size() > 1 && now >= nextListenerMs_) {   // a client's fighter took my audio listener (item 17)
                nextListenerMs_ = now + 500.0;
                if (UObject* me = MyWillieLive()) adapter_.KeepAudioListener(me);
            }
        }
        Timed(kPumpStreams, [&] { StreamOwned(now, dt, owned); });   // rev 42: late_send moves it after the physics step
        Timed(kPumpServo, [&] {
            standIns_.Tick(adapter_, now, dt, OwnedPelvises(owned));
            ShadowTimelines(now);
            RecoverLostStandIns(now);
        });
        Timed(kPumpClaims, [&] { claims_.Tick(now); });
        Timed(kPumpSevers, [&] { severs_.Tick(now, owned); });
        Timed(kPumpGore, [&] { gore_.Tick(now); });
        Timed(kPumpGrabs, [&] { grabs_.Tick(now, dt, owned); });
        chests_.Tick(now, StandInActors());
        boxes_.Tick(now, StandInActors(), owned);
        Timed(kPumpProps, [&] { props_.Tick(now, owned); });
        Timed(kPumpEquip, [&] { equip_.Tick(now, owned); });
        fx_.Tick(claims_.BoltProbe());
        if (!peers_.empty() && NowMs() >= nextKeepAlive_) {
            nextKeepAlive_ = NowMs() + kKeepAliveMs;
            net_->Broadcast(kChanUnreliable, EncodePing(NowMs(), false), false);
        }
    }

    // Owner sync, host: a client's stand-in the game destroyed while the client is still live is spawned again where it
    // was announced (at most every RecreateLimiter::kRetryMs); the servo then snaps it onto the client's stream.
    void RecoverLostStandIns(double now) {
        if (!FighterLevel()) return;
        // #3906: a stand-in whose bodies left the world (NaN) is destroyed and recorded as lost just below, then made again.
        for (const uint8_t e : standIns_.TakeDiverged()) {
            const uint8_t slot = uint8_t(e - 1);   // Roster::EntityForSlot is slot + 1
            if (slot < 1 || slot >= kMaxFighters || !fighters_[slot].actor.obj || HostDrives(e)) continue;
            HSM_LOG("host: entity %u's stand-in left the world; destroying it to re-create it", e);
            // Quarantine can keep the retired actor engine-valid long after it stops simulating.
            DespawnFighter(slot, false);   // same life, including an unconsumed crossbow gift
            lostSlots_.insert(slot);
        }
        for (uint8_t slot = 1; slot < kMaxFighters; ++slot) if (fighters_[slot].actor.obj) FighterActor(slot);   // records losses
        for (auto it = lostSlots_.begin(); it != lostSlots_.end();) {
            const uint8_t slot = *it, e = Roster::EntityForSlot(slot);
            const Spawn* sp = director_.ReservedSpawn(e, false);
            if (!roster_.BySlot(slot) || !sp || fighters_[slot].actor.obj) { it = lostSlots_.erase(it); continue; }
            if (!spawnPace_.Ready(NowMs())) break;
            if (!recreate_.Allow(e, now)) { ++it; continue; }
            game::Adapter::SpawnOptions o; o.blob = sp->blobId ? hostBlobs_.Get(sp->blobId) : nullptr;
            o.at = {sp->x, sp->y, sp->z}; o.yawDeg = sp->yaw; o.teamInt = TeamIntFor(sp->team, e); o.brain = HostDrives(e);
            o.fighterClass = (sp->flags & kSpawnZombie) ? FighterClassFor(false, false, true) : "Willie_BP_C";   // #561: the class as at the first spawn
            ApplyRole(o, e);
            const auto team = sp->team;   // an engine callback can change the live spawn list
            UObject* w = SpawnFighterNow(o);
            if (!w) { HSM_LOG("host: re-creating entity %u's stand-in failed; retrying", e); ++it; continue; }
            fighters_[slot].actor.Set(w);
            standIns_.Detach(e);
            if (!HostDrives(e)) standIns_.Attach(e, w);
            QueueTint(w, team);
            HSM_LOG("host: entity %u's stand-in was destroyed by the game; re-created", e);
            it = lostSlots_.erase(it);
        }
    }

    // Where the fighters simulated here stand: a stand-in is never snapped onto one of them.
    std::vector<sync::V3> OwnedPelvises(const std::vector<std::pair<uint8_t, UObject*>>& owned) const {
        std::vector<sync::V3> out;
        for (const auto& [e, w] : owned) if (sync::V3 p; streams_.PelvisOf(e, p)) out.push_back(p);
        return out;
    }

    std::vector<uint8_t> ConnectedSlots() const {
        std::vector<uint8_t> out{kHostSlot};
        for (const auto& [peer, p] : peers_) out.push_back(p.slot);
        return out;
    }
    std::optional<uint32_t> PeerOfSlot(uint8_t slot) const {
        for (const auto& [peer, p] : peers_) if (p.slot == slot) return peer;
        return std::nullopt;
    }

    // A Pose or Vitals from a client: kept only for an entity that client owns, applied to its stand-in here and relayed
    // as-is to every other client.
    void HostOwnerStream(const NetEvent& ev, const Peer& peer, MsgType t) {
        const uint8_t* d = ev.data.data(); size_t n = ev.data.size();
        if (t == MsgType::Pose) {
            PoseMsg m; sync::PoseFrame frame;
            VitalsMsg v;
            std::vector<uint8_t>& key = poseKeyMsg_;
            const auto in = poseLink_.ReceiveIf(ev.peer, d, n, game::SteadyNowMs(), key, m, v, [&](const PoseMsg& pose) {
                return MayStream(peer.slot, pose.entity, leases_.holders()) && pose.epoch == leases_.Epoch(pose.entity);
            });
            if ((in != PoseDeltaLink::In::Key && in != PoseDeltaLink::In::Delta) || !DecodePoseBody(key.data(), m, frame, &poseIds_)) { ++streamsDropped_; return; }   // rev 57: the identity cache only hears who may stream
            standIns_.OnPose(m, frame, ArrivalMs(ev));
            if (v.entity && standIns_.OnPoseVitals(m, frame.tsMs, v)) {
                gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
                severs_.OnVitals(v, game::SteadyNowMs());
                NoteVitals(v);
                VoiceVitals(v);
            }
        } else {
            VitalsMsg v;
            if (!Decode(d, n, v) || !MayStream(peer.slot, v.entity, leases_.holders()) || v.epoch != leases_.Epoch(v.entity)) { ++streamsDropped_; return; }
            standIns_.OnVitals(v);
            gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
            severs_.OnVitals(v, game::SteadyNowMs());
            NoteVitals(v);
            VoiceVitals(v);
        }
        if (t == MsgType::Pose) { RelayToClients(peer.slot, poseKeyMsg_, kChanUnreliable, false, true, true); return; }   // rev 58: each client its own delta
        RelayToClients(peer.slot, ev.data, kChanUnreliable, false, true);
    }

    // Host: `data` as it came, to every other connected client, on `chan`. skipMesh: a client that hears this sender directly
    // (its MeshHeard mask) is skipped; with mesh off every mask is 0 and all get it. One pass over peers_ gives the connected
    // slots and each slot's peer (the first, as PeerOfSlot): no vectors and no peers_ scan per target, on the host's busiest
    // paths (every client's every Pose, BodyState and grab refresh). Only unreliable repeats of a state stream may skip by
    // mesh: a client's direct copy of a reliable event is not tracked by the mask, so those go to everyone (the receiver
    // applies the second copy once, MeshDedupe / newest-wins).
    // poseDelta (rev 58): data is a Pose with its key frame payload; each client gets it coded against its own acknowledgement.
    void RelayToClients(uint8_t fromSlot, const std::vector<uint8_t>& data, uint8_t chan, bool reliable, bool skipMesh, bool poseDelta = false) {
        static const MeshMasks kNoMeshMasks;
        // Receive already saved this baseline. A duel or a fully connected mesh may have no relay targets.
        bool prepared = false;
        double now = 0;
        auto payloadFor = [&](uint32_t p) -> const std::vector<uint8_t>& {
            if (poseDelta && !prepared) {
                poseDelta = poseLink_.Prepare(data);
                prepared = true;
                now = game::SteadyNowMs();
            }
            return poseDelta ? poseLink_.For(p, now) : data;
        };
        uint32_t connected = 1u << kHostSlot;
        std::array<uint32_t, kMaxFighters> peerOf{};
        bool slotPastRoster = false;
        for (const auto& [pid, p] : peers_) {
            if (p.slot >= kMaxFighters) { slotPastRoster = true; break; }
            if (!(connected >> p.slot & 1u)) { connected |= 1u << p.slot; peerOf[p.slot] = pid; }
        }
        if (slotPastRoster) {   // never in a session: the general path
            const std::vector<uint8_t> all = ConnectedSlots();
            const std::vector<uint8_t> to = skipMesh ? RelayTargets(fromSlot, all, meshMasks_) : RelayTargets(fromSlot, all);
            if (skipMesh) meshRelaySkipped_ += uint32_t(RelayTargets(fromSlot, all).size() - to.size());
            for (uint8_t slot : to)
                if (std::optional<uint32_t> p = PeerOfSlot(slot)) net_->Send(*p, chan, payloadFor(*p), reliable);
            return;
        }
        uint32_t all = 0;
        const uint32_t to = skipMesh ? RelayTargetMask(fromSlot, connected, meshMasks_, &all) : RelayTargetMask(fromSlot, connected, kNoMeshMasks, &all);
        if (skipMesh) meshRelaySkipped_ += uint32_t(std::popcount(all) - std::popcount(to));
        for (uint32_t m = to; m != 0; m &= m - 1) { const uint32_t p = peerOf[size_t(std::countr_zero(m))]; net_->Send(p, chan, payloadFor(p), reliable); }
    }

    // ------------------------------------------------------------------ mesh (host side)
    // Offered only on a Steam lobby with owner sync.
    bool MeshHost() const { return cfg_.mesh && steamNet_; }
    // The PeerMap goes out for the mesh and for per-player pings (peer_ping=1, on with the mesh off).
    bool PeerMapHost() const { return steamNet_ && (cfg_.mesh || cfg_.peerPing); }

    // A client joined, left or was dropped: its own report is void, nobody hears it any more, and the clients get a new map.
    void MeshRosterChanged(uint8_t slot) {
        if (!PeerMapHost()) return;
        meshMasks_.Reset(slot);
        pingTables_.erase(slot);
        routeLinks_.Forget(slot); routePlanner_.Forget(slot);
        pairKeys_.Forget(slot);   // a returning player gets new keys
        peerMapDirty_ = true;
        if (DetourHost()) detourDirty_ = true;
    }

    // Every joined Steam client's slot and SteamID, to every joined client (each skips its own entry).
    void SendPeerMap() {
        peerMapDirty_ = false;
        if (!PeerMapHost()) return;
        std::vector<PeerMapEntry> all;
        for (const auto& [peer, p] : peers_) if (!(p.key >> 63)) all.push_back({p.slot, p.key});
        const PeerMapMsg m = MakePeerMap(all);
        const std::vector<uint8_t> msg = Encode(m);
        for (const auto& [peer, p] : peers_) net_->Send(peer, kChanReliable, msg, true);
        HSM_LOG("host: mesh: peer map of %zu sent to %zu clients", m.peers.size(), peers_.size());
    }

    // The life of a client-owned fighter as its owner's vitals tell it: the host's fallback when a DeathReport is missing.
    void NoteVitals(const VitalsMsg& v) {
        OwnerLife& l = lives_[v.entity];
        if (!(v.flags & 1)) { l.aliveSeen = true; l.deadSince = 0; }
        else if (l.aliveSeen && !l.deadSince) l.deadSince = std::max(NowMs(), 1u);
    }

    // Body lives (rev 19): the Spawn.life of an entity's current body as this machine knows it (0 = unknown).
    uint8_t LifeOf(uint8_t e) const { return IsHost() ? lifeBook_.Current(e) : (e <= kMaxWillies ? clientLife_[e] : uint8_t(0)); }
    // A claim or report that names an older body of the victim: dropped (logged for the first few, counted).
    bool StaleLife(uint8_t victim, uint8_t claimed) {
        if (LifeCurrent(claimed, LifeOf(victim))) return false;
        if (++staleLife_ <= 3) HSM_LOG("session: dropped a claim against an old body of entity %u (life %u, now %u)", victim, claimed, LifeOf(victim));
        return true;
    }

    // A claim made on the host (senderSlot 0) or received from a client: checked against who owns what and the
    // friendly-fire rule, credited for the kill log, then replayed by the victim's owner and shown to everyone else.
    void RouteHostClaim(uint8_t senderSlot, const combat::HitClaim& c, double arrivalMs) {
        if (StaleLife(c.victim, c.victimLife)) return;
        const ClaimRoute r = RouteClaim(senderSlot, c.attacker, c.victim, ConnectedSlots(), leases_.holders());
        if (!r.accept || !HitAllowed(true, KnownTeam(c.attacker), KnownTeam(c.victim), match_.config().friendlyFire)) { ++claimsRejected_; return; }
        kills_.OnHit(c.victim, c.attacker, NowMs());
        draw_.OnHit(c.attacker, NowMs());
        TagNoteHit(c.attacker, c.victim);
        if (r.replaySlot == kHostSlot) claims_.Replay(c, game::SteadyNowMs(), arrivalMs);
        else if (std::optional<uint32_t> to = PeerOfSlot(r.replaySlot)) net_->Send(*to, kChanReliable, Encode(HitClaimMsg{c}), true);
        if (!r.fxSlots.empty()) {
            const std::vector<uint8_t> fx = Encode(HitFxMsg{c});
            for (uint8_t slot : r.fxSlots) if (std::optional<uint32_t> to = PeerOfSlot(slot)) net_->Send(*to, kChanReliable, fx, true);
        }
        if (r.hostFx) claims_.Effect(c);
    }

    // A sever made on the host or received from a client, routed as its blow is: the victim's owner replays it on its
    // own fighter; every other machine keeps it until that owner's vitals confirm the part (the attacker kept its own).
    void RouteHostSever(uint8_t senderSlot, const combat::SeverClaim& c, double arrivalMs) {
        if (StaleLife(c.victim, c.victimLife)) return;
        const ClaimRoute r = RouteClaim(senderSlot, c.attacker, c.victim, ConnectedSlots(), leases_.holders());
        if (!r.accept || !HitAllowed(true, KnownTeam(c.attacker), KnownTeam(c.victim), match_.config().friendlyFire)) { ++claimsRejected_; return; }
        const double now = game::SteadyNowMs();
        const std::vector<uint8_t> msg = Encode(combat::SeverClaimMsg{c});
        if (r.replaySlot == kHostSlot) severs_.Replay(c, now, arrivalMs);
        else if (std::optional<uint32_t> to = PeerOfSlot(r.replaySlot)) net_->Send(*to, kChanReliable, msg, true);
        for (uint8_t slot : r.fxSlots) if (std::optional<uint32_t> to = PeerOfSlot(slot)) net_->Send(*to, kChanReliable, msg, true);
        if (r.hostFx) severs_.Remember(c, now);
    }

    // A sever the owner's fighter took natively (combat::SeverNoticeMsg; the sender owns that fighter): every other
    // machine keeps it as it keeps a claim, until the owner's vitals confirm the part. Nobody replays it.
    void RouteHostNotice(uint8_t senderSlot, const combat::SeverClaim& c) {
        const std::vector<uint8_t> msg = Encode(combat::SeverNoticeMsg{c});
        for (uint8_t slot : RelayTargets(senderSlot, ConnectedSlots()))
            if (std::optional<uint32_t> to = PeerOfSlot(slot)) net_->Send(*to, kChanReliable, msg, true);
        if (senderSlot != kHostSlot) severs_.Remember(c, game::SteadyNowMs());
    }

    // A blade stuck in / freed from a stand-in: only the victim's owner holds it. A release always passes, so a blade
    // stuck before the friendly-fire rule changed is still let go.
    void RouteHostStuck(uint8_t senderSlot, const combat::StuckBladeMsg& m) {
        const ClaimRoute r = RouteClaim(senderSlot, m.attacker, m.victim, ConnectedSlots(), leases_.holders());
        if (!r.accept || (m.stuck && !HitAllowed(true, KnownTeam(m.attacker), KnownTeam(m.victim), match_.config().friendlyFire))) { ++claimsRejected_; return; }
        if (r.replaySlot == kHostSlot) severs_.OnStuck(m, game::SteadyNowMs());
        else if (std::optional<uint32_t> to = PeerOfSlot(r.replaySlot)) net_->Send(*to, kChanReliable, Encode(m), true);
    }

    // Sync audit T3 (hsm_remote.h): a write the game made on a stand-in here, for the fighter's owner. Under host physics
    // nothing is a stand-in of a simulated fighter, so nothing is sent.
    void SendRemote(const sync::RemoteWriteMsg& m) {
        if (HostPhysics()) return;
        if (IsHost()) RouteHostRemote(kHostSlot, m);
        else if (net_ && hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(m), true);
    }
    // The sender owns `from` (checked on receipt); the write goes to the target's owner alone, never back to the sender.
    // `reliable` is the channel it came in on: the unreliable copy of a knock (combat_copies) goes on unreliably, so it still
    // skips the resend wait it exists for (P0-8). A host-made write is reliable (its own copy goes direct, SendDeflect).
    void RouteHostRemote(uint8_t senderSlot, const sync::RemoteWriteMsg& m, bool reliable = true) {
        if (m.kind == sync::RemoteKind::Talk) {   // for the bots, which are here; the host's own lines reach them natively
            if (senderSlot != kHostSlot) ApplyTalk(m);
            return;
        }
        const uint8_t owner = OwnerSlotOf(m.target, leases_.holders());
        if (owner == 0xFF || owner == senderSlot) { ++remoteDropped_; return; }
        if (owner == kHostSlot) ApplyRemote(m);
        else if (std::optional<uint32_t> to = PeerOfSlot(owner); to && net_) net_->Send(*to, reliable ? kChanReliable : kChanUnreliable, Encode(m), reliable);
    }
    // The owner makes the write on its own fighter, after its own checks: a push as it came (Decode capped it), a revive
    // only from a teammate (Team Int, as Get_Up_Pal tests it, here) and once a second, a let-go only of that hold.
    // A client's fighter spoke at m.target on its screen: its stand-in here says it to the bots (Adapter::TalkAt), at most
    // one line per speaker per kTalkEveryMs.
    void ApplyTalk(const sync::RemoteWriteMsg& m) {
        UObject* const speaker = standIns_.ActorOf(m.from);
        UObject* heard = OwnedActorOf(m.target);
        if (!heard) heard = standIns_.ActorOf(m.target);
        if (!speaker || !heard || !talkGate_.Allow(m.from, game::SteadyNowMs()) || !adapter_.TalkAt(speaker, heard, m.vec.x, m.vec.y)) {
            ++remoteDropped_;
            return;
        }
        ++remoteApplied_;
        if (++talksApplied_ <= 20)
            HSM_LOG("session: e%u spoke at e%u (aggression %.2f, fear %.2f): Func Talk to Others on its stand-in here", m.from, m.target,
                    m.vec.x, m.vec.y);
    }
    void ApplyRemote(const sync::RemoteWriteMsg& m) {
        if (m.kind == sync::RemoteKind::Talk) { ++remoteDropped_; return; }   // the host's alone (RouteHostRemote)
        UObject* me = OwnedActorOf(m.target);
        if (!me) { ++remoteDropped_; return; }
        bool done = false;
        switch (m.kind) {
            case sync::RemoteKind::Push:
                done = adapter_.Push(me, sync::kPoseBoneNames[m.bone], FVector{ m.vec.x, m.vec.y, m.vec.z });
                break;
            case sync::RemoteKind::Revive: {
                UObject* pal = standIns_.ActorOf(m.from);
                const int32_t* theirs = pal ? Field<int32_t>(pal, "Team Int") : nullptr;
                const int32_t* mine = Field<int32_t>(me, "Team Int");
                bool downed = false;
                GetBool(me, "Downed", downed);
                if (!theirs || !mine || *theirs != *mine || *mine == 0 || downed || !remoteGate_.Revive(m.target, game::SteadyNowMs())) break;
                adapter_.Revive(me);
                done = true;
                HSM_LOG("session: e%u helped up by e%u (Get Up, Pal on its machine)", m.target, m.from);
                break;
            }
            case sync::RemoteKind::GrabBreak:
                grabs_.OnBreak(me, m.from, m.bone);
                done = true;
                break;
            case sync::RemoteKind::Deflect:   // rev 42: a clash on the sender's screen knocks my real weapon too
                if (!DeflectFresh(m)) break;   // combat_copies: the second copy of a knock
                done = adapter_.PushWeapon(me, m.bone, FVector{ m.vec.x, m.vec.y, m.vec.z });
                break;
            case sync::RemoteKind::Press:     // rev 44: a hold on my wound stops its blood here, where my bleeding is counted
                if (!standIns_.ActorOf(m.from)) break;
                done = adapter_.PressWound(me, sync::kPoseBoneNames[m.bone], FVector{ m.vec.x, m.vec.y, m.vec.z });
                if (done && ++pressesApplied_ <= 20)
                    HSM_LOG("session: e%u presses my e%u's %s: Heal and Restore run here", m.from, m.target, sync::kPoseBoneNames[m.bone]);
                break;
            case sync::RemoteKind::Talk: break;
        }
        if (done) ++remoteApplied_;
        else ++remoteDropped_;
    }

    UObject* FighterActor(uint8_t slot) {
        if (slot == 0) return InFightLevel() && localFighter_ ? adapter_.PlayerWillie(0) : nullptr;
        ActorRef& a = fighters_[slot].actor;
        if (a.obj && !adapter_.StillValid(a.obj, a.index)) {
            HSM_LOG("host: fighter in slot %u was destroyed by the game", slot);
            a.Clear();
            lostSlots_.insert(slot);   // its stand-in is spawned again (RecoverLostStandIns)
        }
        return a.obj;
    }

    // The game's lock-on and "pal" checks compare Team Int (equal and non-zero = allies). Allies get the local
    // player's 1; enemies a distinct non-zero value per team, or per fighter when there are no teams.
    int TeamIntFor(int8_t team, uint8_t entity) {
        int8_t mine = kNoTeam;
        if (IsHost()) mine = TeamOfSlot(0);
        else if (const Spawn* own = world_.Find(world_.myEntity())) mine = own->team;
        if (team != kNoTeam && team == mine) return 1;
        return team != kNoTeam ? 10 + team : 2 + entity;
    }

    // True while the peer's Steam player is still in our lobby: its session is a slow join in progress, not a squatter.
    bool LobbyMemberStillJoining(uint32_t peer) {
        if (!steamNet_ || !lobby_.InLobby()) return false;
        const uint64_t id = steamNet_->SteamOf(peer);
        if (!id) return false;
        for (const game::LobbyMember& m : lobby_.members()) if (m.id == id) return true;
        return false;
    }

    // Free Mode keeps respawning its foes onto the spawn points our fighters use; once the level's spawn has run
    // (our fighter exists) the foe count goes to 0 for the rest of the fight. The player's own value comes back on
    // the next non-fight level or when the session ends.
    void RememberFoes() { if (savedFoes_ < 0) savedFoes_ = adapter_.FreeModeFoes(); }
    void StopStockFoes() {
        if (foesStopped_ || !FighterLevel() || IsBotFormatHere()) return;
        foesStopped_ = true;
        adapter_.SetFreeModeFoes(0);
        HSM_LOG("session: stock Free Mode foes stopped for this fight");
    }
    void RestoreFoes() { if (savedFoes_ >= 0) { adapter_.SetFreeModeFoes(savedFoes_); savedFoes_ = -1; } }
    bool IsBotFormatHere() const { return IsHost() ? IsBotFormat(match_.config().format) || adoptStock_ : IsBotFormat(Format(info_.format)); }

    // The point spawns are placed around: the host's own fighter, or on role=server the stock pawn's place captured before
    // the pawn was stripped (ServerAnchorTick). False while there is none yet.
    bool HostAnchor(FVector& pos, AnchorKind& kind) {
        if (!IsServer()) {
            UObject* host = adapter_.PlayerWillie(0);
            if (!host) return false;
            pos = adapter_.ActorLocation(host); kind = AnchorKind::StockPawn;
            return true;
        }
        if (!serverAnchor_) return false;
        pos = *serverAnchor_; kind = serverAnchorKind_;
        return true;
    }

    // role=server: capture the stock pawn's place the first tick it exists in a fighter level. Without one, from 3 s after the
    // level loaded the sources of hsm_spawn_anchor.h decide (spawners, PlayerStart, navmesh, a traced floor; the origin after
    // 20 s), a pass a second; the source used is logged once. Then the pawn is stripped so no fighter stands in the arena.
    void ServerAnchorTick() {
        if (!IsServer() || !FighterLevel()) return;
        const uint32_t now = NowMs();
        UObject* pawn = adapter_.PlayerWillie(0);
        if (pawn && !serverPawnSeenAt_) serverPawnSeenAt_ = now ? now : 1;   // also one that turns up after another source anchored
        if (!serverAnchor_ && pawn) {
            const FVector v = adapter_.ActorLocation(pawn);
            serverAnchor_ = v; serverAnchorKind_ = AnchorKind::StockPawn;
            HSM_LOG("server: spawn anchor %.0f %.0f %.0f from the stock pawn in %s", v.x, v.y, v.z, currentLevel_.c_str());
        }
        if (!serverAnchor_ && anchorSearch_.Due(now)) {
            anchorSearch_.Passed(now);
            const std::vector<UObject*>& ignore = SpawnIgnore();
            AnchorSources src;
            src.spawners = [&] { return SpawnerPoints(ignore); };
            src.playerStarts = [&] {
                std::vector<Point3> out;
                for (const FVector& v : adapter_.PlayerStarts()) out.push_back({v.x, v.y, v.z});
                return out;
            };
            src.navmesh = [&]() -> std::optional<Point3> {
                FVector v;
                if (adapter_.NavigablePoint(v)) return Point3{v.x, v.y, v.z};
                return std::nullopt;
            };
            src.floor = [&]() -> std::optional<Point3> {
                FVector v;
                if (adapter_.StaticMeshFloor(ignore, v)) return Point3{v.x, v.y, v.z};
                return std::nullopt;
            };
            const SpawnAnchor a = SearchAnchor(src, anchorSearch_.GiveUp(now));
            if (a.kind != AnchorKind::None) {
                static const char* const kSource[] = {"the stock pawn", "a level spawner", "a PlayerStart", "a navmesh point", "a traced floor",
                                                      "the level origin (nothing else answered in time)"};
                serverAnchor_ = FVector{a.pos.x, a.pos.y, a.pos.z}; serverAnchorKind_ = a.kind;
                HSM_LOG("server: spawn anchor %.0f %.0f %.0f from %s in %s (no stock pawn; pass %u)", a.pos.x, a.pos.y, a.pos.z,
                        kSource[size_t(a.kind)], currentLevel_.c_str(), anchorSearch_.passes());
                if (a.kind == AnchorKind::Origin) HSM_LOG("server: WARNING %s has no pawn, spawner, PlayerStart, navmesh or static mesh floor; fighters are placed around the origin", currentLevel_.c_str());
            } else if (anchorSearch_.passes() == 1) HSM_LOG("server: no stock pawn and no spawner, PlayerStart, navmesh point or floor yet in %s; trying again each second", currentLevel_.c_str());
        }
        // The stock pawn goes 3 s after it was seen (the level start-up cleanup is over), once per second, at most 5 times.
        if (pawn && serverPawnSeenAt_ && now - serverPawnSeenAt_ >= 3000 && now - serverStripAt_ >= 1000 && serverStripped_ < 5) {
            serverStripAt_ = now; ++serverStripped_;
            HSM_LOG("server: stripping the stock pawn (%d)", serverStripped_);
            adapter_.DestroyFighter(pawn, ObjectIndex(pawn));
            if (serverStripped_ == 5) HSM_LOG("server: WARNING the stock flow keeps respawning a pawn; leaving it alone now");
        }
    }

    // Spawn height: the stock spawner put the host's body at the right height above its floor; every spawn point
    // gets that same height above the floor under it (spawner actors sit at varying heights, so players popped out of
    // the ground).
    // The trace looks through every fighter and what it carries (test 5: a respawn landed on top of the fighter standing
    // at the spot); the stand height is measured once per level and never below a standing fighter's (SaneStandOffset;
    // pre49 hosts read 86 cm and the Abyss -96 cm), so a spawn is never put in the floor it traced. Keep the marker height only when the destination has no floor trace.
    FVector Grounded(FVector at, const std::vector<UObject*>& ignore) {
        const double offset = SpawnStandHeight(groundOffset_, [&]() -> std::optional<double> {
            FVector hp; AnchorKind ak = AnchorKind::StockPawn;
            if (!HostAnchor(hp, ak)) return std::nullopt;
            if (ak != AnchorKind::StockPawn) {   // role=server without a stock pawn: a PlayerStart's height is not a stand height
                const double height = StandOffsetFor(ak, 0);
                HSM_LOG("server: no stock pawn to measure in %s; fighters stand %.0f cm above the floor", currentLevel_.c_str(), height);
                return height;
            }
            double fz;
            std::string hit;
            if (!adapter_.FloorZ(hp, ignore, fz, &hit)) return std::nullopt;
            const double raw = hp.z - fz;
            const double height = StandOffsetFor(AnchorKind::StockPawn, raw);
            if (height != raw)
                HSM_LOG("host: the floor under the host traced %.0f cm below it in %s (hit %s); fighters stand %.0f cm above the floor",
                        raw, currentLevel_.c_str(), hit.c_str(), height);
            else HSM_LOG("host: fighters stand %.0f cm above the floor in %s (hit %s)", height, currentLevel_.c_str(), hit.c_str());
            return height;
        });
        double fz;
        if (adapter_.FloorZ(at, ignore, fz)) {
            at.z = fz + offset;
            if (!groundOffset_) HSM_LOG("host: no host floor yet in %s; spawn at (%.0f, %.0f) %.0f cm above its floor", currentLevel_.c_str(), at.x, at.y, offset);
        }
        return at;
    }

    // What a spawn's floor traces look through (Adapter::BodiesAndGear). That walks the object array, so the spawns of
    // one Tick (a round start, a wave) share one walk; never kept past it (garbage collection runs between frames and
    // the engine dereferences the list), and a spawn outside Tick (a lobby button) walks on its own.
    const std::vector<UObject*>& SpawnIgnore() {
        if (spawnIgnoreState_ == SpawnIgnoreState::Cached) return spawnIgnore_;
        spawnIgnore_ = adapter_.BodiesAndGear();
        if (spawnIgnoreState_ == SpawnIgnoreState::InTick) spawnIgnoreState_ = SpawnIgnoreState::Cached;
        return spawnIgnore_;
    }
    // Every spawn goes through these: a body spawned this Tick is not in a list walked before it (Yard 2026-10-25: a
    // round start's respawn traced the floor through a list walked before the stand-in it replaced was spawned, hit that
    // stand-in's head and put the new one 157 cm up), so the next trace walks again.
    void SpawnedThisTick() { if (spawnIgnoreState_ == SpawnIgnoreState::Cached) spawnIgnoreState_ = SpawnIgnoreState::InTick; }
    UObject* SpawnFighterNow(const game::Adapter::SpawnOptions& o) {
        UObject* w = adapter_.SpawnFighter(o);
        SpawnedThisTick();
        spawnPace_.Note(NowMs());   // crash family J: the next held spawn waits spawn_gap_ms (hsm_spawn_pace.h)
        return w;
    }
    UObject* RespawnLocalNow(const game::Adapter::SpawnOptions& o) {
        UObject* w = adapter_.RespawnLocalPlayer(o);
        SpawnedThisTick();
        spawnPace_.Note(NowMs());   // never held itself, but the stand-ins after it wait
        if (w) { lastRespawnAt_ = NowMs(); respawnInput_.Arm(lastRespawnAt_); }   // #3490: the restore is repeated (match/hsm_input_mode.h)
        return w;
    }
    // #3490, at a respawn restore: what the controller had before it. Logged when something was off (the move or look
    // input ignored, the cursor shown with no chat) and, for the first respawns, at the 1 s one either way. Ignored move
    // or look input is reset (the mod never sets it; RespawnLocalPlayer resets it once).
    void RespawnInputCheck(int shot) {
        const game::Adapter::InputState s = adapter_.ReadInputState();
        if (!s.read) return;
        const bool off = s.moveIgnored || s.lookIgnored || (s.cursor && !s.captured);
        if (off || (shot == 1 && ++respawnStateLogs_ <= 10))
            HSM_LOG("session: input %u ms after the respawn: move %s, look %s, cursor %s%s", unsigned(NowMs() - lastRespawnAt_),
                    s.moveIgnored ? "IGNORED" : "ok", s.lookIgnored ? "IGNORED" : "ok", s.cursor ? "shown" : "hidden",
                    s.captured ? ", chat has the keyboard" : "");
        if (s.moveIgnored || s.lookIgnored) adapter_.ResetIgnoreInput();
    }
    // The game window is in front and neither the chat, the pause menu nor Fetch's keys have the keyboard: the mouse
    // and the keys read from the OS are the fighter's (or the spectate camera's).
    bool GameWindowInput() {
        if (ui::Typing() || adapter_.PauseMenuOpen() || game::fetchlink::KeysHeld()) return false;
        DWORD pid = 0;
        if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
        return pid == GetCurrentProcessId();
    }
    // #3490: for kRespawnWatchMs after a respawn, my living fighter's controller that reads no mouse movement gets game
    // input again, at most once a second (as SpectateCameraInput does for a spectator). A still mouse costs one
    // game-only call; none of the mod's screens that need a cursor or the keyboard is up.
    void RespawnInputWatch() {
        const uint32_t now = NowMs();
        if (!respawnInput_.Watching(now) || now - respawnWatchAt_ < 1000) return;
        UObject* own = adapter_.PlayerWillie(0);
        if (!own || adapter_.IsDead(own) || spectating_ || ownDeadPending_ || photoOn_.load()) return;
        if (ui::MenuTyping() || ui::PanelOpen() || modPanel_ || adapter_.SettingsVisit().Active() || loadoutVisit_ || !GameWindowInput()) return;
        game::MouseDelta m;
        if (!game::ReadMouse(adapter_, m) || m.dx != 0 || m.dy != 0) return;
        respawnWatchAt_ = now;
        if (adapter_.GameScreenOpen()) return;   // the weapon wheel is up (UI-only input by design): not a lost input mode
        adapter_.RestoreGameInput();
        if (++respawnWatchFixes_ <= 10)
            HSM_LOG("session: %u ms after the respawn the controller read no mouse movement; game input re-asserted", unsigned(now - lastRespawnAt_));
    }

    // The floor a spawn traces under p (FloorZ); nullopt for no floor, or a trap (the Pit's spikes).
    std::optional<double> SpawnFloor(const Point3& p, const std::vector<UObject*>& ignore) {
        double z;
        std::string hit;
        if (!adapter_.FloorZ({p.x, p.y, p.z}, ignore, z, &hit)) return std::nullopt;
        if (hit.find("Trap") != std::string::npos) return std::nullopt;
        return z;
    }

    // StandableSpot's engine checks of slot p around its centre c: a floor under the whole fighter within kSpotStepCm of
    // c's own (FootprintFits), and nothing in the way from c to p kWallProbeCm above c's floor (the Pit's fence).
    bool Stands(const Point3& c, const Point3& p, const std::vector<UObject*>& ignore) {
        const std::optional<double> cf = SpawnFloor(c, ignore);
        if (!FootprintFits(cf, p, [&](const Point3& q) { return SpawnFloor(q, ignore); })) return false;
        const double z = (cf ? *cf : c.z) + kWallProbeCm;
        return adapter_.LineClear({c.x, c.y, z}, {p.x, p.y, z}, ignore);
    }

    // The spot for `self` around c, from spread slot `first` on: clear of the other bodies, inside `area` and standable.
    // #4891: when no slot is clear and standable it takes the spawn point of `pool` farthest from the bodies, not c again (on the Pit
    // six fighters stacked on a spawner); the distance to the nearest body is logged.
    Point3 StandableNear(const Point3& c, uint8_t self, size_t first, const SpawnArea& area, const std::vector<UObject*>& ignore,
                         const std::vector<Point3>& pool) {
        size_t skipped = 0;
        const std::vector<Point3> bodies = BodiesExcept(self);
        const Point3 p = StandableSpotSpaced(c, bodies, first, kMinFighterGapCm, area,
                                             [&](const Point3& a, const Point3& b) { return Stands(a, b, ignore); }, pool, &skipped);
        double nearest = INFINITY;
        for (const Point3& b : bodies) nearest = std::min(nearest, std::sqrt(FlatDist2(p, b)));
        if (skipped)
            HSM_LOG("host: spawn of #%u near (%.0f, %.0f): %zu slot(s) passed over (outside the arena, no floor under a fighter or a wall "
                    "in the way); at (%.0f, %.0f)", self, c.x, c.y, skipped, p.x, p.y);
        HSM_LOG("host: spawn of #%u at (%.0f, %.0f), %s cm from the nearest body (%zu bodies)", self, p.x, p.y,
                bodies.empty() ? "no" : std::to_string(int(nearest)).c_str(), bodies.size());
        return p;
    }

    // The level's spawners a fighter can stand at (one with no floor under it is dropped), logged once per level.
    // rows: each kept point's shared Crypts row (-1: none), in the same order.
    std::vector<Point3> SpawnerPoints(const std::vector<UObject*>& ignore, std::vector<int>* rows = nullptr) {
        std::vector<Point3> out;
        std::vector<int> candRows;
        if (rows) rows->clear();
        size_t noFloor = 0;
        const std::vector<FVector> cands = adapter_.SpawnCandidates(rows ? &candRows : nullptr);
        for (size_t i = 0; i < cands.size(); ++i) {
            const Point3 p{cands[i].x, cands[i].y, cands[i].z};
            if (!SpawnFloor(p, ignore)) { ++noFloor; continue; }
            out.push_back(p);
            if (rows) rows->push_back(i < candRows.size() ? candRows[i] : -1);
        }
        if (spawnersLogged_ != currentLevel_) {
            spawnersLogged_ = currentLevel_;
            HSM_LOG("host: %zu spawn candidates in %s (%zu without a floor dropped; the level destroys the ones not made for this mode)",
                    out.size(), currentLevel_.c_str(), noFloor);
        }
        return out;
    }

    // Where every body of the session lies or stands now (corpses too), but `self`'s: a (re)spawn keeps clear of them.
    std::vector<Point3> BodiesExcept(uint8_t self) {
        std::vector<Point3> out;
        auto add = [&](uint8_t e) {
            if (e == self) return;
            if (UObject* w = EntityActor(e)) { FVector v = adapter_.ActorLocation(w); out.push_back({v.x, v.y, v.z}); }
            else if (const Spawn* sp = director_.ReservedSpawn(e, match_.Has(e) && !match_.Alive(e)))
                out.push_back({sp->x, sp->y, sp->z});
        };
        for (const RosterMember& m : roster_.members()) add(m.entity);
        for (auto& [e, ref] : bots_) add(e);
        return out;
    }

    // Spawner-less maps (the Abyss): points near a ring around the host on the navmesh that the host can walk to
    // (NavigableRing over ReachablePointNear); without two of those, the ring's points where a fighter can stand
    // (StandableRing). Either way a point is kept only with nothing in the way from the host to it kWallProbeCm above
    // the floor (test 2026-10-25: the Yard's 900 cm ring put fighters outside its fence, on navmesh past the fence).
    std::vector<Point3> RingCandidates(double radius, const std::vector<UObject*>& ignore) {
        FVector c; AnchorKind ak;
        double hostFloor;
        if (!HostAnchor(c, ak) || !adapter_.FloorZ(c, ignore, hostFloor)) return {};
        auto floorAt = [&](const Point3& p) -> std::optional<double> {
            double z;
            if (!adapter_.FloorZ({p.x, p.y, p.z}, ignore, z)) return std::nullopt;
            return z;
        };
        auto navAt = [&](const Point3& aim, double tolerance) -> std::optional<Point3> {
            FVector v;
            if (!adapter_.ReachablePointNear(c, {aim.x, aim.y, aim.z}, tolerance, v)) return std::nullopt;
            return Point3{v.x, v.y, v.z};
        };
        size_t walled = 0;
        auto inView = [&](std::vector<Point3> pts) {   // points are at their floor height
            std::vector<Point3> out;
            for (const Point3& p : pts)
                if (adapter_.LineClear({c.x, c.y, hostFloor + kWallProbeCm}, {p.x, p.y, p.z + kWallProbeCm}, ignore)) out.push_back(p);
                else ++walled;
            return out;
        };
        const std::vector<Point3> fighters = BodiesExcept(1);
        std::vector<Point3> nav = inView(NavigableRing({c.x, c.y, c.z}, hostFloor, navAt, floorAt, fighters, radius));
        if (nav.size() >= 2) {
            HSM_LOG("host: no spawners in %s; %zu navmesh points near a %.0f cm ring around the host (%zu behind a wall dropped)",
                    currentLevel_.c_str(), nav.size(), radius, walled);
            return nav;
        }
        std::vector<Point3> ring = inView(StandableRing({c.x, c.y, c.z}, hostFloor, floorAt, fighters, radius));
        HSM_LOG("host: no spawners in %s; %zu navmesh points, %zu of 8 points on a %.0f cm ring around the host can be stood on "
                "(%zu behind a wall dropped)", currentLevel_.c_str(), nav.size(), ring.size(), radius, walled);
        return ring;
    }

    // Spawn points: the host's own fighter is candidate 0, the level's Willie spawners (or, without any, a ring of
    // standable points) follow; farthest-point sampling gives slot k its own spot, SpreadPositions keeps every spot
    // kMinFighterGapCm from the others, and FreeSpot from the bodies standing there by now (a late join).
    FVector SpawnPoint(uint8_t slot, double& yawDeg) {
        const std::vector<UObject*>& ignore = SpawnIgnore();
        if (!picksValid_) {
            AnchorKind ak;
            if (!HostAnchor(spawnCenter_, ak)) spawnCenter_ = FVector{};
            std::vector<Point3> cands{{spawnCenter_.x, spawnCenter_.y, spawnCenter_.z}};
            for (const Point3& p : SpawnerPoints(ignore)) cands.push_back(p);
            if (cands.size() == 1) for (const Point3& p : RingCandidates(kNoSpawnerRingCm, ignore)) cands.push_back(p);
            spawnArea_ = AreaOf(cands);
            spawnPool_ = cands;
            spawnSpots_ = StandableSpread(cands, kMaxFighters, spawnArea_, [&](const Point3& a, const Point3& b) { return Stands(a, b, ignore); });
            picksValid_ = true;
        }
        const Point3 c = StandableNear(spawnSpots_[slot], Roster::EntityForSlot(slot), 0, spawnArea_, ignore, spawnPool_);
        FVector at{c.x, c.y, c.z};
        double dx = spawnCenter_.x - at.x, dy = spawnCenter_.y - at.y;
        yawDeg = (dx == 0 && dy == 0) ? 0 : std::atan2(dy, dx) * 57.29577951308232;   // face the host
        return Grounded(at, ignore);
    }

    // Host, the shared Crypts run (#3846): a client's fighter spawn waits until its CryptRoomsBuilt covers the entrance rooms. A client
    // that spawned before its rooms existed fell through the floor and crashed on the next streaming change. After kReadyTimeoutMs
    // with no report it spawns anyway (logged), so one broken client never holds the run.
    bool CryptsHeld(uint8_t slot) {
        if (!cryptReady_.Armed()) return false;
        const bool was = cryptReady_.IsReady(slot);
        const uint32_t now = NowMs();
        switch (cryptReady_.Decide(slot, cryptRooms_.EntranceCover(), now)) {
            case crypt::Hold::Wait: {
                uint32_t& at = cryptWaitLogAt_[slot];
                if (!at || now - at >= 5000) {
                    at = now ? now : 1;
                    HSM_LOG("crypt room: %s waits for its rooms: built %u of the %u the entrance needs (%zu room(s) known)", NameOfSlot(slot).c_str(),
                            unsigned(cryptReady_.Reported(slot)), unsigned(cryptRooms_.EntranceCover()), cryptRooms_.Size());
                }
                return true;
            }
            case crypt::Hold::TimedOut:
                HSM_LOG("crypt room: %s never reported its rooms in %u s (built %u of %u); spawning it anyway", NameOfSlot(slot).c_str(),
                        crypt::kReadyTimeoutMs / 1000, unsigned(cryptReady_.Reported(slot)), unsigned(cryptRooms_.EntranceCover()));
                return false;
            case crypt::Hold::Spawn:
                if (!was) HSM_LOG("crypt room: %s ready (built %u of the %u the entrance needs)", NameOfSlot(slot).c_str(),
                                  unsigned(cryptReady_.Reported(slot)), unsigned(cryptRooms_.EntranceCover()));
                return false;
        }
        return false;
    }

    // Host, the shared Crypts (#3847): where a remote player stands. The director spawns only player 0; the others are spread over the
    // entrance room's standable spots nearest player 0, each clear of the bodies already there. Every spot Stands() turns down is
    // logged with its reason (the old spawn logged only "N slot(s) passed over", and every slot failed).
    FVector CryptsEntrancePoint(uint8_t slot, double& yawDeg) {
        const std::vector<UObject*>& ignore = SpawnIgnore();
        UObject* host = adapter_.PlayerWillie(0);
        const FVector hp = host ? adapter_.ActorLocation(host) : FVector{};
        const Point3 anchor{hp.x, hp.y, hp.z};
        std::vector<Point3> cands = SpawnerPoints(ignore);
        for (const Point3& r : RingCandidates(kNoSpawnerRingCm, ignore)) cands.push_back(r);
        const size_t all = cands.size();
        std::erase_if(cands, [&](const Point3& q) { return !game::cryptscoop::InEntranceRoom(q.x, q.y, q.z); });
        const std::optional<double> cf = SpawnFloor(anchor, ignore);
        int refused = 0;
        const std::vector<Point3> got = crypt::PickEntranceSpots(
            cands, anchor, 1, BodiesExcept(Roster::EntityForSlot(slot)), kMinFighterGapCm,
            [&](const Point3& q) {
                return crypt::StandCheck(cf, anchor, q, [&](const Point3& f) { return SpawnFloor(f, ignore); },
                                         [&](const Point3& a, const Point3& b) { return adapter_.LineClear({a.x, a.y, a.z}, {b.x, b.y, b.z}, ignore); });
            },
            [&](const Point3& q, crypt::StandRefusal why) {
                if (++refused <= 16)
                    HSM_LOG("crypt room: %s: spot (%.0f, %.0f, %.0f) refused: %s", NameOfSlot(slot).c_str(), q.x, q.y, q.z, crypt::StandRefusalName(why));
            });
        FVector at{got[0].x, got[0].y, got[0].z};
        HSM_LOG("crypt room: %s spawns at (%.0f, %.0f, %.0f) in the entrance room, %.0f cm from player 0 (%zu of %zu candidate(s) in the room, %d refused)",
                NameOfSlot(slot).c_str(), at.x, at.y, at.z, std::sqrt((at.x - anchor.x) * (at.x - anchor.x) + (at.y - anchor.y) * (at.y - anchor.y)),
                cands.size(), all, refused);
        const double dx = anchor.x - at.x, dy = anchor.y - at.y;
        yawDeg = (dx == 0 && dy == 0) ? 0 : std::atan2(dy, dx) * 57.29577951308232;   // face player 0
        return Grounded(at, ignore);
    }

    void SpawnDue() {
        std::vector<uint8_t> due = director_.Due(NowMs());
        if (due.empty()) return;
        if (LayoutHolds(LayoutProbe(), double(NowMs() - levelLoadedAt_))) return;   // a shared Crypts map: no floor yet
        UObject* host = adapter_.PlayerWillie(0);
        if (localFighter_ && !host && !ProgressionOneLifeEliminated(HostEntity())) return; // an eliminated host has no body by design
        if (!localFighter_) { FVector ap; AnchorKind ak; if (!HostAnchor(ap, ak)) return; }   // role=server: wait for the anchor
        for (uint8_t slot : due) {
            if (ProgressionOneLifeEliminated(Roster::EntityForSlot(slot))) continue;  // One life: no body in later rounds
            if (slot != 0 && ModHeld(slot)) continue;   // mod rules: its ModList has not passed yet
            if (slot != 0 && CryptsHeld(slot)) continue;   // the shared Crypts: its rooms are not built yet (#3846)
            if (!BodyAllowed(bench_, Roster::EntityForSlot(slot), travelSeq_)) continue;   // back in the lobby: no body until the next travel
            // K1/K2: a rejoiner the match counts down gets its body from the match's respawn (RespawnEntity), not at once:
            // it was invulnerable (hits on a fighter the match counts dead are ignored) for the rest of the round.
            // A third player joining a fought Duel is added to the match here, down: Match::AddFighter benches it, so it gets no body
            // (AwaitsRespawn below) and spectates until the match ends; the rematch is Last Man Standing.
            // Tournament and Pit Bridge Duels: the same from the countdown on; the newcomer waits on the bench (the queue's back, the next tournament).
            const Format mf = match_.config().format;
            if (slot != 0 && ((mf == Format::Duel && CombatPhase(match_.phase())) || (IsQueueFormat(mf) && (match_.phase() == MatchPhase::Countdown || CombatPhase(match_.phase()))))
                && !match_.Has(Roster::EntityForSlot(slot))) {
                match_.AddFighter({Roster::EntityForSlot(slot), TeamOfSlot(slot), true, ScoreId(Roster::EntityForSlot(slot))});
                infoDirty_ = true;
                if (IsQueueFormat(mf)) HSM_LOG("host: %s: entity %u joined the bench", ModeLogName(mf), unsigned(Roster::EntityForSlot(slot)));
                if (mf == Format::Tournament && match_.bracket().InRunning(Roster::EntityForSlot(slot)))
                    HSM_LOG("host: Tournament: entity %u takes an open place in the bracket", unsigned(Roster::EntityForSlot(slot)));
            }
            if (slot != 0 && (match_.AwaitsRespawn(Roster::EntityForSlot(slot)) || match_.Benched(Roster::EntityForSlot(slot)))) continue;
            Spawn sp; sp.entity = Roster::EntityForSlot(slot); sp.ownerSlot = slot; sp.kind = EntityKind::Fighter;
            sp.team = TeamOfSlot(slot); sp.life = lifeBook_.Bump(sp.entity);
            FVector at; double yaw = 0;
            if (slot == 0) {
                at = adapter_.ActorLocation(host); yaw = adapter_.ActorYaw(host);
                sp.blobId = hostBlobs_.LatestFor(0);
                QueueTint(host, sp.team);
            } else {
                at = cryptReady_.Armed() ? CryptsEntrancePoint(slot, yaw)   // the shared Crypts: round player 0 in the entrance room (#3847)
                   : sp.team != kNoTeam ? SidePoint(sp.team, sp.entity, yaw) : SpawnPoint(slot, yaw);
                MatchGearFor(slot);                  // joins a running match, or came back to it with its own upload
                uint32_t id = director_.BlobFor(slot);
                const std::vector<uint8_t>* blob = hostBlobs_.Get(id);
                sp.blobId = blob ? id : 0;
                // A late joiner cleared MatchInfo on load. Its first Spawn can beat the next broadcast,
                // so tell it which gear was dealt before it decides whether to wear its own upload.
                if (NeedsJoinGearInfo(match_.config().gear, match_.phase(), sp.blobId, rolesDirty_)) {
                    if (info_.gear != uint8_t(match_.config().gear)) BroadcastInfo(NowMs());
                    else if (auto peer = PeerOfSlot(slot)) net_->Send(*peer, kChanReliable, Encode(info_), true);
                }
                FlushRoles();
                game::Adapter::SpawnOptions o; o.blob = blob; o.at = at; o.yawDeg = yaw; o.teamInt = TeamIntFor(sp.team, sp.entity);
                o.fighterClass = FighterClassFor(false, false, IsInfection(match_.config().format) && sp.team == kInfectedTeam);   // a patient zero
                if (IsZombieClass(o.fighterClass)) sp.flags |= kSpawnZombie;
                o.brain = HostPhysics();                // host physics: played here from its input; else a stand-in, moved by its owner's stream
                ApplyRole(o, sp.entity);
                UObject* w = SpawnFighterNow(o);
                if (!w) {
                    lostSlots_.insert(slot);
                    HSM_LOG("host: slot %u has no body yet, retrying the announced spawn", slot);
                }
                fighters_[slot].actor.Set(w);
                if (w && !HostPhysics()) standIns_.Attach(sp.entity, w);
                if (w) QueueTint(w, sp.team);
            }
            if (match_.phase() != MatchPhase::Idle && !match_.Has(sp.entity)) { match_.AddFighter({sp.entity, sp.team, true, ScoreId(sp.entity)}); infoDirty_ = true; }
            sp.x = float(at.x); sp.y = float(at.y); sp.z = float(at.z); sp.yaw = float(yaw);
            director_.MarkSpawned(sp);
            net_->Broadcast(kChanReliable, Encode(sp), true);
            HSM_LOG("host: entity %u (slot %u) live, loadout blob %08x", sp.entity, slot, sp.blobId);
            if (slot == 0) StopStockFoes();
        }
    }

    void DespawnFighter(uint8_t slot, bool endLife = true) {
        Fighter& f = fighters_[slot];                   // a stand-in: unbound first, its weapons go with it
        f.input.ReleaseAll();                           // host physics: the next body starts with nothing held
        standIns_.Detach(Roster::EntityForSlot(slot));
        if (endLife) props_.ForgetEntity(Roster::EntityForSlot(slot));
        adapter_.DestroyFighter(f.actor.obj, f.actor.index);
        f.actor.Clear();
    }

    // The host's own passport, shared like any client's (slot 0).
    void ShareHostLoadout() {
        if (!localFighter_ || roster_.size() == 0) return;
        std::vector<uint8_t> bytes;
        if (!adapter_.ExportPassport(bytes) || bytes == hostExport_) return;
        hostExport_ = bytes;
        LogProgressionKit(0, bytes.size());
        const std::vector<uint8_t> own = bytes;
        KeepOwnLoadout(0, own, StoreAndRelay(0, std::move(bytes), 0));
    }

    // ------------------------------------------------------------------ CHANGE LOADOUT (session/hsm_loadout_change.h)
    // The rule for a fighter now: gear, phase, whether it fights (a living body outside a round gap) or waits for the match's own respawn.
    LoadoutVerdict HostLoadoutVerdict(uint8_t e, uint32_t now) const {
        const bool inMatch = match_.phase() != MatchPhase::Idle;
        const Format f = match_.config().format;
        const bool has = inMatch && match_.Has(e);
        const bool gap = IsRoundFormat(f) ? match_.RoundGapLeftMs(now) > 0 : IsBotFormat(f) && match_.BreakLeftMs(now) > 0;
        return CanChangeLoadout(inMatch ? match_.config().gear : Gear::Own, match_.phase(), !has || match_.Alive(e), gap,
                                has && (match_.AwaitsRespawn(e) || RespawnQueued(e)));
    }

    // A client's new passport, chunk by chunk. Whole: checked like an upload, then the rule; accepted, it becomes the slot's loadout
    // (relayed to the others ahead of the Spawn), the client is told, and a fighter out of the fight respawns in it now. No score
    // or death changes: RespawnEntity only marks the match's own record alive again, which it already is.
    void OnLoadoutChange(uint32_t peerId, Peer& peer, const BlobChunk& c) {
        std::vector<uint8_t> blob;
        const BlobAssembler::Result res = peer.changeBlobs.Add(c, GetTickCount64(), blob);
        if (res == BlobAssembler::Result::Rejected) { HSM_LOG("loadout: refused (bad chunks) for slot %u", peer.slot); return; }
        if (res != BlobAssembler::Result::Complete) return;
        if (gather_.Active()) { OnGatherKit(peer.slot, std::move(blob)); return; }   // Crypts: a kit from the gather
        if (IsCrypts(lobby_.config()) && !MatchLevel()) { HSM_LOG("crypts: a kit from %s came after the gather; dropped", NameOfSlot(peer.slot).c_str()); return; }
        const uint32_t now = NowMs();
        const uint8_t entity = Roster::EntityForSlot(peer.slot);
        std::string why;
        LoadoutVerdict v;
        if (!MatchLevel()) v = LoadoutVerdict::BadBlob, why = "no match level";
        else if (!peer.changeLimit.Allow(now)) v = LoadoutVerdict::TooSoon;
        else if (!CheckPassportSave(blob.data(), blob.size(), &why)) v = LoadoutVerdict::BadBlob;
        else v = HostLoadoutVerdict(entity, now);
        if (!LoadoutAllowed(v)) {
            HSM_LOG("loadout: refused (%s%s%s) for %s", LoadoutVerdictLog(v), why.empty() ? "" : ": ", why.c_str(), NameOfSlot(peer.slot).c_str());
            net_->Send(peerId, kChanReliable, Encode(LoadoutChangeResult{v}), true);
            return;
        }
        peer.changeLimit.Used(now);
        HSM_LOG("loadout: %s changed loadout (%zu bytes), %s", NameOfSlot(peer.slot).c_str(), blob.size(), LoadoutVerdictLog(v));
        const std::vector<uint8_t> own = blob;
        KeepOwnLoadout(peer.slot, own, StoreAndRelay(peer.slot, std::move(blob), peerId));
        net_->Send(peerId, kChanReliable, Encode(LoadoutChangeResult{v}), true);   // before the Spawn that follows
        if (v == LoadoutVerdict::RespawnNow) RespawnEntity(entity);
    }

    // The host's own change (the Esc menu): its passport is read again and, if it differs, takes the same road.
    std::string HostChangeLoadout(NoticeKind& kind) {
        const uint32_t now = NowMs();
        if (!localFighter_ || !MatchLevel()) return "Not in a match";
        LoadoutVerdict v = hostChangeLimit_.Allow(now) ? HostLoadoutVerdict(HostEntity(), now) : LoadoutVerdict::TooSoon;
        if (!LoadoutAllowed(v)) { HSM_LOG("loadout: refused (%s) for %s", LoadoutVerdictLog(v), MyName().c_str()); return LoadoutVerdictText(v); }
        std::vector<uint8_t> bytes;
        std::string why;
        if (!adapter_.ExportPassport(bytes) || !CheckPassportSave(bytes.data(), bytes.size(), &why)) {
            HSM_LOG("loadout: refused (%s) for %s", why.empty() ? "the passport could not be read" : why.c_str(), MyName().c_str());
            return "Could not read your loadout";
        }
        if (bytes == hostExport_) return "Your loadout has not changed: edit it in the game's menu first";
        hostChangeLimit_.Used(now);
        hostExport_ = bytes;
        HSM_LOG("loadout: %s changed loadout (%zu bytes), %s", MyName().c_str(), bytes.size(), LoadoutVerdictLog(v));
        const std::vector<uint8_t> own = bytes;
        KeepOwnLoadout(0, own, StoreAndRelay(0, std::move(bytes), 0));
        if (v == LoadoutVerdict::RespawnNow) RespawnEntity(HostEntity());
        kind = NoticeKind::Done;
        return LoadoutVerdictText(v);
    }

    // Assigns a fresh host blob id for the slot, keeps it, and sends it to every peer except `skipPeer`; 0 when not stored.
    uint32_t StoreAndRelay(uint8_t slot, std::vector<uint8_t> bytes, uint32_t skipPeer) {
        uint32_t id = MakeBlobId(slot, ++blobVersion_[slot]);
        std::vector<BlobChunk> chunks = SplitBlob(id, bytes);
        if (chunks.empty() || !hostBlobs_.Put(id, std::move(bytes))) { HSM_LOG("host: loadout for slot %u not storable", slot); return 0; }
        director_.OnBlob(slot, id);
        if (!net_) return id;
        std::string to;   // #4496: a rejoiner got the Spawns but none of these; say who each loadout went to
        bool encoded = false;
        for (const auto& [peer, p] : peers_) {
            if (peer == skipPeer) continue;
            for (BlobChunk& c : chunks) {
                // The first recipient replaces each split payload with its wire bytes for all later sends.
                if (!encoded) c.data = Encode(c);
                net_->Send(peer, kChanReliable, c.data, true);
            }
            encoded = true;
            to += (to.empty() ? "" : ",") + std::to_string(p.slot);
        }
        HSM_LOG("host: loadout %08x for slot %u sent to slot(s) %s (%zu chunk(s))", id, unsigned(slot), to.empty() ? "none" : to.c_str(), chunks.size());
        return id;
    }

    // A player's own uploaded loadout and its blob id, kept apart from the slot's current blob: a generated-gear match
    // replaces the slot's blob, and the next Own-gear match has to find the upload again (#62: after a Random-tier match
    // the Own-gear match that followed respawned everyone in the generated gear). 0.8.0-pre7.
    void KeepOwnLoadout(uint8_t slot, const std::vector<uint8_t>& bytes, uint32_t id) {
        if (slot >= ownLoadout_.size() || !id) return;
        ownLoadout_[slot] = bytes; ownBlobId_[slot] = id;
    }
    void RestoreOwnLoadouts(const char* why) {
        int restored = 0;
        for (const RosterMember& m : roster_.members()) {
            const uint8_t slot = m.slot;
            if (slot >= ownLoadout_.size() || !ownBlobId_[slot] || ownLoadout_[slot].empty()) continue;
            const uint32_t cur = slot == 0 ? hostBlobs_.LatestFor(0) : director_.BlobFor(slot);
            if (cur == ownBlobId_[slot]) continue;
            const uint32_t id = StoreAndRelay(slot, ownLoadout_[slot], 0);
            if (!id) continue;
            ownBlobId_[slot] = id; ++restored;
        }
        if (restored) HSM_LOG("host: %s: %d player(s) back in their own loadout", why, restored);
    }

    void SendAllBlobs(uint32_t peer) {
        director_.ForEachJoinBlob(hostBlobs_, [&](uint32_t id, const std::vector<uint8_t>& bytes) {
            for (const BlobChunk& c : SplitBlob(id, bytes)) net_->Send(peer, kChanReliable, Encode(c), true);
            if (BlobSlot(id) >= kMaxFighters) HSM_LOG("host: bot loadout %08x sent to a joiner", id);
        });
    }

    // M3: a message over its class's budget was dropped; the first few of a class (then every 2000th) are logged.
    void BudgetDropped(const MsgBudget& b, MsgType t, const char* who, unsigned slot) {
        const BudgetClass c = BudgetClassOf(t);
        ++streamsDropped_;
        if (MsgBudget::ShouldLog(b.Dropped(c)))
            HSM_LOG("%s: %s traffic from slot %u is over its budget; %llu %s messages dropped so far", who, MsgBudget::ClassName(c), slot,
                    static_cast<unsigned long long>(b.Dropped(c)), MsgBudget::ClassName(c));
    }

    void HostReceive(const NetEvent& ev) {
        const uint8_t* d = ev.data.data(); size_t n = ev.data.size();
        MsgType t;
        const bool typed = PeekType(d, n, t);
        if (typed) CountFrameMsg(t);
        peerSilence_.Seen(ev.peer, NowMs(), typed && t == MsgType::Ping);
        if (!typed) { if (IsForeignHello(d, n)) OnHello(ev); return; }
        if (t == MsgType::Batch) { DispatchBatch(ev, [this](const NetEvent& item) { HostReceive(item); }); return; }
        if (t == MsgType::Hello) { OnHello(ev); return; }
        if (t == MsgType::Ping) {
            Ping p; bool pong; DecodePing(d, n, p, pong);
            net_->Send(ev.peer, kChanUnreliable, EncodePing(p.timeMs, true), false);
            return;
        }
        auto it = peers_.find(ev.peer);
        if (it == peers_.end()) return;                // nothing but Hello/Ping before Welcome
        Peer& peer = it->second;
        if (!peer.budget.Allow(t, NowMs())) { BudgetDropped(peer.budget, t, "host", peer.slot); return; }   // M3: a flood ends here, unrelayed
        if (t == MsgType::ModList) { ModListMsg m; if (Decode(d, n, m)) OnModList(peer, m); return; }
        if (t == MsgType::ModAnswer) { ModAnswerMsg m; if (Decode(d, n, m)) OnModAnswer(ev.peer, peer, m); return; }
        if (peer.mods.held && HeldPlayerIgnores(t)) {   // mod rules: no say in the session before its ModList passes
            ++streamsDropped_;
            if (!peer.heldDropLogged) { peer.heldDropLogged = true; HSM_LOG("host: slot %u is waiting for its mod check: ignoring its message %u (and any more)", peer.slot, unsigned(t)); }
            return;
        }
        if (IsFightMsg(t) && !FightMsgsOpen()) { ++streamsDropped_; return; }   // a straggler from the last fight, in a menu
        // Host physics: no client simulates anything; a hand-off: that client's fighter is held elsewhere for now (and a
        // machine whose fighter is held holds nothing).
        if (ClientSimMsg(t) && (HostPhysics() || ClientHanded(peer.slot))) { ++streamsDropped_; return; }
        if (t == MsgType::Input) {   // played under host physics and while held here; kept always, so a hand-off starts from what is held
            InputFrame f;
            if (peer.slot == 0 || peer.slot >= kMaxFighters || !Decode(d, n, f)) { ++streamsDropped_; return; }
            Fighter& fr = fighters_[peer.slot];
            const uint8_t e = Roster::EntityForSlot(peer.slot), holder = leases_.Holder(e);
            if (fr.input.Receive(f)) {
                ++fr.inputsRx; fr.lastInputAt = NowMs(); if (HeldHere(e)) ++heldRx_[e];
                if (f.lockTarget != fr.lockTarget) {   // the player's camera lock (sync/hsm_lockon.h): its yaw already rides in the frame
                    fr.lockTarget = f.lockTarget;
                    if (f.lockTarget) HSM_LOG("input: e%u lock-on on (target e%u)", e, f.lockTarget); else HSM_LOG("input: e%u lock-on off", e);
                }
            }
            // Held by another client: played there.
            if (!HostPhysics() && holder != kNoSlot && holder != kHostSlot)
                if (std::optional<uint32_t> to = PeerOfSlot(holder)) { RelayInput r; r.entity = e; r.frame = f; net_->Send(*to, kChanUnreliable, Encode(r), false); }
        } else if (t == MsgType::Voice) {
            VoiceFromClient(ev, peer);
        } else if (t == MsgType::Pose || t == MsgType::Vitals) {
            HostOwnerStream(ev, peer, t);
        } else if (t == MsgType::PoseAck) {   // rev 58: what this client holds of each fighter I send it
            PoseAckMsg a;
            if (Decode(d, n, a)) OnPoseAck(ev.peer, a);
        } else if (t == MsgType::InputBatch) {   // rev 42
            InputBatch m;
            if (!Decode(d, n, m) || HostPhysics() || !MayStream(peer.slot, m.entity, leases_.holders())) { ++streamsDropped_; return; }
            OnInputBatch(m, ArrivalMs(ev));
            const std::vector<uint8_t> all = ConnectedSlots();
            for (uint8_t slot : RelayTargets(peer.slot, all, meshMasks_))
                if (std::optional<uint32_t> p = PeerOfSlot(slot)) net_->Send(*p, kChanUnreliable, ev.data, false);
        } else if (t == MsgType::HitClaim) {
            HitClaimMsg m; Decode(d, n, m);
            if (!claimCopies_.First(m.claim.attacker, m.claim.claimId, game::SteadyNowMs())) return;   // rev 42: combat_copies' second copy
            RouteHostClaim(peer.slot, m.claim, ArrivalMs(ev));
        } else if (t == MsgType::SeverClaim) {
            combat::SeverClaimMsg m; Decode(d, n, m);
            RouteHostSever(peer.slot, m.claim, ArrivalMs(ev));
        } else if (t == MsgType::SeverNotice) {
            combat::SeverNoticeMsg m;
            if (!Decode(d, n, m) || !MayStream(peer.slot, m.claim.victim, leases_.holders())) { ++streamsDropped_; return; }
            RouteHostNotice(peer.slot, m.claim);
        } else if (t == MsgType::StuckBlade) {
            combat::StuckBladeMsg m; Decode(d, n, m);
            RouteHostStuck(peer.slot, m);
        } else if (t == MsgType::RemoteWrite) {
            sync::RemoteWriteMsg m;
            if (!Decode(d, n, m) || !MayStream(peer.slot, m.from, leases_.holders())) { ++streamsDropped_; return; }
            RouteHostRemote(peer.slot, m, ev.channel != kChanUnreliable);
        } else if (t == MsgType::PaintFx) {
            combat::PaintFxMsg m;
            if (!Decode(d, n, m) || !fx_.Accept(m)) { ++streamsDropped_; return; }   // names and rate (M1, M2, M7): before it is applied or relayed
            if (combat::IsStripRequest(m)) {
                // A strip of a fighter the sender does not own goes to that fighter's owner alone, who checks it is fallen.
                const uint8_t owner = OwnerSlotOf(m.entity, leases_.holders());
                if (owner == 0xFF || owner == peer.slot) { ++streamsDropped_; return; }
                if (owner == kHostSlot) fx_.Apply(m);
                else if (std::optional<uint32_t> to = PeerOfSlot(owner)) net_->Send(*to, kChanReliable, ev.data, true);
                return;
            }
            if (!MayStream(peer.slot, m.entity, leases_.holders())) { ++streamsDropped_; return; }
            fx_.Apply(m);
            RelayToClients(peer.slot, ev.data, kChanReliable, true, false);
        } else if (t == MsgType::Equip) {
            combat::EquipStateMsg m;
            if (!Decode(d, n, m) || !MayStream(peer.slot, m.entity, leases_.holders())) { ++streamsDropped_; return; }
            equip_.Apply(m);
            RelayToClients(peer.slot, ev.data, kChanReliable, true, false);
        } else if (t == MsgType::GrabState) {
            GrabStateMsg m;
            if (!Decode(d, n, m) || !MayStream(peer.slot, m.grabber, leases_.holders())) { ++streamsDropped_; return; }
            grabs_.OnGrabState(m, game::SteadyNowMs());
            RelayToClients(peer.slot, ev.data, ev.channel, ev.channel == kChanReliable, ev.channel != kChanReliable);   // an unreliable refresh skips who hears it directly
        } else if (t == MsgType::BodyState) {
            if (props_.OnBodyState(d, n, peer.slot))      // only the granted streamer's newer state is relayed
                RelayToClients(peer.slot, ev.data, kChanUnreliable, false, true);   // not to a client that hears this sender directly
        } else if (t == MsgType::ObjectAnnounce || t == MsgType::ObjectEvent) {
            // Same gate as a lease: what a client says before it reported Ready for this travel belongs to the previous level.
            if (!LeaseSeqCurrent(peer.slot, director_.ReadySeq(peer.slot), travelSeq_)) { ++streamsDropped_; }
            else if (t == MsgType::ObjectAnnounce) props_.OnObjectAnnounce(d, n, peer.slot);   // the canonical answer goes to everyone
            else if (props_.OnObjectEvent(d, n, peer.slot))                                     // the streamer's, about an object the host knows
                RelayToClients(peer.slot, ev.data, kChanReliable, true, false);
        } else if (t == MsgType::PropLease) {
            // A client that has not reported Ready for this travel is still in the previous level: what it asked for there
            // is not granted here (W6; LeaseSeqCurrent).
            if (LeaseSeqCurrent(peer.slot, director_.ReadySeq(peer.slot), travelSeq_))
                props_.OnPropLease(d, n, peer.slot);      // LeaseFromPeerOk inside; Grants go out reliable to everyone
            else
                ++streamsDropped_;
        } else if (t == MsgType::HandOff || t == MsgType::HandOffAsk) {
            // Same gate as a prop lease: what a client wrote before it reported Ready for this travel is the last level's.
            if (HostPhysics() || !LeaseSeqCurrent(peer.slot, director_.ReadySeq(peer.slot), travelSeq_)) { ++streamsDropped_; return; }
            if (t == MsgType::HandOff) {
                sync::HandOffMsg m;
                if (Decode(d, n, m) && !m.full) HostLeaseIn(peer.slot, m); else ++streamsDropped_;
            } else {
                sync::HandOffAskMsg m;
                if (!Decode(d, n, m) || OwnerSlotOf(m.by) != peer.slot) { ++streamsDropped_; return; }
                const uint8_t owner = sync::LeaseOwner(m.victim);
                if (owner == kHostSlot) AnswerAsk(m, peer.slot);
                else if (std::optional<uint32_t> to = PeerOfSlot(owner)) net_->Send(*to, kChanReliable, ev.data, true);
            }
        } else if (t == MsgType::DeathReport) {
            DeathReport r; Decode(d, n, r);
            const Holders held = leases_.holders();   // a hand-off: the holder reports the death of a fighter it holds
            if (MayStream(peer.slot, r.victim, held) && StaleLife(r.victim, r.victimLife)) return;   // F3: a late report must not kill the next body
            if (!MayStream(peer.slot, r.victim, held) || !match_.Alive(r.victim) || RespawnQueued(r.victim)) return;
            const uint32_t now = NowMs();
            const bool named = ValidEntity(r.killer) && r.killer != r.victim && match_.Has(r.killer);
            if (UObject* victim = EntityActor(r.victim)) adapter_.SilenceDeathAudio(victim, true);
            HandleDeath(r.victim, named ? r.killer : kills_.KillerOf(r.victim, now), now);
        } else if (t == MsgType::GiveUp) {
            GiveUpMsg g;
            if (!Decode(d, n, g) || !MayStream(peer.slot, g.entity)) { ++streamsDropped_; return; }
            HandleGiveUp(g.entity, NowMs());
        } else if (t == MsgType::ModeEvent) {             // Roulette: a pull or a fired shot, asked by the fighter's own machine
            ModeEventMsg m;
            if (!Decode(d, n, m) || !ModeEventIsAsk(m.kind) || !MayStream(peer.slot, m.a)) { ++streamsDropped_; return; }
            RouletteAsk(m, NowMs());
        } else if (t == MsgType::MeshHeard) {
            MeshHeardMsg m;
            if (!MeshHost() || !Decode(d, n, m)) return;   // 0.6.5 behaviour: the host relays everything
            meshMasks_.Set(peer.slot, m.mask);
            HSM_LOG("host: mesh: slot %u hears 0x%03x directly", peer.slot, unsigned(m.mask));
        } else if (t == MsgType::PingTable) {
            PingTableMsg m;
            if (!PeerMapHost() || !cfg_.peerPing || !Decode(d, n, m)) return;
            routeLinks_.ClearRow(peer.slot);
            for (const PingTableEntry& e : m.entries) routeLinks_.Note(peer.slot, e.slot, e.rttMs, e.lossPct);
            pingTables_[peer.slot] = std::move(m);   // logged in the health window (LogPingHealth)
        } else if (t == MsgType::Ready) {
            Ready r; Decode(d, n, r);
            if (!BodyAllowed(bench_, Roster::EntityForSlot(peer.slot), travelSeq_)) {   // benched: its menu load, not a level to spawn into
                peerSilence_.Loaded(ev.peer, NowMs());
                HSM_LOG("host: slot %u ready in %s (travel #%u); benched, no fighter, no census", peer.slot, r.level.c_str(), r.travelSeq);
                return;
            }
            if (r.travelSeq != travelSeq_) return;   // never replay this arena's census into an older one
            if (director_.OnReady(peer.slot, r.travelSeq, NowMs(), travelSeq_)) {
                // A relay acknowledges poses for itself. Tell the actual owners about a late observer,
                // including spectators. Send only the host's travel number, never a guest's level text.
                streams_.NewObserver();
                if (!HostPhysics() && peers_.size() > 1) {
                    const auto notice = Encode(Ready{travelSeq_, {}});
                    for (const auto& [p, other] : peers_)
                        if (p != ev.peer && director_.Live(Roster::EntityForSlot(other.slot))) net_->Send(p, kChanReliable, notice, true);
                }
            }
            peerSilence_.Loaded(ev.peer, NowMs());   // its 15 s count from here
            for (const Spawn& sp : director_.LiveSpawns()) {
                if (sp.kind == EntityKind::Fighter && (match_.Benched(sp.entity) || ProgressionOneLifeEliminated(sp.entity) ||
                    (sp.entity == HostEntity() && ownRespawn_.attempts()))) continue;
                net_->Send(ev.peer, kChanReliable, Encode(sp), true);
            }
            // The level props' census, then every current lease (a client refuses a level prop's Grant its census lacks),
            // after the level load that cleared the joiner's view (props_.Clear).
            for (const std::vector<uint8_t>& c : props_.CensusForJoiner()) net_->Send(ev.peer, kChanReliable, c, true);
            // The level's loose weapons, when the match already began here (#4297).
            for (const std::vector<uint8_t>& w : props_.LevelWeaponsForJoiner(travelSeq_)) net_->Send(ev.peer, kChanReliable, w, true);
            for (const std::vector<uint8_t>& o : props_.ObjectsForJoiner()) net_->Send(ev.peer, kChanReliable, o, true);   // announces, then events
            for (const std::vector<uint8_t>& g : props_.GrantsForJoiner()) net_->Send(ev.peer, kChanReliable, g, true);
            HSM_LOG("host: slot %u ready in %s (travel #%u)", peer.slot, r.level.c_str(), r.travelSeq);
        } else if (t == MsgType::Chat) {
            ChatLine c; Decode(d, n, c);
            if (!peer.chat.Allow(NowMs())) return;
            if (peer.mods.held && ParseModCommand(c.text).kind != ModCommandKind::None) { Reply(ev.peer, "Wait until the host has checked your mods."); return; }   // mod rules: no votes yet
            if (ModerationLine(c.text, ev.peer, false)) return;   // /kick, /ban, /votekick, /yes...: answered, not chat
            c.fromSlot = peer.slot;
            net_->Broadcast(kChanReliable, Encode(c), true);
            ui::ShowLine(NameOfSlot(peer.slot), ChatNameInk(info_, Roster::EntityForSlot(peer.slot)), c.text);
        } else if (t == MsgType::ReportShare) {
            ReportShareMsg m; Decode(d, n, m);
            uint32_t now = NowMs();
            if (peer.reportShared && now - peer.reportShareAt < kReportShareGapMs) return;
            peer.reportShared = true; peer.reportShareAt = now;
            m.fromSlot = peer.slot;
            const std::vector<uint8_t> msg = Encode(m);
            for (uint8_t slot : RelayTargets(peer.slot, ConnectedSlots()))
                if (std::optional<uint32_t> to = PeerOfSlot(slot)) net_->Send(*to, kChanReliable, msg, true);
            OfferLog(m);
        } else if (t == MsgType::BlobChunk) {
            BlobChunk c; Decode(d, n, c);
            std::vector<uint8_t> blob;
            BlobAssembler::Result res = peer.blobs.Add(c, GetTickCount64(), blob);
            if (res == BlobAssembler::Result::Rejected) HSM_LOG("host: rejected loadout chunk from slot %u", peer.slot);
            if (res != BlobAssembler::Result::Complete) return;
            std::string why;
            if (!CheckPassportSave(blob.data(), blob.size(), &why)) {
                HSM_LOG("host: refused loadout from slot %u (%zu bytes): %s", peer.slot, blob.size(), why.c_str());
                return;
            }
            HSM_LOG("host: loadout from slot %u (%zu bytes)", peer.slot, blob.size());
            LogProgressionKit(peer.slot, blob.size());
            const std::vector<uint8_t> own = blob;
            KeepOwnLoadout(peer.slot, own, StoreAndRelay(peer.slot, std::move(blob), ev.peer));
        } else if (t == MsgType::LoadoutChange) {
            LoadoutChangeMsg m; if (Decode(d, n, m)) OnLoadoutChange(ev.peer, peer, m.chunk);
        } else if (t == MsgType::Gather) {
            GatherNoteMsg m; if (Decode(d, n, m)) OnGatherNote(ev.peer, peer.slot, m);
        } else if (t == MsgType::BackToLobby) {
            BackToLobbyMsg m; if (Decode(d, n, m)) OnBackToLobby(peer.slot, m);
        } else if (t == MsgType::CryptRun) {   // rev 50: a guest's item count for its kit (the results go the other way)
            crypt::CryptRunMsg m; if (Decode(d, n, m) && m.kind == crypt::kRunKit) OnCryptRunKit(peer.slot, m);
        } else if (t == MsgType::CryptRoomsBuilt) {   // rev 50: a guest's rooms 1..count are built (the host holds its fighter until they cover the entrance)
            crypt::CryptRoomsBuiltMsg m; if (Decode(d, n, m)) OnCryptRoomsBuilt(peer.slot, m);
        } else if (t == MsgType::CryptLoot) {   // rev 50: a guest took a placed item (the host checks it and sends it on)
            crypt::CryptLootMsg m; if (Decode(d, n, m) && game::cryptscoop::Armed()) game::cryptsloot::OnLoot(m, true);
        } else if (t == MsgType::CryptDoor) {   // rev 50: a guest unlocked a gate
            crypt::CryptDoorMsg m; if (Decode(d, n, m) && game::cryptscoop::Armed()) game::cryptsloot::OnDoor(m, true);
        } else if (t == MsgType::ProgressionVote) {
            ProgVoteMsg m; if (Decode(d, n, m) && m.kind == ProgVoteKind::Pick) HostFightPick(peer.slot, m);
        }
    }

    // A Hello can follow the Travel broadcast in the same tick, before the engine changes currentLevel_.
    bool HostHasTravel() const { return openedAsHost_ && lastTravel_ && lastTravel_->seq == travelSeq_; }
    void SendRunningLevel(uint32_t peer) {
        Travel t;
        if (HostHasTravel() || (lastTravel_ && lastTravel_->level.find(currentLevel_) != std::string::npos)) t = *lastTravel_;
        else { t.level = currentLevel_; t.settings = game::CaptureGameSettings(); }   // short map name resolves too
        // Hosting can start inside a fight. All joiners must confirm the same arena, including
        // when a cached Travel predates this lobby or there is no matching record.
        if (!travelSeq_) travelSeq_ = 1;
        t.seq = travelSeq_;
        net_->Send(peer, kChanReliable, Encode(HostModMapFor(t.level)), true);   // modded maps: the pak it needs, before the Travel
        if (!game::shareddice::Active()) game::shareddice::SetSeed(NewLevelSeed());   // hosting started inside this level: its dice start now
        net_->Send(peer, kChanReliable, Encode(dice::LevelSeedMsg{t.seq, game::shareddice::Seed()}), true);   // the running level's seed
        net_->Send(peer, kChanReliable, Encode(t), true);
    }

    void OnHello(const NetEvent& ev) {
        helloWatch_.Hello(ev.peer);
        Hello h;
        if (!Decode(ev.data.data(), ev.data.size(), h)) {        // another revision: only its header revision is readable
            h = Hello{}; h.revision = ev.data.size() > 2 ? ev.data[2] : 0;
            if (h.revision == kProtocolRevision) return;
        }
        h.name = CleanPeerName(h.name);   // peer-written: no control characters, emoji or half a character in the roster, the logs or the screen
        // Each Hello resends every loadout (megabytes); a peer repeating it is ignored until it could be a rejoin.
        if (auto it = peers_.find(ev.peer); it != peers_.end() && NowMs() - it->second.helloAt < kHelloRepeatMs) {
            HSM_LOG("host: ignoring repeated Hello from peer %u", ev.peer);
            return;
        }
        Reject r;
        std::optional<uint8_t> slot;
        bool rejoined = false;
        uint64_t key = ev.steamId ? ev.steamId : (uint64_t(1) << 63) | ev.peer;
        if (bans::Banned(ev.steamId)) {   // banned from every lobby, whatever build they run
            r.reason = RejectReason::Banned;
            HSM_LOG("rules: refused %s: banned from HalfSwordMP", util::StripControlChars(h.name).c_str());
        }
        else if (h.revision != kProtocolRevision) { r.reason = RejectReason::BadRevision; r.detail = game::kModVersion; }   // the player sees who is behind (#3073)
        else if (h.buildKey != BuildKey()) r.reason = RejectReason::BuildMismatch;
        else if (const BuildGate bg = ModRulesOn() ? CheckJoinBuild(game::ModBuild(), h.modBuild, game::AllowBuildMismatch()) : BuildGate::Ok; bg != BuildGate::Ok) {
            r.reason = RejectReason::ModBuild;   // mod rules 4a: the same HSMMod build hash (PR #9), unless allow_build_mismatch=1
            r.detail = BuildGateText(bg, game::ModBuild(), h.modBuild);
        }
        else if (const BanEntry* b = BannedEntry(ev)) r.reason = b->kick ? RejectReason::Kicked : RejectReason::Banned;
        else if (const PasswordVerdict pv = passwordGate_.Check(key, CleanPassword(h.password), lobby_.Password(), game::SteadyNowMs()); pv != PasswordVerdict::Ok)
            r.reason = pv == PasswordVerdict::TooManyTries ? RejectReason::TooManyTries : RejectReason::WrongPassword;   // a locked lobby; rejoins need it too
        else if (!RoomForHello(roster_.size(), roster_.Find(key) != nullptr, lobby_.MaxPlayers())) r.reason = RejectReason::Full;   // the host's player limit; a rejoin within its reservation still holds its seat
        else if (!(slot = roster_.Add(key, h.name))) r.reason = RejectReason::Full;
        if (r.reason == RejectReason::Full && reservations_.size()) r.detail = "held";   // a dropped player's seat: the joiner can try again within a minute
        if (slot && reservations_.Claim(key, NowMs())) {        // rejoin: score kept, fighter respawns fresh
            HSM_LOG("host: slot %u rejoined within its reservation", *slot);
            rejoined = true; match_.Return(Roster::EntityForSlot(*slot));   // it stays down until the next respawn / round (K2)
            DespawnFighter(*slot);
            const uint8_t e = Roster::EntityForSlot(*slot);
            director_.Forget(e);   // not live any more: SpawnDue respawns it and sends everyone a fresh Spawn
            // A restarted machine: its stream, claim ids, gore and holds start afresh, here and everywhere.
            ForgetPoseStream(e); standIns_.Forget(e); severs_.Forget(e); gore_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e); lives_.erase(e);
            deflectSeen_.Reset(e);
            Despawn dp; dp.entity = e;   // the others drop its old body
            for (const auto& [peer, p] : peers_)
                if (peer != ev.peer && p.key != key) net_->Send(peer, kChanReliable, Encode(dp), true);
        }
        if (!slot) {
            HSM_LOG("host: rejecting peer %u (reason %d; its revision %u build %016llx mod build '%s', ours %u build %016llx mod build '%s')%s%s", ev.peer, int(r.reason),
                    h.revision, (unsigned long long)h.buildKey, h.modBuild.c_str(), kProtocolRevision, (unsigned long long)BuildKey(), game::ModBuild().c_str(),
                    r.detail.empty() ? "" : ": ", r.detail.c_str());
            RejectPeer(ev.peer, r.reason, r.detail);
            return;
        }
        // A reconnect can arrive before the old connection's Disconnected: forget the stale peer so its late
        // disconnect does not remove the member's fighter.
        std::erase_if(peers_, [&](const auto& kv) { return kv.first != ev.peer && kv.second.key == key; });
        Peer& p = peers_[ev.peer]; p = Peer{}; p.slot = *slot; p.key = key; p.helloAt = NowMs(); p.name = util::StripControlChars(h.name); p.modBuild = h.modBuild;
        p.sameBuild = !h.modBuild.empty() && h.modBuild == game::ModBuild();
        p.mods.held = ModRulesOn(); p.mods.heldSinceMs = NowMs();   // no fighter until its ModList passes (ModRulesTick)
        sessionModsDirty_ = true;
        MeshRosterChanged(*slot);
        if (h.modBuild != game::ModBuild())
            HSM_LOG("host: slot %u (%s) runs mod build '%s', ours '%s'", *slot, h.name.c_str(), h.modBuild.c_str(), game::ModBuild().c_str());
        director_.OnJoin(*slot, NowMs());
        if (match_.phase() != MatchPhase::Idle && !(rejoined && slotTeam_.count(*slot))) AssignLateTeam(*slot);   // K6: a rejoiner keeps its team
        Welcome w; w.sessionId = sessionId_; w.slot = *slot; w.entity = Roster::EntityForSlot(*slot);
        w.snapshotHz = uint16_t(SnapshotHz()); w.map = currentLevel_; w.syncMode = uint8_t(syncMode_); w.modBuild = game::ModBuild();
        if (IsServer()) w.flags |= kWelcomeNoHostFighter;   // role=server: no host fighter to spectate or score
        if (MeshHost()) w.flags |= kWelcomeMesh;            // the PeerMap follows on the next tick
        if (PeerMapHost() && cfg_.peerPing) w.flags |= kWelcomePeerPing;   // rev 22: clients ping each other and report
        net_->Send(ev.peer, kChanReliable, Encode(w), true);
        if (!lobby_.Password().empty()) net_->Send(ev.peer, kChanReliable, Encode(LobbySecretMsg{lobby_.Password()}), true);   // so a new host keeps the lobby locked
        net_->Send(ev.peer, kChanReliable, Encode(leases_.Snapshot()), true);   // rev 32: every hand-off lease (its own stream's epoch too)
        SendAllBlobs(ev.peer);
        if (!migration_.DeferLevel(travelSeq_) && !SoloHere() && (InFightLevel() ||
            (HostHasTravel() && !IsMenuLevel(lastTravel_->level) && !IsSoloLevel(lastTravel_->level)))) SendRunningLevel(ev.peer);
        SendCryptRoomsTo(ev.peer);                     // rev 50: a shared Crypts run's rooms so far (none: nothing sent)
        if (gather_.Active()) {                        // Crypts: a gather is on; the joiner opens a run for the time left, or waits
            const bool gathers = gather_.Join(*slot, NowMs());
            net_->Send(ev.peer, kChanReliable, Encode(GatherMsg{gather_.phase(), gather_.LeftMs(NowMs()), gather_.seq(), gather_.together()}), true);
            HSM_LOG("crypts: %s joined during the gather: %s", h.name.c_str(),
                    gathers ? (gather_.together() ? "joins the shared Crypts for the time left" : "opens a run for the time left") : "too late; waits and fights as a fresh character");
            if (gather_.together()) {                  // PR E: a joiner mid-run gets the rooms, loot and doors above; its run is booked for the results
                runBook_.Add(*slot, h.name);
                HSM_LOG("crypt coop: %s joined mid-run: %zu room(s) with their loot and doors sent%s", h.name.c_str(), cryptRooms_.Size(),
                        gathers ? "" : "; too late to get in, it waits for the end");
                if (crypt::ResultsShowing(NowMs(), cryptResultsAt_)) net_->Send(ev.peer, kChanReliable, Encode(cryptResults_), true);
            }
        }
        HSM_LOG("host: '%s' joined as slot %u (%zu/%d fighters)", h.name.c_str(), *slot, roster_.size(), kMaxPlayers);
    }

    // ------------------------------------------------------------------ the shared Crypts run's rooms (rev 50, session/hsm_crypt_rooms.h)
    // Host: every room so far, to one joiner (reliable, in seq order). Nothing when no shared run has rooms.
    void SendCryptRoomsTo(uint32_t peer) {
        if (!net_ || cryptRooms_.Size() == 0) return;
        for (const crypt::CryptRoomMsg& m : cryptRooms_.All()) net_->Send(peer, kChanReliable, Encode(m), true);
        HSM_LOG("crypt room: %zu room(s) sent to a joiner", cryptRooms_.Size());
        game::cryptsloot::ForEachRecord([&](const std::vector<uint8_t>& b) { net_->Send(peer, kChanReliable, b, true); });   // PR D: the loot and doors so far
    }
    // Host: a client's rooms 1..count are built.
    void OnCryptRoomsBuilt(uint8_t slot, const crypt::CryptRoomsBuiltMsg& m) {
        if (!cryptReady_.Armed()) return;                                    // no shared run: nothing waits on it
        const uint16_t was = cryptReady_.Reported(slot);
        cryptReady_.Report(slot, m.count);
        if (cryptReady_.Reported(slot) != was)
            HSM_LOG("crypt room: %s built %u of %zu room(s)", NameOfSlot(slot).c_str(), unsigned(m.count), cryptRooms_.Size());
    }
    // Client: tell the host how many of the rooms (a prefix) are built; only when the count grew.
    void SendCryptRoomsBuilt(uint16_t count) {
        if (!net_ || !hostPeer_ || count <= cryptAckSent_) return;
        cryptAckSent_ = count;
        crypt::CryptRoomsBuiltMsg m; m.count = count;
        net_->Send(hostPeer_, kChanReliable, Encode(m), true);
    }
    // Client: a room from the host. Stored; the loader builds the contiguous prefix (CryptsRoomsTick).
    void OnCryptRoom(const crypt::CryptRoomMsg& m) {
        if (IsHost()) return;
        if (cryptRooms_.Receive(m))
            HSM_LOG("crypt room: #%u %s at (%.0f, %.0f, %.0f) yaw %.0f, generation %u, parent #%u", unsigned(m.seq), crypts::kRooms[m.catalog].name,
                    m.x, m.y, m.z, m.yaw, unsigned(m.generation), unsigned(m.parentSeq));
    }

    // The shared Crypts run's loot and doors (PR D, gameplay/crypts_loot.cpp): the host sends what its loot points placed and the state of its
    // doors; a client spawns them (its rooms are built first) and reports a take or an unlocked gate.
    void CryptsLootTick() {
        if (!net_) return;
        const bool host = IsHost();
        if (host ? !game::cryptscoop::Armed() : !game::cryptslayout::CoopLive()) return;
        game::cryptsloot::Env env;
        env.host = host;
        env.adapter = &adapter_;
        if (host) {
            for (const RosterMember& r : roster_.members())
                if (r.slot != kHostSlot) env.remotes.push_back(EntityActor(Roster::EntityForSlot(r.slot)));
            env.roomAt = [](double x, double y, double z) { return game::cryptscoop::RoomSeqAt(x, y, z); };
            env.sendLoot = [this](const crypt::CryptLootMsg& m) { net_->Broadcast(kChanReliable, Encode(m), true); };
            env.sendDoor = [this](const crypt::CryptDoorMsg& m) { net_->Broadcast(kChanReliable, Encode(m), true); };
        } else {
            env.roomBuilt = [this](uint16_t seq) { return cryptBuilt_.Has(seq); };
            env.allBuilt = [this]() { return cryptRooms_.Known() > 0 && cryptBuilt_.Prefix() >= cryptRooms_.Known(); };
            env.sendLoot = [this](const crypt::CryptLootMsg& m) { if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(m), true); };
            env.sendDoor = [this](const crypt::CryptDoorMsg& m) { if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(m), true); };
        }
        game::cryptsloot::Tick(NowMs(), env);
    }

    // Host: the shared Crypts loaded: arm the room reader (it numbers the rooms the host's director places and sends them) and the
    // hold on the clients' fighters. Any other level, or a client: the rule stays inert and the old rooms are forgotten.
    void CryptsCoopLevel() {
        const bool shared = SharedCryptsHere() && IsHost();
        game::cryptscoop::OnLevel(shared, NowMs());
        if (!IsHost()) {
            // A client: the loader (armed by FollowTravel) has started the Ambient level; each room is built as the host's CryptRoom arrives.
            cryptBuilt_.Clear(); cryptAckSent_ = 0;
            if (game::cryptslayout::CoopLive()) HSM_LOG("crypt room: building the host's rooms (%zu known so far)", cryptRooms_.Size());
            else cryptRooms_.Clear();                    // not the shared Crypts: no rooms to keep
            return;
        }
        cryptRooms_.Clear();
        game::cryptsloot::Reset();
        if (shared) cryptReady_.Arm(NowMs()); else cryptReady_.Disarm();
    }
    // Client: builds the rooms the host sent (the loader streams their levels), and tells the host how many of them, a prefix, stand.
    void CryptsCoopClientTick() {
        if (!net_ || IsHost() || !game::cryptslayout::CoopLive()) return;
        game::cryptslayout::CoopTick(adapter_, NowMs(), cryptRooms_, [this](uint16_t seq) { cryptBuilt_.Mark(seq); });
        const uint16_t prefix = cryptBuilt_.Prefix();
        if (prefix > cryptAckSent_) {
            HSM_LOG("crypt room: built %u/%u", unsigned(prefix), unsigned(cryptRooms_.Known()));
            SendCryptRoomsBuilt(prefix);
        }
    }
    // The stand-ins, the clients' bodies and the bots: the fighters the fall box and the area clear must spare in the shared Crypts.
    bool IsModFighter(const UObject* o) const {
        if (!o) return false;
        if (standIns_.IsStandIn(o)) return true;
        for (const Fighter& f : fighters_) if (f.actor.obj == o) return true;
        for (const auto& b : bots_) if (b.second.obj == o) return true;
        return false;
    }
    void CryptsCoopTick() {
        if (!net_ || !IsHost() || !game::cryptscoop::Armed()) return;
        game::cryptscoop::Env env;
        env.gameInstance = adapter_.GameInstance();
        env.hostPawn = adapter_.PlayerWillie(0);
        env.isDead = [this](UObject* w) { return adapter_.IsDead(w); };
        env.hostName = NameOfSlot(kHostSlot);
        env.lineClear = [this](const FVector& from, const FVector& to, const std::vector<UObject*>& ignore) { return adapter_.LineClear(from, to, ignore); };
        for (const RosterMember& r : roster_.members()) {
            if (r.slot == kHostSlot) continue;
            if (UObject* a = EntityActor(Roster::EntityForSlot(r.slot))) env.remotes.push_back({r.slot, NameOfSlot(r.slot), a});
        }
        env.onRoom = [this](const crypt::CryptRoomMsg& m) -> uint16_t {
            const crypt::CryptRoomMsg* sent = cryptRooms_.Add(m);
            if (!sent) { HSM_LOG("crypt room: the room list is full (%zu); this room is not sent", cryptRooms_.Size()); return 0; }
            net_->Broadcast(kChanReliable, Encode(*sent), true);
            HSM_LOG("crypt room: #%u %s at (%.0f, %.0f, %.0f) yaw %.0f, generation %u, parent #%u, entrance %u, flags %u: sent", unsigned(sent->seq),
                    crypts::kRooms[sent->catalog].name, sent->x, sent->y, sent->z, sent->yaw, unsigned(sent->generation), unsigned(sent->parentSeq),
                    unsigned(sent->startEntrance), unsigned(sent->flags));
            return sent->seq;
        };
        game::cryptscoop::Tick(NowMs(), env);
    }

    // Host: a guest left the match for the lobby (BackToLobby 72, session/hsm_bench.h). Its slot is benched until the host's next
    // Travel: the fighter falls as a leaver's does (the round is resolved without it), its body goes from every machine, its
    // hand-off leases are freed and its input is let go, and it gets no body again (SpawnDue, RespawnEntity). The connection stays:
    // the guest waits in the lobby, and a leave from there frees the slot once (OnClientLeft).
    void OnBackToLobby(uint8_t slot, const BackToLobbyMsg& m) {
        const uint8_t e = Roster::EntityForSlot(slot);
        const BenchVerdict v = BenchVerdictOf(IsHost(), MatchLevel(), slot, GatherOn(), progression_ || oneFight_ || lobby_.Progression(), m.seq, travelSeq_,
                                              bench_.Benched(e, travelSeq_));
        if (v != BenchVerdict::Bench || !roster_.BySlot(slot)) {
            HSM_LOG("host: slot %u BACK TO LOBBY ignored: %s (its travel #%u, now #%u)", unsigned(slot), BenchVerdictText(v), m.seq, travelSeq_);
            return;
        }
        bench_.Bench(e, travelSeq_);
        LeaverFalls(slot);
        FreeSlotLeases(slot); ReleaseInputs(slot); props_.SlotLeft(slot);
        BenchEntity(e, "back to the lobby");
        director_.Forget(e);
        infoDirty_ = true;
        ui::Notify(notices::WentBackToLobby(NameOfSlot(slot)));
        HSM_LOG("host: slot %u (entity %u) went back to the lobby; benched until the next travel (#%u)", unsigned(slot), unsigned(e), travelSeq_);
    }

    // A Steam member who drops mid-match keeps slot, fighter and score for ReservationTable's window.
    void OnClientLeft(uint32_t peer) {
        peerSilence_.Forget(peer);
        sessionModsDirty_ = true;
        auto it = peers_.find(peer);
        if (it == peers_.end()) return;
        uint8_t slot = it->second.slot;
        uint64_t key = it->second.key;
        vote_.Left(key);
        if (gather_.Active()) gather_.Leave(slot);     // Crypts: not waited for; a rejoin gathers afresh
        if (gather_.Active() && gather_.together()) runBook_.OnLeft(slot);   // the shared run's results list it as having left
        peers_.erase(it);
        MeshRosterChanged(slot);
        props_.SlotLeft(slot);
        FreeSlotLeases(slot);                           // a hand-off it held or was in ends
        ReleaseInputs(slot);                            // host physics: its held body lets go of everything
        bool steamKey = !(key >> 63);
        // Benched (it went back to the lobby, then left it): its fall, body and leases were done at the bench, and a rejoin has no
        // match to come back to, so no reservation: the slot is freed now, once (session/hsm_bench.h SlotBench::Leave).
        const bool benched = bench_.Leave(Roster::EntityForSlot(slot), travelSeq_);
        if (benched) HSM_LOG("host: slot %u left the lobby while benched; freeing it", unsigned(slot));
        if (!benched && match_.phase() != MatchPhase::Idle && steamKey && reservations_.Reserve(key, slot, NowMs())) {
            LeaverFalls(slot);   // K1: the held body can't be hit (claims to a gone owner are dropped), so the fall is recorded now
            HSM_LOG("host: slot %u dropped mid-match; holding it for a rejoin", slot);
            return;
        }
        RemoveMember(slot, key);
    }

    // K1/K2: a leaver in a fought phase falls (no kill credited; a Duel round goes to whoever is left) and stays down.
    void LeaverFalls(uint8_t slot) {
        const uint8_t e = Roster::EntityForSlot(slot);
        if (!match_.Has(e) || !CombatPhase(match_.phase()) || match_.Gone(e)) return;   // gone already (a bench, a reservation): it fell then
        std::erase(respawnQueue_, e);
        if (match_.Alive(e)) HandleDeath(e, 0, NowMs());
        match_.Leave(e, NowMs());
    }

    void RemoveMember(uint8_t slot, uint64_t key) {
        bench_.Leave(Roster::EntityForSlot(slot), travelSeq_);   // kicked, or a reservation ran out: the bench is over with the slot
        LeaverFalls(slot);
        slotTeam_.erase(slot);   // K6: the slot's next player picks a team afresh
        roleOf_.erase(Roster::EntityForSlot(slot));
        kills_.Forget(Roster::EntityForSlot(slot)); kills_.ForgetAttacker(Roster::EntityForSlot(slot));   // K3
        roster_.Remove(key);
        DespawnFighter(slot);
        ForgetPoseStream(Roster::EntityForSlot(slot));
        standIns_.Forget(Roster::EntityForSlot(slot)); severs_.Forget(Roster::EntityForSlot(slot)); gore_.Forget(Roster::EntityForSlot(slot)); lives_.erase(Roster::EntityForSlot(slot));
        claims_.Forget(Roster::EntityForSlot(slot)); fx_.Forget(Roster::EntityForSlot(slot)); equip_.Forget(Roster::EntityForSlot(slot));
        grabs_.Forget(Roster::EntityForSlot(slot)); deflectSeen_.Reset(Roster::EntityForSlot(slot));
        VoiceForget(Roster::EntityForSlot(slot));
        props_.SlotLeft(slot); props_.ForgetEntity(Roster::EntityForSlot(slot));
        hostBlobs_.DropSlot(slot);
        if (slot < ownLoadout_.size()) { ownLoadout_[slot].clear(); ownBlobId_[slot] = 0; }
        if (slot < dealtBlob_.size()) dealtBlob_[slot] = 0;
        if (uint8_t e = director_.OnLeave(slot)) { Despawn dp; dp.entity = e; net_->Broadcast(kChanReliable, Encode(dp), true); }
        match_.RemoveFighter(Roster::EntityForSlot(slot)); infoDirty_ = true;
        HSM_LOG("host: slot %u left", slot);
        if (match_.Vacant(Roster::EntityForSlot(slot)))
            HSM_LOG("host: Tournament: entity %u's place stays open until the fight is due", unsigned(Roster::EntityForSlot(slot)));
    }

    // ------------------------------------------------------------------ match (host)
    int8_t TeamOfSlot(uint8_t slot) const { auto it = slotTeam_.find(slot); return it == slotTeam_.end() ? kNoTeam : it->second; }

    // Progression's optional One life row is only active for the current career fight. The lobby keeps its hidden row
    // while a normal Free Mode Players-vs-Bots/Zombies match is selected, so idle-level checks use the lobby context too.
    bool ProgressionOneLifeEnabled() {
        if (adapter_.FreeModeActive()) return false;
        if (progression_ && match_.config().progressionOneLife) return true;
        return steamMode() && lobby_.InLobby() && lobby_.Progression() && lobby_.config().progressionOneLife;
    }
    bool ProgressionOneLifeEliminated(uint8_t entity) {
        if (!ProgressionOneLifeEnabled() || entity < 1 || entity > kMaxFighters) return false;
        return match_.OneLifeEliminated(entity) || progressionEliminations_.Contains(ScoreId(entity), entity);
    }
    void RecordProgressionElimination(uint8_t entity, const char* why) {
        if (!ProgressionOneLifeEnabled() || !match_.Has(entity) || match_.TeamOf(entity) != kHumanTeam) return;
        if (!match_.MarkOneLifeEliminated(entity)) return;   // only a living human death can enter the tracker
        const uint64_t id = ScoreId(entity);
        if (progressionEliminations_.Mark(id, entity))
            HSM_LOG("progression: one-life: entity %u (%s) is out for later rounds (%s; %s)", unsigned(entity),
                    NameOfSlot(uint8_t(entity - 1)).c_str(), why && *why ? why : "death", id ? "stable identity" : "entity fallback");
    }
    void ApplyProgressionEliminations() {
        if (!ProgressionOneLifeEnabled()) return;
        for (const RosterMember& m : roster_.members()) {
            if (!progressionEliminations_.Contains(ScoreId(m.entity), m.entity)) continue;
            if (match_.MarkOneLifeEliminated(m.entity))
                HSM_LOG("progression: one-life: entity %u starts this round spectating", unsigned(m.entity));
        }
    }
    bool ProgressionOneLifeHasLivingHuman() {
        if (!ProgressionOneLifeEnabled()) return true;
        for (const RosterMember& m : roster_.members())
            if (match_.Has(m.entity) && !ProgressionOneLifeEliminated(m.entity)) return true;
        return false;
    }

    uint8_t EntityOf(UObject* willie) {
        if (!willie) return 0;
        if (willie == hostWillie_) return 1;
        for (uint8_t s = 1; s < kMaxFighters; ++s) if (fighters_[s].actor.obj == willie) return Roster::EntityForSlot(s);
        for (auto& [e, ref] : bots_) if (ref.obj == willie) return e;
        return 0;
    }

    std::vector<UObject*> StandInActors() const {
        std::vector<UObject*> out;
        for (uint8_t e = 1; e <= kMaxWillies; ++e) if (UObject* w = standIns_.ActorOf(e)) out.push_back(w);
        return out;
    }
    UObject* EntityActor(uint8_t e) {
        if (e >= 1 && e <= kMaxFighters) return FighterActor(uint8_t(e - 1));
        auto it = bots_.find(e);
        return it != bots_.end() && adapter_.StillValid(it->second.obj, it->second.index) ? it->second.obj : nullptr;
    }

    // Owner sync: every machine resolves contacts between the fighters it simulates itself, natively, with the same
    // rule; a contact with a stand-in runs on to Deal Complex Damage, where game::Claims decides it. A clash of my
    // weapon with a stand-in's weapon is noted for the parry rule.
    bool HitHook(UObject* obj, UFunction* fn, void* params) {
        if (params && recorder_.Recording()) RecordHit(obj, fn, params);
        if (!net_ || !params || !inFight_) return false;
        int32_t off = OtherActorOffset(fn);
        if (off < 0) return false;
        UObject* other = nullptr;
        if (!HitOtherActor(fn, params, off, other)) return false;
        // Cheap first (test 5: bodies against the ground were most of the 8970 calls of one Abyss frame): a contact
        // with no weapon on either side has no attacker, so it is never blocked or credited; what a class
        // is gets looked up once per class, whom an actor belongs to once per frame.
        const HitKind selfKind = HitKindOf(obj), otherKind = HitKindOf(other);
        props_.NoteContact(obj, other, selfKind, otherKind);
        if (hitProbe_.On()) ProbeContact(obj, other, fn, params);
        const bool selfWeapon = selfKind == HitKind::Weapon, otherWeapon = otherKind == HitKind::Weapon;
        if (selfWeapon && otherWeapon) { NoteWeaponClash(obj, other, fn, params); return false; }
        if (!selfWeapon && !otherWeapon) return false;
        UObject* weapon = selfWeapon ? obj : other;
        UObject* victim = selfWeapon ? (otherKind == HitKind::Willie ? other : FighterOfThisFrame(other)) : obj;
        if (!victim || HitKindOf(victim) != HitKind::Willie) return false;
        UObject* attacker = FighterOfThisFrame(weapon);
        uint8_t ve = OwnedEntityOf(victim);
        uint8_t ae = attacker ? OwnedEntityOf(attacker) : 0;
        if (!ve && selfWeapon && other == victim && hitProbe_.On()) claims_.ProbeBoltContact(weapon, victim, ae);
        if (!ve) return false;                        // not a session fighter (e.g. a stock foe being removed), or a stand-in
        if (!CombatEnabled()) { ++hitsBlocked_; return true; }
        bool ff = IsHost() ? match_.config().friendlyFire : info_.friendlyFire;
        if (!HitAllowed(true, ae ? KnownTeam(ae) : kNoTeam, KnownTeam(ve), ff)) { ++hitsBlocked_; return true; }
        if (ae && ae != ve && IsHost()) { kills_.OnHit(ve, ae, NowMs()); TagNoteHit(ae, ve); }
        else if (ae && ae != ve && ve <= kMaxFighters) nativeHits_[ve] = {ae, game::SteadyNowMs()};   // a hand-off: two fighters simulated here
        return false;
    }

    // A contact between my side and a stand-in's, for the log: here, before the weapon rule below, because a blocker on a
    // stand-in may never reach it. A fighter's worn gear is no weapon, so what a side belongs to is asked of every actor.
    void ProbeContact(UObject* obj, UObject* other, UFunction* fn, void* params) {
        UObject* a = HitKindOf(obj) == HitKind::Willie ? obj : FighterOfThisFrame(obj);
        UObject* b = HitKindOf(other) == HitKind::Willie ? other : FighterOfThisFrame(other);
        if (!a || !b || a == b) return;
        const uint8_t sa = standIns_.EntityOf(a), sb = standIns_.EntityOf(b);
        if (!sa == !sb || !OwnedEntityOf(sa ? b : a)) return;   // two of mine, two stand-ins, or a stranger
        const uint8_t entity = sa ? sa : sb;
        UObject* willie = sa ? a : b;
        const VitalsMsg* v = standIns_.Vitals(entity);
        hitProbe_.OnHit(entity, willie, adapter_.Mesh(willie), sa != 0, v && (v->flags & 7), fn, params, game::SteadyNowMs());
    }

    // One stand-in per health report: a census walks every component it has.
    void ProbeCensus() {
        if (UObject* me = adapter_.PlayerWillie(0)) hitProbe_.ArmorAudit(0, me, adapter_.Mesh(me));   // the baseline: the game's own body
        for (size_t i = 0; i < kMaxWillies; ++i) {
            probeCursor_ = uint8_t(probeCursor_ % kMaxWillies + 1);
            if (UObject* w = standIns_.ActorOf(probeCursor_)) { hitProbe_.Census(probeCursor_, w, adapter_.Mesh(w)); hitProbe_.ArmorAudit(probeCursor_, w, adapter_.Mesh(w)); return; }
        }
    }

    // The recorder's Hit events, single player too: a weapon against a fighter or another weapon, or fighter against
    // fighter. Contacts with anything else (the ground, walls) and a fighter's own gear against itself are skipped.
    void RecordHit(UObject* obj, UFunction* fn, void* params) {
        const int32_t off = OtherActorOffset(fn);
        if (off < 0) return;
        UObject* other = nullptr;
        if (!HitOtherActor(fn, params, off, other)) return;
        const HitKind a = HitKindOf(obj), b = HitKindOf(other);
        if (a == HitKind::Other || b == HitKind::Other || obj == other) return;
        UObject* fa = a == HitKind::Willie ? obj : FighterOfThisFrame(obj);
        UObject* fb = b == HitKind::Willie ? other : FighterOfThisFrame(other);
        if (fa == fb) return;   // the same fighter's own gear, or two loose weapons
        FVector impulse{};
        if (const int32_t imp = NormalImpulseOffset(fn); imp >= 0)
            std::memcpy(&impulse, static_cast<uint8_t*>(params) + imp, sizeof impulse);
        if (a != HitKind::Weapon && b == HitKind::Weapon) recorder_.Hit(other, obj, fb, fa, true, impulse);   // the weapon strikes
        else recorder_.Hit(obj, other, fa, fb, a == HitKind::Weapon, impulse);
    }

    void NoteWeaponClash(UObject* a, UObject* b, UFunction* fn, void* params) {
        UObject* fa = FighterOfThisFrame(a);
        UObject* fb = FighterOfThisFrame(b);
        const uint8_t sa = standIns_.EntityOf(fa), sb = standIns_.EntityOf(fb);
        if (sa && !sb && OwnedEntityOf(fb)) { claims_.NoteClash(sa, a); SendDeflect(OwnedEntityOf(fb), sa, a, fn, params, 1.0); }
        else if (sb && !sa && OwnedEntityOf(fa)) { claims_.NoteClash(sb, b); SendDeflect(OwnedEntityOf(fa), sb, b, fn, params, -1.0); }
    }
    // Rev 42 (deflect=1): my weapon met theirWeapon, held by defender's stand-in. Its owner never saw the clash if my
    // fighter was elsewhere on its screen, so the knock its weapon took here goes to it (sync/hsm_remote.h Deflect). The
    // hit event's Normal Impulse is the one on the event's own component: sign +1 when that is their weapon, -1 when mine.
    void SendDeflect(uint8_t from, uint8_t defender, UObject* theirWeapon, UFunction* fn, void* params, double sign) {
        if (!cfg_.deflect || HostPhysics() || !from || !params) return;
        const int32_t off = NormalImpulseOffset(fn);
        UObject* standIn = standIns_.ActorOf(defender);
        if (off < 0 || !standIn) return;
        int slot = -1;
        if (UObject** r = Field<UObject*>(standIn, "Weapon R"); r && *r == theirWeapon) slot = 0;
        else if (UObject** l = Field<UObject*>(standIn, "Weapon L"); l && *l == theirWeapon) slot = 1;
        if (slot < 0) return;
        FVector imp{};
        std::memcpy(&imp, static_cast<uint8_t*>(params) + off, sizeof imp);
        sync::RemoteWriteMsg m;
        if (!deflects_.Make(from, defender, slot, sync::V3{imp.x * sign, imp.y * sign, imp.z * sign}, game::SteadyNowMs(), m)) return;
        SendRemote(m);
        if (cfg_.combatCopies && net_) {   // rev 42: the knock's unreliable copy (the owner keeps the first: DeflectFresh)
            if (IsHost()) { if (std::optional<uint32_t> to = PeerOfSlot(OwnerSlotOf(m.target, leases_.holders()))) net_->Send(*to, kChanUnreliable, Encode(m), false); }
            else if (hostPeer_) net_->Send(hostPeer_, kChanUnreliable, Encode(m), false);
        }
        ++deflectsTx_;
    }

    // What a contact's actor is, per class: hit events fire thousands of times a frame. Not remembered while the
    // fighter class is not known yet (a Willie would read as other); dropped on a level change.
    using HitKind = game::ObjectSync::HitKind;
    HitKind HitKindOf(UObject* o) {
        if (!o) return HitKind::Other;
        UClass* c = ClassOf(o);
        if (c && c == adapter_.KnownWillieClass()) return HitKind::Willie;
        const auto id = IdentityOf(reinterpret_cast<const UObject*>(c));
        auto it = hitKind_.find(c);
        if (it != hitKind_.end() && it->second.ident == id) return it->second.kind;
        const HitKind k = adapter_.IsWillie(o) ? HitKind::Willie : adapter_.IsWeapon(o) ? HitKind::Weapon : HitKind::Other;
        if (k != HitKind::Other || adapter_.KnownWillieClass()) hitKind_.insert_or_assign(c, HitClass{id, k});
        return k;
    }
    // Adapter::FighterOf (attach parents, a weapon's holder) once per actor per frame; Tick starts each frame empty.
    UObject* FighterOfThisFrame(UObject* actor) {
        if (!actor) return nullptr;
        auto it = fighterOfFrame_.find(actor);
        if (it != fighterOfFrame_.end()) return it->second;
        UObject* f = adapter_.FighterOf(actor);
        fighterOfFrame_.emplace(actor, f);
        return f;
    }

    // Hit events fire thousands of times a second: the parameter offset is looked up once per function. An offset counts
    // only for the function it was looked up on: one freed inside the level leaves its address to another function, with
    // another layout (the hook's fn is the engine's own, so live: its slot and name are compared directly).
    int32_t OtherActorOffset(UFunction* fn) {
        const util::ObjectIdent id = IdentityOf(reinterpret_cast<UObject*>(fn));
        auto it = otherActorOffset_.find(fn);
        if (it != otherActorOffset_.end() && it->second.ident == id) return it->second.off;
        FProperty* p = FindProperty(fn, "OtherActor");
        int32_t off = p ? PropertyOffset(p) : -1;
        otherActorOffset_[fn] = {id, off};
        return off;
    }

    // "NormalImpulse" (an FVector) of a hit signature, -1 without one; looked up once per function like OtherActor.
    int32_t NormalImpulseOffset(UFunction* fn) {
        const util::ObjectIdent id = IdentityOf(reinterpret_cast<UObject*>(fn));
        auto it = normalImpulseOffset_.find(fn);
        if (it != normalImpulseOffset_.end() && it->second.ident == id) return it->second.off;
        FProperty* p = FindProperty(fn, "NormalImpulse");
        int32_t off = p && PropertyType(p) == "StructProperty" ? PropertyOffset(p) : -1;
        normalImpulseOffset_[fn] = {id, off};
        return off;
    }

    // A hit event's OtherActor, read at off. False when the slot holds something that is no object in the object array
    // (public #3343, #3417, #3973, #3979, #3297: packed integers read as OtherActor crashed IsA); a null actor is kept, as
    // the engine sends it. A cheap check, not LiveObject: the hit hook runs thousands of times a frame.
    bool HitOtherActor(UFunction* fn, void* params, int32_t off, UObject*& other) {
        other = *reinterpret_cast<UObject**>(static_cast<uint8_t*>(params) + off);
        if (!other || InObjectArray(other)) return true;
        if (util::ReportDue(++hitJunk_))
            HSM_LOG("session: hit hook: OtherActor %p at +%d of %s (params %d bytes, index %d) is not an object (skipped; %llu so far)",
                    static_cast<void*>(other), off, ObjectName(reinterpret_cast<UObject*>(fn)).c_str(), ParamsSize(fn),
                    ObjectIndex(reinterpret_cast<UObject*>(fn)), static_cast<unsigned long long>(hitJunk_));
        other = nullptr;
        return false;
    }

    int8_t KnownTeam(uint8_t e) {
        if (IsHost()) return bots_.count(e) ? HitTeamOf(BotSide(e)) : match_.TeamOf(e);   // a free-for-all stock bot is on no team
        for (const FighterEntry& f : info_.fighters) if (f.entity == e) return f.team;
        return kNoTeam;
    }

    // A player joining a running match keeps everyone else's team and goes to their pick or the smallest team.
    void AssignLateTeam(uint8_t slot) {
        if (HasRoles(match_.config().format)) {          // Riot, Juggernaut: never a special role, and the rest's side
            const uint8_t e = Roster::EntityForSlot(slot);
            const FighterRole r = LateJoinerRole(match_.config().format, match_.config(), e, roleSeed_, roleRematch_);
            roleOf_[e] = r.id; slotTeam_[slot] = r.team; rolesDirty_ = true;
            HSM_LOG("host: roles: entity %u joins as %s (role %u, team %d)", unsigned(e), RoleName(r.id), unsigned(r.id), int(r.team));
            return;
        }
        if (IsInfection(match_.config().format)) {       // a fighter joining a running Infection match is infected
            slotTeam_[slot] = InfectionLateJoinerTeam();
            HSM_LOG("host: infection: entity %u joins infected", unsigned(Roster::EntityForSlot(slot)));
            return;
        }
        std::vector<TeamRequest> req;
        for (const auto& [s, t] : slotTeam_) req.push_back({s, kNoTeam, t});
        TeamRequest mine; mine.slot = slot;
        if (steamMode()) if (const RosterMember* m = roster_.BySlot(slot))
            for (const game::LobbyMember& lm : lobby_.members()) if (lm.id == m->key) { mine.pick = int8_t(lm.team); mine.hostOverride = int8_t(lm.hostOverride); }
        req.push_back(mine);
        slotTeam_[slot] = ResolveTeams(req, match_.config().format, match_.config().teams)[slot];
    }

    // Riot, Juggernaut: deals the roles to the roster (AssignRoles) and puts each fighter on its role's team, in the match too
    // when it runs (a rematch deals them again). Every other format has none.
    void DealRoles(const MatchConfig& cfg) {
        roleOf_.clear();
        if (!HasRoles(cfg.format)) return;
        std::vector<uint8_t> entities;
        for (const RosterMember& m : roster_.members()) entities.push_back(m.entity);
        for (const auto& [e, r] : AssignRoles(cfg.format, cfg, entities, roleSeed_, roleRematch_)) {
            roleOf_[e] = r.id; slotTeam_[uint8_t(e - 1)] = r.team;
            match_.SetTeam(e, r.team);
            HSM_LOG("host: roles: entity %u is %s (role %u, team %d, tier %u)", unsigned(e), RoleName(r.id), unsigned(r.id), int(r.team), unsigned(r.tier));
        }
        if (IsChaos(cfg.format)) {
            const ChaosRound r = ChaosRoundOf(roleSeed_, roleRematch_);
            HSM_LOG("host: chaos: deal %u: damage %u%%, dead weight %u%%, weapon weight %u%%", roleRematch_, unsigned(r.damagePct), unsigned(r.deadWeightPct), unsigned(r.weaponWeightPct));
        }
        rolesDirty_ = true;
    }
    // Giants (public #2155): one fighter of each team is its Giant (AssignGiants), dealt after the teams are (a shuffle included)
    // and again at every rematch, so the teammates take turns. The team stays the fighter's own.
    void DealGiants(const MatchConfig& cfg, const char* when) {
        if (!HasGiants(cfg)) return;
        for (auto it = roleOf_.begin(); it != roleOf_.end();) it = it->second == kRoleGiant ? roleOf_.erase(it) : std::next(it);
        std::map<uint8_t, int8_t> teamOf;
        for (const RosterMember& m : roster_.members()) {
            auto t = slotTeam_.find(m.slot);
            teamOf[m.entity] = t == slotTeam_.end() ? kNoTeam : t->second;
        }
        std::string who;
        for (uint8_t e : AssignGiants(teamOf, roleSeed_, roleRematch_)) {
            roleOf_[e] = kRoleGiant;
            who += " " + std::to_string(unsigned(e)) + "=" + TeamName(teamOf[e]);
        }
        rolesDirty_ = true; infoDirty_ = true;
        HSM_LOG("host: giants %s:%s", when, who.empty() ? " none (no teams)" : who.c_str());
    }
    // Infection: deals the patient zeros (AssignInfection) to the roster, in the match too when it runs (a rematch deals them again).
    void DealInfection(const MatchConfig& cfg) {
        if (!IsInfection(cfg.format)) return;
        std::vector<uint8_t> entities;
        for (const RosterMember& m : roster_.members()) entities.push_back(m.entity);
        const std::map<uint8_t, int8_t> teams = AssignInfection(entities, infectionSeed_, infectionRematch_);
        for (const auto& [e, t] : teams) {
            slotTeam_[uint8_t(e - 1)] = t;
            match_.SetTeam(e, t);
            HSM_LOG("host: infection: entity %u starts %s", unsigned(e), t == kInfectedTeam ? "infected (patient zero)" : "a survivor");
        }
        infoDirty_ = true;
    }
    // Shuffle teams (#772): a seed for each deal, so two deals in the same millisecond still differ.
    uint32_t ShuffleSeed() { return NowMs() * 2654435761u + ++shuffleN_ * 2246822519u; }
    void LogShuffle(const char* when, const std::map<uint8_t, int8_t>& deal) {
        std::string who;
        for (const auto& [slot, team] : deal) who += " " + std::to_string(unsigned(Roster::EntityForSlot(slot))) + "=" + TeamName(team);
        HSM_LOG("host: teams shuffled %s (%zu players):%s", when, deal.size(), who.c_str());
    }
    // A rematch or a new round under the Shuffle teams row: the roster is dealt again at random and balanced. Nobody's pick counts,
    // and the host's moves in the lobby go with it (a fresh deal; the row's hint says so).
    void ShuffleRoster(const char* when) {
        const MatchConfig cfg = Sanitize(match_.config());
        std::vector<TeamRequest> req;
        for (const RosterMember& m : roster_.members()) { TeamRequest r; r.slot = m.slot; req.push_back(r); }
        const std::map<uint8_t, int8_t> deal = ShuffleTeams(req, cfg.format, cfg.teams, ShuffleSeed());
        for (const auto& [slot, team] : deal) { slotTeam_[slot] = team; match_.SetTeam(Roster::EntityForSlot(slot), team); }
        infoDirty_ = true;
        LogShuffle(when, deal);
        if (steamMode() && IsHost())
            for (const game::LobbyMember& lm : lobby_.members())
                if (lm.hostOverride >= 0) { lobby_.ClearOverrides(); break; }
    }
    // The role id of a fighter on the host.
    uint8_t RoleIdOf(uint8_t entity) const { auto it = roleOf_.find(entity); return it == roleOf_.end() ? kRoleFighter : it->second; }
    // A fighter's role on this machine: the host's dealt one, a client's from the MatchInfo (the host sends it ahead of the
    // fighter's Spawn, FlushRoles). The Fighter (every format without roles) changes nothing.
    FighterRole RoleOf(uint8_t entity) const {
        if (IsHost()) return RoleSpec(RoleIdOf(entity), match_.config());
        uint8_t id = kRoleFighter;
        for (const FighterEntry& f : info_.fighters) if (f.entity == entity) id = f.role;
        MatchConfig c; c.gear = Gear(info_.gear); c.tier = info_.tier;
        return RoleSpec(id, c);
    }
    // A mod-spawned body comes up with its role's Weight and Height (the Height only here: a live change is unverified).
    // A player's class Body row (#3780), honoured in an Unrestricted classes lobby only; every machine reads the same lobby data.
    ClassBody BodyOf(uint8_t entity) {
        if (entity == 0 || entity >= kFirstBotEntity || !lobby_.InClassesLobby() || !lobby_.InUnrestrictedLobby()) return ClassBody::Human;
        if (entity == (IsHost() ? HostEntity() : world_.myEntity())) return BodyInLobby(MyClass().body, true);
        std::string reported;
        if (IsHost()) reported = ReportedSheet(entity);
        else for (const FighterEntry& f : info_.fighters) if (f.entity == entity && f.steamId) reported = MemberSheet(f.steamId);   // the host's MatchInfo names the player (it goes out before the Spawns)
        const auto sheet = DecodeClass(reported);
        return sheet ? BodyInLobby(sheet->body, true) : ClassBody::Human;
    }
    void ApplyRole(game::Adapter::SpawnOptions& o, uint8_t entity) {
        if (const ClassBody body = BodyOf(entity); body != ClassBody::Human) {
            const char* was = o.fighterClass;
            o.fighterClass = FighterClassWithBody(o.fighterClass, int(body));
            if (o.fighterClass != was) HSM_LOG("classes: entity %u spawns in a %s body (its class's Body row)", entity, ClassBodyName(body));
        }
        const FighterRole r = RoleOf(entity);
        if (r.id == kRoleFighter) return;
        o.weight = r.weight; o.height = r.height; o.bare = r.bare; o.noArmour = r.noArmour;
        if (r.id == kRoleJuggernaut || r.id == kRoleGiant) o.height = HeightForScale(cfg_.juggernautScale);   // INI juggernaut_scale, as the passport Height (#623)
        const RosterMember* m = IsHost() ? roster_.ByEntity(entity) : nullptr;
        HSM_LOG("roles: %s role %u tier %u weight %.2f height %.2f", m ? m->name.c_str() : NameOf(info_, entity).c_str(), unsigned(r.id), unsigned(r.tier), r.weight, o.height);
    }
    // Roles dealt since the last MatchInfo go out before the Spawns that need them (same reliable channel, so in order).
    void FlushRoles() { if (rolesDirty_) BroadcastInfo(NowMs()); }

    // Item 8: a match starts only while every joined player runs this mod build (their Hello), unless allow_build_mismatch=1.
    // The rule is match/hsm_start_gate.h, the page's too. Every peer here sent its Hello, so a missing build is an older
    // HSMMod. `whole` also asks who hosts, the game mode and the mode's player count (what a click on START asks); else only
    // the builds (the server's rotation, the match tick). Logs each new warning once.
    StartVerdict HostStartVerdict(bool whole, bool progression) {
        std::vector<PeerBuild> others;
        for (const auto& [peer, p] : peers_) others.push_back({p.name, p.modBuild, true});
        const std::string mine = game::ModBuild();
        const std::string warn = BuildWarning(mine, others);
        if (net_ && warn != buildWarnLogged_) {
            buildWarnLogged_ = warn;
            if (!warn.empty())
                HSM_LOG("host: %s (ours '%s')%s", warn.c_str(), mine.c_str(),
                        cfg_.allowBuildMismatch ? "; allow_build_mismatch=1, starting anyway" : "; no match starts until every build matches");
        }
        if (net_ && lobby_.InLobby()) {
            const size_t missing = (lobby_.members().size() - 1 > peers_.size()) ? lobby_.members().size() - 1 - peers_.size() : 0;
            if (missing && missing != notJoinedLogged_) {
                notJoinedLogged_ = missing;
                HSM_LOG("host: %zu lobby member(s) not joined yet; starting", missing);
            }
        }
        StartInputs in;
        in.host = true; in.progression = true;            // the builds alone
        in.allowMismatch = cfg_.allowBuildMismatch; in.mine = mine; in.peers = std::move(others);
        if (whole) {
            in.host = !net_ || IsHost();
            in.hasMode = lastGameMode_ != nullptr;
            in.progression = progression;
            if (!progression && !IsServer() && lobby_.IsHost()) {   // Duel is for exactly 2 players, Last Man Standing needs 2 or more
                const ModeAvail av = ModeAvailable(lobby_.config(), lobby_.PlayerCount());   // Grave Robbers and the Crypts run's Together: refused without [mod] crypts_coop=1
                in.modeOk = av.ok; in.modeHint = av.hint;
            }
        }
        return EvaluateStart(in);
    }
    bool BuildsAllowStart() { return HostStartVerdict(false, true).ok; }

    // role=server: the server_* keys. teams = two teams, survival = players vs bots.
    Format ServerFormat() const {
        Format f = Format::FreeForAll;
        if (!ParseServerFormat(cfg_.serverFormat, &f)) return Format::FreeForAll;
        return f;
    }
    // server_teams, unless the format word (teams3, teams4) says the count.
    int ServerTeams() const {
        Format f = Format::FreeForAll; int teams = 2;
        if (ParseServerFormat(cfg_.serverFormat, &f, &teams) && teams != 2) return teams;
        return cfg_.serverTeams;
    }
    MatchConfig ServerMatchConfig() const {
        MatchConfig c;
        c.format = ServerFormatFor(ServerFormat(), int(roster_.size()));   // a duel runs as Last Man Standing unless exactly two are in
        c.teams = uint8_t(ServerTeams());
        c.scoreLimit = cfg_.serverScoreLimit > 0 ? uint16_t(cfg_.serverScoreLimit) : DefaultScoreLimit(c.format);
        c.timeLimitS = uint16_t(cfg_.serverTimeLimitS);
        c.friendlyFire = false; c.gear = Gear::Own;
        c.hostPhysics = cfg_.hostPhysics;
        c.damagePct = cfg_.serverDamagePct < 0 ? kDamageStock : uint16_t(cfg_.serverDamagePct);
        return Sanitize(c);
    }

    // The player damage every machine runs (match/hsm_damage.h): the host's lobby or server_damage; a client takes the
    // Steam lobby's, or the host's MatchInfo on a direct connection.
    uint16_t SessionDamage() const {
        if (ChaosHost()) return ChaosRoundOf(roleSeed_, roleRematch_).damagePct;   // Chaos: the round's own, the host's draw
        if (!IsHost() && IsChaos(Format(info_.format)) && info_.phase != uint8_t(MatchPhase::Idle)) return info_.damagePct;   // ... which the MatchInfo carries
        if (IsServer()) return ServerMatchConfig().damagePct;
        if (steamMode() && lobby_.InLobby()) return lobby_.DamagePct();
        return IsHost() ? kDamageStock : info_.damagePct;
    }

    // The lobby's physics overrides apply to host and clients alike. At 100% the host keeps its own
    // Bone Snapping rate and clients still receive that rate through MatchInfo.
    std::array<float, kPinnedPhysics> HostWeights() const {
        MatchConfig c;
        if (IsServer()) c = ServerMatchConfig();
        else if (steamMode() && lobby_.InLobby()) {
            c.boneFragilityPct = lobby_.BoneFragilityPct();
            c.deadWeightPct = lobby_.DeadWeightPct();
        }
        std::array<float, kPinnedPhysics> p = kUnpinnedPhysics;
        if (c.boneFragilityPct != 100)
            p[kPinnedBoneSnapping] = BoneSnappingRate(game::OwnPhysics()[kPinnedBoneSnapping], c.boneFragilityPct);
        p[kPinnedDeadWeight] = WeightScale(ChaosHost() ? ChaosRoundOf(roleSeed_, roleRematch_).deadWeightPct : c.deadWeightPct);
        // Weapon weight stays unpinned. Half Sword 0.6.1.5 has no weapon mass fields (damage_pin.cpp).
        return p;
    }
    // Chaos runs on this host: its rounds draw the damage and the weights (ChaosRoundOf) and every fighter's role.
    bool ChaosHost() const { return IsHost() && IsChaos(match_.config().format) && match_.phase() != MatchPhase::Idle; }

    // The match StartMatch would start now: the lobby's settings, or Progression co-op outside Free Mode.
    MatchConfig StartConfig() {
        MatchConfig cfg = IsServer() ? ServerMatchConfig() : steamMode() ? lobby_.config() : MatchConfig{};
        if (steamMode() && !IsServer()) cfg.format = FormatForPlayers(cfg.format, int(roster_.size()));   // the Duel card: Duel with exactly two players, else Last Man Standing (hsm_mode_merge.h)
        if (!adapter_.FreeModeActive()) cfg = ProgressionConfig(cfg);   // co-op against the event's opponents, no clock, everyone in their own career kit
        else cfg.progressionOneLife = false;                             // the lobby row is retained while hidden; it must not affect a normal PvB/Zombies match
        if (TogetherRun() && IsCrypts(cfg)) cfg = TogetherRunConfig(cfg);   // Together: the gather is fought on the shared Crypts as Players vs Bots
        if (ScenarioBlossfechten(cfg)) cfg = BlossfechtenKit(cfg);   // swords only, no armour: the game hands out no sword in Free Mode, so the host deals them
        if (IsRoundFormat(cfg.format) && !HasTeams(cfg.format)) cfg.friendlyFire = true;   // no teams: every hit counts
        return cfg;
    }

    // The identity a player's score follows (FighterInfo::id): their SteamID, the host's own included; 0 when unknown.
    uint64_t ScoreId(uint8_t entity) const {
        const RosterMember* m = steamMode() ? roster_.ByEntity(entity) : nullptr;
        return !m ? 0 : m->key == kHostKey ? steam::MySteamId() : (m->key >> 63) ? 0 : m->key;
    }

    void StartMatch() {
        PickMatchDelay();   // rev 42
        MatchConfig cfg = StartConfig();
        vanillaGrabbing_ = cfg.vanillaGrabbing;
        HSM_LOG("grabs: vanilla fighter rule %s (owner-sync native hand-off %s; item grabs remain stock/local)",
                vanillaGrabbing_ ? "on" : "off", vanillaGrabbing_ && !HostPhysics() ? "enabled" : "not needed");
        bool progression = !adapter_.FreeModeActive();
        std::vector<TeamRequest> req;
        for (const RosterMember& m : roster_.members()) {
            TeamRequest r; r.slot = m.slot;
            if (steamMode()) for (const game::LobbyMember& lm : lobby_.members())
                if (lm.id == (m.key == kHostKey ? steam::MySteamId() : m.key)) { r.pick = int8_t(lm.team); r.hostOverride = int8_t(lm.hostOverride); }
            req.push_back(r);
        }
        const MatchConfig dealt = Sanitize(cfg);
        if (dealt.shuffle != TeamShuffle::Off) {          // Shuffle teams: dealt at random and balanced; the host's moves in the lobby (SHUFFLE NOW) hold
            slotTeam_ = ShuffleTeams(req, dealt.format, dealt.teams, ShuffleSeed());
            LogShuffle("at the start", slotTeam_);
        } else {
            slotTeam_ = ResolveTeams(req, cfg.format, cfg.teams);
        }
        roleSeed_ = NowMs() * 2654435761u; roleRematch_ = 0;
        match_.SetBracketSeed(NowMs() * 2246822519u + 1u);    // Tournament, Pit Bridge Duels: the bracket / queue order
        DealRoles(Sanitize(cfg));                         // Riot, Juggernaut: the roles decide the teams
        DealGiants(Sanitize(cfg), "at the start");        // the Giants row: one per team, after the teams
        infectionSeed_ = NowMs() * 2654435761u; infectionRematch_ = 0;
        DealInfection(Sanitize(cfg));                     // Infection: the patient zeros decide the teams
        tag_.Reset(NowMs() * 2246822519u, Sanitize(cfg).fuseS);   // Tag: the first "it" of each round
        roulette_.Reset(NowMs() * 2654435761u + 7u);              // Roulette: the first holder of each round and the cylinder
        std::vector<FighterInfo> list;
        for (const RosterMember& m : roster_.members()) list.push_back({m.entity, TeamOfSlot(m.slot), true, ScoreId(m.entity)});
        MatchConfig started = cfg; started.maxBotsAlive = uint8_t(cfg_.maxBotsAlive);   // #4502: the host's own limit
        match_.Start(started, list, NowMs(), migrateBoard_);   // after a host migration: the old host's scores
        if (!migrateBoard_.empty())
            HSM_LOG("host: scores restored for %zu players%s", migrateBoard_.players.size(), migrateBoard_.format == cfg.format ? "" : " (not applied: other format)");
        migrateBoard_ = ScoreCarry{};
        kills_ = KillLog{}; wave_ = 0; adoptStock_ = IsBotFormat(cfg.format); wavesEnabled_ = adoptStock_ && !progression && !SharedCryptsHere(); looted_.clear();   // the shared Crypts: the host's director spawns the enemies, not the mod's waves
        respawnQueue_.clear();
        xbowChecked_ = false; xbowHolders_.clear(); xbowJobs_.clear();
        Regear startGear = RegearFor(match_.config(), RespawnCause::Rematch);   // everybody starts together; None for Own and Brawl
        adapter_.SetBare(IsBare(match_.config()) || ScenarioBare(match_.config()));   // every body from the match start on (RespawnAll below) comes up bare
        adapter_.SetBlossfechten(ScenarioBlossfechten(match_.config()));                // ... or with no armour, right hand only (Blossfechten)
        if (ScenarioBlossfechten(match_.config()))
            HSM_LOG("host: Blossfechten: swords only, no armour (gear %d, weapons %s)", int(match_.config().gear), WeaponMaskName(match_.config().weapons).c_str());
        if (BodiesOwn(match_.config())) HSM_LOG("host: Bodies row Own: every player keeps their own character's build");
        adapter_.SetBuild(ForcedWeight(match_.config()), ForcesBuild(cfg_.forceStrength, match_.config()) && !progression, int(match_.config().tier));   // and in the tier's build
        progression_ = progression; oneFight_ = progression;
        progressionPaidThisFight_ = false;   // the next fight's purse starts undecided (#620)
        abyssCame_ = 0; abyssTried_ = false; // the Abyss: no soul brought in yet
        if (!progression || !BarrelTravelHere()) barrelTravel_.reset();
        bossBarrel_.Clear();
        emptyFightScans_ = missingFoeScans_ = 0;
        scale_ = ScaleState{};               // Scale fights: this fight's extra opponents not counted yet
        coopOutcome_ = CoopOutcome{};
        outLatch_.Clear();
        coopStart_.reset();                             // a Progression start: the place the stock spawner gave the host's player
        if (UObject* own = progression && localFighter_ ? adapter_.PlayerWillie(0) : nullptr)
            coopStart_ = CoopStart{adapter_.ActorLocation(own), adapter_.ActorYaw(own)};
        match_.SetResultsMs(progression ? kCoopResultsMs : Match::kResultsMs);   // a loss goes back after 3 s; a win waits for G
        sidesValid_ = false;
        HSM_LOG("host: match started (format %d, limit %u, time %us, friendly fire %s)%s", int(cfg.format), cfg.scoreLimit, cfg.timeLimitS,
                cfg.friendlyFire ? "on" : "off", progression ? " - Progression co-op" : "");
        HSM_LOG("host: match gear %d, tier %u", int(cfg.gear), cfg.tier);
        if (progression) HSM_LOG("host: Progression start: %zu player(s), stock fighters adopted as bots %s, level %s", roster_.size(), adoptStock_ ? "on" : "OFF", currentLevel_.c_str());
        keptKits_.Clear();                               // the Loadouts row: a new tournament rolls new ones
        RegearSlots(match_.config(), AllSlots(), startGear, "match start");
        if (startGear == Regear::None && cfg.gear == Gear::Own) RestoreOwnLoadouts("match start");   // #62: after a generated-gear match
        if (match_.config().gear == Gear::HostKit && ownLoadout_[0].empty()) {   // a role=server host, or no loadout read yet
            HSM_LOG("host: Host's loadout: the host has none to hand out; everyone keeps their own");
            RestoreOwnLoadouts("match start");
        }
        ApplyProgressionEliminations();
        if (progression && match_.config().progressionOneLife && !ProgressionOneLifeHasLivingHuman()) {
            HSM_LOG("progression: one-life: every player is already out; the bots win this round");
            match_.Finish(kBotTeam, NowMs());
        }
        LogPairing("match start");
        BroadcastInfo(NowMs());                          // the clients know the match's gear before their Spawns arrive
        RespawnAll();   // team sides / generated loadouts take effect; F2: and everyone starts alive in the arena's start spots, own gear too
    }

    // A Progression co-op fight's end (session/hsm_career.h). The host decides it: won (the human side won), the purse (its
    // pending Due Reward, #620: paid on a win, a loss keeps the bet lost, spent either way so the Tavern cannot pay it twice)
    // and whether it was a Tourney. Every client hears it (ProgressionResult 69, ahead of the Travel back to the Tavern, so
    // its own fighter is still there) and each machine applies it to its own career (ApplyFightEnd). Once per fight; the
    // host's time step lands before the Travel, which carries the host's Day Time and Day Count to every career.
    // Tester logs up to pre27 showed the purse never paid ("payout skipped (Player Funds is not 8 bytes)"): Player Funds is
    // 4 bytes in this build. GetCareerInt and SetCareerInt go by the reflected size.
    // Returns true when the contest goes on: a round won with more to come (ContestAfterFight), played in the same arena.
    bool ProgressionFightEnd() {
        if (progressionPaidThisFight_) return false;      // the rematch event can tick again before the travel
        progressionPaidThisFight_ = true;
        if (barrelTravel_ && !OwnBarrelTravel()) {
            HSM_LOG("progression: the Cellar errand changed before the claim, skipping its result");
            return false;
        }
        const bool hell = adapter_.CareerGameMode() == kHellGameMode;   // the Abyss: no purse, no round, no Tourney (session/hsm_career.h)
        const bool won = coopOutcome_.TakeWon();           // kept at the match's end: by this rematch event the match has cleared its winner
        const int combatMode = adapter_.CareerCombatMode();
        // The contest's rounds (the stock UI_WinScreen counts them; it is kept off the screen in a session, so the mod does).
        int64_t roundsWon = -1, roundsToWin = -1;
        const bool roundsRead = adapter_.GetCareerInt("Rounds Won", roundsWon) && adapter_.GetCareerInt("Rounds to WIn", roundsToWin);
        const int left = adapter_.CareerArrayNum("Available Combatants");
        const ContestAfter contest = ContestAfterFight(won, roundsRead ? int(roundsWon) : -1, roundsRead ? int(roundsToWin) : -1,
                                                       adapter_.CareerGameMode(), combatMode, left);
        const bool next = cfg_.progressionRounds && contest.step == ContestStep::NextRound;
        if (roundsRead && contest.roundsWonAfter != roundsWon) adapter_.SetCareerInt("Rounds Won", contest.roundsWonAfter);
        int64_t due = 0;
        uint32_t purse = 0;
        if (next || hell) {}                               // the purse stays due until the contest's last round
        else if (!cfg_.progressionPayout) HSM_LOG("progression: payout off (progression_payout=0): no purse for anyone");
        else if (!adapter_.GetCareerInt("Due Reward", due)) HSM_LOG("progression: payout skipped (Due Reward unreadable)");
        else {
            const ProgPayout pay = ProgPayoutFor(won, due);
            purse = uint32_t(std::clamp<int64_t>(pay.fundsDelta, 0, int64_t(kMaxPurse)));
            adapter_.SetCareerInt("Due Reward", pay.dueAfter);
        }
        ProgResultMsg r;
        r.fight = travelSeq_;
        r.flags = uint8_t((won ? kResultWon : 0) | (combatMode == kTourneyCombatMode && !hell ? kResultTourney : 0) |
                          (next ? kResultNextRound | (contest.timeStep ? kResultTimeStep : 0) : 0));
        r.purse = won && !next ? purse : 0;
        if (net_) net_->Broadcast(kChanReliable, Encode(r), true);
        if (next)
            HSM_LOG("progression: fight #%u won: round %d of %lld%s; the next round in this arena (%d opponent(s) left to draw)", r.fight,
                    contest.roundsWonAfter, static_cast<long long>(roundsToWin), r.tourney() ? " (Tourney)" : "", left);
        else
            HSM_LOG("progression: fight #%u %s%s, purse %u for every player (rounds %lld of %lld)", r.fight, won ? "won" : "lost", r.tourney() ? " (Tourney)" : "",
                    r.purse, static_cast<long long>(contest.roundsWonAfter), static_cast<long long>(roundsToWin));
        if (next && contest.tourneyFinal) {               // the Tourney's last round: its champion joins the draw (UI_NextFIght NF:85-98)
            CareerRank rank;
            const int tier = adapter_.ReadCareerRank(rank) ? int(rank.tier) : 0;
            const bool made = adapter_.GenerateTourneyChampion(tier);
            HSM_LOG("progression: the Tourney's final round: champion %s (tier %d, budget %.0f); %d opponent(s) to draw", made ? "generated" : "could NOT be generated",
                    tier, TourneyChampionBudget(tier), adapter_.CareerArrayNum("Available Combatants"));
        }
        if (hell) LeaveHell();
        if (cfg_.progressionFightEnd) { ApplyFightEnd(r); return next; }
        int64_t funds = 0;   // progression_fight_end=0: the host's purse only, as up to pre27
        if (r.purse && adapter_.GetCareerInt("Player Funds", funds) && adapter_.SetCareerInt("Player Funds", std::min<int64_t>(funds + r.purse, kMaxCareerMoney)))
            HSM_LOG("progression: fight won, paid %u (funds now %lld)", r.purse, static_cast<long long>(std::min<int64_t>(funds + r.purse, kMaxCareerMoney)));
        return next;
    }

    // Host: a Progression co-op fight is over (a player held G after the win, or the results ran out): its end on every career,
    // then the next round in the same arena or everyone back to the Tavern. Once per fight.
    void ProgressionAdvance(const char* why) {
        if (progressionPaidThisFight_) return;
        const bool next = ProgressionFightEnd();
        if (!next) progressionEliminations_.Clear();  // a Tavern/new fight starts with fresh lives
        const std::string level = next && lastTravel_ ? lastTravel_->level : std::string(kHubLevel);
        HSM_LOG("host: Progression fight over (%s); %s", why, next ? "the next round, same arena" : "returning everyone to the hub");
        HostTravel(level);
    }

    // The Abyss is over on this machine: what the stock UI_FadeToLife, kept off the screen in a session, writes to the career.
    // Left set, the Tavern takes the player for one who died just now.
    void LeaveHell() {
        UObject* gi = adapter_.GameInstance();
        const bool ok = gi && SetBool(gi, "Player Just Died", false);
        HSM_LOG("progression: out of the Abyss%s", ok ? "" : " (Player Just Died could NOT be cleared)");
    }

    // Client: the host's word on the Progression fight just over. This machine's own career takes it, once.
    void OnProgResult(const ProgResultMsg& m) {
        if (!FighterLevel() || adapter_.FreeModeActive() || m.fight != travelSeq_) {
            HSM_LOG("progression: the host's result of fight #%u is not for this level (#%u %s); ignored", m.fight, travelSeq_, currentLevel_.c_str());
            return;
        }
        if (!progResultOnce_.Take(steamMode() ? lobby_.id() : sessionGen_, m.fight)) return;
        if (adapter_.CareerGameMode() == kHellGameMode) LeaveHell();
        if (!cfg_.progressionFightEnd) {
            HSM_LOG("progression: fight #%u %s; progression_fight_end=0 here, so this career takes nothing from it", m.fight, m.won() ? "won" : "lost");
            return;
        }
        ApplyFightEnd(m);
    }

    // A Progression co-op fight's end on this machine's own career (session/hsm_career.h): what the stock claim, lose and death
    // screens would have done. The money and rank first, then the game's own capture (the body: each limb +10, 25..100; the
    // kit of a clean win), then one time step. The fighter's body as it ended goes to the log: the next fight starts from it.
    void ApplyFightEnd(const ProgResultMsg& r) {
        if (adapter_.CareerGameMode() == kSparringGameMode) {   // stock sparring keeps no body and moves no time (UI_NextFIght NF:72-81)
            HSM_LOG("progression: fight #%u was sparring; the career takes nothing from it", r.fight);
            return;
        }
        VitalsMsg body;
        const bool sawBody = adapter_.ReadVitals(adapter_.PlayerWillie(0), 0, body);
        if (r.nextRound()) {                              // a round won with more to come: the stock between-rounds capture, no pay
            const bool captured = saveGuard_.CaptureFightEnd(adapter_);
            const bool stepped = r.timeStep() && adapter_.SkipTimeStep();
            if (sawBody) {
                const auto& h = body.partHealth;
                HSM_LOG("progression: your fighter ended round #%u with head %.0f, body %.0f/%.0f, arms %.0f/%.0f, legs %.0f/%.0f", r.fight, h[0], h[1], h[2], h[3], h[4], h[5], h[6]);
            }
            HSM_LOG("progression: round #%u won, the contest goes on: nothing paid yet; the game's capture %s; the time %s", r.fight,
                    captured ? "ran (body and kit)" : "could NOT be called", !r.timeStep() ? "stays" : stepped ? "moved one step" : "could NOT move");
            return;
        }
        CareerRank before;
        const bool read = adapter_.ReadCareerRank(before);
        const CareerChange ch = CareerAfterFight(before, r.won(), r.purse, r.tourney());
        const bool wrote = read && (!r.won() || adapter_.WriteCareerRank(ch));
        const bool captured = saveGuard_.CaptureFightEnd(adapter_);
        const bool stepped = adapter_.SkipTimeStep();
        if (sawBody) {
            const auto& h = body.partHealth;   // head, upper body, lower body, arm R, arm L, leg R, leg L
            HSM_LOG("progression: your fighter ended fight #%u with head %.0f, body %.0f/%.0f, arms %.0f/%.0f, legs %.0f/%.0f", r.fight, h[0], h[1], h[2], h[3], h[4], h[5], h[6]);
        } else {
            HSM_LOG("progression: fight #%u: no fighter of yours to read (the body stays as the career had it)", r.fight);
        }
        if (!wrote) HSM_LOG("progression: the career's money and rank could not be %s; nothing paid", read ? "written" : "read");
        else if (r.won())
            HSM_LOG("progression: fight #%u won%s: paid %lld, reputation +%lld (funds %lld, reputation %lld, rank %d%s)", r.fight, ch.tourneyWon ? " (Tourney)" : "",
                    static_cast<long long>(ch.purse), static_cast<long long>(ch.purse / 2), static_cast<long long>(ch.after.funds),
                    static_cast<long long>(ch.after.reputation), ch.after.tier, ch.rankedUp ? ", ranked up" : "");
        else HSM_LOG("progression: fight #%u lost: the bet stays lost (funds %lld)", r.fight, static_cast<long long>(before.funds));
        HSM_LOG("progression: the game's fight-end capture %s; the time %s", captured ? "ran (body and kit)" : "could NOT be called",
                stepped ? "moved one step" : "could NOT move");
    }

    // role=server: the lobby-less loop (session/hsm_autoflow.h). Announcements are SERVER chat lines (ServerSay).
    // Keeps the public lobby up: opens it once Steam is ready, reopens it if it is lost, and publishes the server's
    // match settings so the lobby browser and the members' lobby page show them.
    void ServerLobbyTick() {
        const uint32_t now = NowMs();
        if (lobby_.state() == game::Lobby::State::Idle && DueAt(now, serverLobbyAt_)) {
            serverLobbyAt_ = now + 15000;
            HSM_LOG("server: opening a public Steam lobby");
            lobby_.Host(steam::LobbyType::Public, true);   // one member more: the server is not a player
        }
        if (lobby_.IsHost() && DueAt(now, serverConfigAt_)) {
            serverConfigAt_ = now + 5000;
            lobby_.SetConfig(ServerMatchConfig());
            // The browser shows the server's name (name= in HSMMod.ini) instead of "<account>'s fight".
            const std::string shown = cfg_.playerName.empty() || cfg_.playerName == "Player" ? MyName() + " (server)" : cfg_.playerName;
            if (steam::LobbyData(lobby_.id(), "name") != shown) steam::SetLobbyData(lobby_.id(), "name", shown);
        }
    }

    void ServerFlowTick() {
        if (!flow_) {
            std::vector<std::string> unknown;
            Format f = Format::FreeForAll;
            if (!ParseServerFormat(cfg_.serverFormat, &f)) HSM_LOG("server: unknown server_format=%s; using ffa", cfg_.serverFormat.c_str());
            std::vector<size_t> maps = ParseServerMaps(cfg_.serverMaps, f, &unknown);
            for (const std::string& u : unknown) HSM_LOG("server: server_maps names an unknown map '%s'", u.c_str());
            AutoFlowConfig fc;
            fc.minPlayers = cfg_.serverMinPlayers; fc.countdownMs = uint32_t(cfg_.serverCountdownS) * 1000u;
            flow_ = std::make_unique<AutoFlow>(fc, maps);
            HSM_LOG("server: rotation of %zu map(s) for format %d", maps.size(), int(f));
        }
        FlowInput in; in.nowMs = NowMs(); in.clients = int(roster_.size());
        if (!serverTravelling_) in.phase = match_.phase() == MatchPhase::Idle ? FlowPhase::None : match_.phase() == MatchPhase::Results ? FlowPhase::Results : FlowPhase::Active;
        const FlowAction a = flow_->Tick(in);
        if (a.kind == FlowAction::Announce) {
            ServerSay(a.secondsLeft > 0 ? "Match starts in " + std::to_string(a.secondsLeft) + " s" : "Match starting");
        } else if (a.kind == FlowAction::Travel) {
            if (BuildsAllowStart()) {
                HSM_LOG("server: next map %s", kMaps[a.map].display);
                serverTravelling_ = true;
                StartOnMap(kMaps[a.map].path);
            } else HSM_LOG("server: a peer mod build differs; not starting %s", kMaps[a.map].display);
        } else if (a.kind == FlowAction::ToMenu) {
            HSM_LOG("server: empty; back to the menu");
            serverTravelling_ = false;
            HostTravel(kMenuLevel);
        }
    }

    void HostMatchTick() {
        hostWillie_ = localFighter_ && MatchLevel() ? adapter_.PlayerWillie(0) : nullptr;
        if (!MatchLevel()) return;
        if (GatherOn() && !TogetherRun()) return;        // Crypts: a new gather is on its way; no match on this map until the battle (Together: the run is this map's match)
        if (serverTravelling_) return;                   // role=server: the next map is on its way; no new match on this one
        uint32_t now = NowMs();
        if (match_.phase() == MatchPhase::Idle) {
            bool wanted = HostMatchWanted(roster_.size(), steamMode() && (IsBotFormat(lobby_.config().format) || TogetherRun()), steamMode() && !adapter_.FreeModeActive());
            if (IsServer()) wanted = roster_.size() >= (IsBotFormat(ServerFormat()) ? size_t(1) : size_t(cfg_.serverMinPlayers));
            // Start once every member's fighter is in (the director's ready/loadout timeouts bound the wait).
            bool allIn = true;
            std::string notLive;
            for (const RosterMember& m : roster_.members()) {
                if (ProgressionOneLifeEliminated(m.entity)) continue;  // an earlier-round spectator need not be in the arena
                if (!director_.Live(m.entity) && BodyAllowed(bench_, m.entity, travelSeq_)) { allIn = false; notLive += " e" + std::to_string(m.entity); }
            }
            const bool hostReady = hostWillie_ || !localFighter_ || ProgressionOneLifeEliminated(HostEntity());
            if (!adapter_.FreeModeActive() && DueAt(now, nextIdleLog_)) {   // #37: a Progression match that never starts (nothing else says why)
                nextIdleLog_ = now + 5000;
                HSM_LOG("host: Progression match idle: roster %zu, wanted %d, host fighter %s, fighters not live:%s, builds %s", roster_.size(),
                        int(wanted), hostWillie_ ? "yes" : localFighter_ ? "MISSING" : "none", notLive.empty() ? " none" : notLive.c_str(),
                        BuildsAllowStart() ? "ok" : "BLOCK");
            }
            if (keptMatch_ && hostReady && allIn) { RestoreKeptMatch(now); return; }
            if (!(wanted && hostReady && allIn)) { if (wanted) MakeStartGearAhead(now); return; }
            if (!BuildsAllowStart()) return;
            StartMatch();
        }
        bool barrelWon = false;
        const bool scannedStock = DueAt(now, nextScan_);
        if (scannedStock) {
            nextScan_ = now + kScanIntervalMs;
            std::vector<UObject*> actors;
            auto fighters = adapter_.AllWillies(barrelTravel_ ? &actors : nullptr);
            if (progression_ && barrelTravel_ && match_.phase() == MatchPhase::Live) {
                bool found = false;
                barrelWon = BarrelDown(actors, found);
                if (!found && EmptyFightScan(emptyFightScans_, false) == EmptyFightStep::Explain)
                    ServerSay("Could not find the errand barrel. To concede and return to the Tavern, everyone still standing must hold G.");
            }
            ScanStockWillies(fighters);
            if (progression_ && !barrelTravel_ && match_.phase() == MatchPhase::Live) EmptyFightTick(now);
        }
        DetectDeaths(now);
        GiveUpFallbackTick(now);
        match_.SetPlayers(int(roster_.members().size()));   // the host's own fighter is in it as slot 0
        // A stall through the results can deliver ended and rematch together. Tick clears the winner on rematch.
        const int winnerBeforeTick = match_.winner();
        Match::Events ev = match_.Tick(now);
        if (graveRun_ && TogetherRun()) ev.respawn.clear();   // Grave Robbers: a fallen player's run is over; nobody is revived
        if (bench_.Any()) for (uint8_t e : BenchedToLeave(bench_, travelSeq_, match_)) match_.Leave(e, now);   // benched guests count as gone
        if (ev.live || ev.ended || ev.rematch || ev.waveStarted || ev.waveCleared || ev.roundReset) infoDirty_ = true;
        if (ev.waveStarted) HSM_LOG("host: wave %d starts (%d bots)", match_.wave() + 1, match_.botsLeft());
        if (ev.waveCleared) HSM_LOG("host: wave cleared");
        if (ev.roundReset) { HSM_LOG("host: duel round reset"); LogPairing("round reset"); }
        if (ev.live || ev.roundReset || ev.rematch) draw_.Reset(now);
        CheckDraw(now);
        if (dropWatch_.Observe(match_.config().format, uint8_t(match_.phase()), uint16_t(match_.round()))) {
            ClearDroppedWeapons();
            // Pit Bridge Duels: a broken bridge cannot be put back in place, so each new round reloads the map (pre24 tester
            // feedback); the match is kept.
            if (ReloadForRound(match_.config().format == Format::PitBridgeDuel, cfg_.mapReset) && ReloadAllowed() == ReloadVerdict::Reload)
                HostReloadKeepMatch(ev.rematch ? "rematch" : "round end");
            else
                HostMapReset(ev.rematch || !IsRoundFormat(match_.config().format));
        }
        GroundClearTick(now);
        if (ev.rematch) HSM_LOG("host: rematch: the results are over, format %u starts again (%zu fighter(s))", unsigned(match_.config().format), roster_.members().size());   // #3549: the decision to rematch
        if (ev.ended) {
            const int winner = ev.rematch ? winnerBeforeTick : match_.winner();
            HSM_LOG("host: match over, winner key %d", winner);
            coopOutcome_.Ended(winner);         // a Progression fight's end reads it at the rematch (session/hsm_career.h)
        }
        if (ev.ended && TogetherRun() && gather_.CollectNow(now)) {   // Together: every player is down; the run is over before its time
            HSM_LOG("crypts: every player is down in the shared Crypts; collecting the last kits (%d of %d in)", gather_.Kits(), gather_.Players());
            SendGatherClock(now);
            OwnFinalKit();
        }
        MakeGearAhead(now);
        if (ev.rematch && IsServer()) {                  // role=server: the results are over, the flow picks the next map
            serverTravelling_ = true;
            if (flow_) flow_->ResultsOver();
            return;
        }
        if (ev.rematch && progression_) {                // the results ran out (a loss, or nobody held G after the win)
            ProgressionAdvance("the results are over");  // the suppressed end screens' work, on every player's career (#620)
            return;
        }
        if (ev.rematch && TogetherRun()) {               // Together: no new run; the battle follows once the last kits are in
            HSM_LOG("crypts: the shared run's results are over; waiting for the last kits");
            return;
        }
        if (ev.rematch && IsCrypts(match_.config()) && CryptsStart()) {   // Crypts: the rematch is a new gather, everyone a new character
            // Its battle goes to the Fight map the host's page shows now (one picked during this battle counts).
            const MatchConfig lc = lobby_.config();
            const std::string last = !battleMap_.empty() ? battleMap_ : lastTravel_ ? lastTravel_->level : currentLevel_;
            const std::string map = RematchBattleMap(lc.format, lobby_.FightPick(), last);
            if (map != last) HSM_LOG("crypts: rematch: the battle goes to %s, the Fight map picked now (was %s)", map.c_str(), last.c_str());
            StartGather(map);
            return;
        }
        if ((ev.rematch && HasRoles(match_.config().format)) || (ev.roundReset && (IsChaos(match_.config().format) || IsHideSeek(match_.config().format)))) {   // the Knight / Juggernauts move on; Chaos deals every round anew
            ++roleRematch_; DealRoles(match_.config()); infoDirty_ = true;
        }
        if (ev.rematch && IsInfection(match_.config().format)) { ++infectionRematch_; DealInfection(match_.config()); }       // the patient zeros move on
        if (ev.rematch ? ShuffleDue(match_.config().shuffle, RespawnCause::Rematch) : ev.roundReset && ShuffleDue(match_.config().shuffle, RespawnCause::RoundReset))
            ShuffleRoster(ev.rematch ? "at the rematch" : "for the new round");   // Shuffle teams: before the bodies come back
        if (HasGiants(match_.config()) && (ev.rematch || (ev.roundReset && ShuffleDue(match_.config().shuffle, RespawnCause::RoundReset)))) {
            if (ev.rematch) ++roleRematch_;               // the Giants move on to a teammate; a round's shuffle keeps one on each team
            DealGiants(match_.config(), ev.rematch ? "at the rematch" : "for the new round");
        }
        TagTick(ev, now);
        RouletteTick(ev, now);
        HideSeekTick(ev, now);
        HeadStartTick(ev, now);
        Regear regear = ev.regear;
        if (regear == Regear::None && !ev.rematch && !ev.respawn.empty() && TogetherRun()) regear = Regear::Each;   // Together: a revived player comes back in the kit gathered so far
        if (regear != Regear::None) {                    // the blobs go out on the reliable channel before the Spawns
            std::vector<uint8_t> slots;
            if (ev.rematch) slots = AllSlots();
            else for (uint8_t e : ev.respawn) if (e >= 1 && e <= kMaxFighters && roster_.BySlot(uint8_t(e - 1))) slots.push_back(uint8_t(e - 1));
            if (ev.rematch) keptKits_.Clear();
            RegearSlots(match_.config(), slots, regear, ev.rematch ? "rematch" : "respawn");
            infoDirty_ = true;
        }
        if (ev.roundReset && !ev.rematch) DrawCrossbows("round");
        for (uint8_t e : ev.bench) BenchEntity(e, "next pairing");   // Tournament, Pit Bridge Duels: out of the fight, their body goes
        if (match_.phase() == MatchPhase::Results) {
            ownRespawn_.Reset();
            std::erase(respawnQueue_, HostEntity());
        }
        if (ev.roundReset) ownRespawn_.Reset();
        for (uint8_t e : ev.respawn)
            if (!RespawnQueued(e) && (e != HostEntity() || ownRespawn_.CanQueue(true, now))) respawnQueue_.push_back(e);
        if (HostEntity() && ownRespawn_.CanQueue(false, now) && !RespawnQueued(HostEntity()))
            respawnQueue_.push_back(HostEntity());
        if (ev.rematch) { LogPairing("rematch"); RespawnAll(); }
        if (!respawnQueue_.empty()) {
            if (!spawnPace_.Ready(now)) { if (!paceHeldAt_) paceHeldAt_ = now; }   // crash family J (spawn_gap_ms)
            else {
                const uint8_t e = respawnQueue_.front(); respawnQueue_.pop_front();
                if (paceHeldAt_) {
                    HSM_LOG("host: respawn of entity %u held %u ms for the spawn gap (spawn_gap_ms=%u)", e, now - paceHeldAt_, spawnPace_.gap());
                    paceHeldAt_ = 0;
                }
                RespawnEntity(e);
            }
        }
        const bool abyss = CareerAbyss();
        if (progression_ && !barrelTravel_ && !abyss && match_.phase() == MatchPhase::Live) ScaleFightsTick(now);
        if (progression_) match_.SpawnFailed(ev.spawnBots);   // stock fighters and souls never count toward a Survival wave
        if (abyss && match_.phase() == MatchPhase::Live) AbyssSoulsTick(now);
        if (barrelWon && match_.phase() == MatchPhase::Live && OwnBarrelTravel()) {
            match_.SetResultsMs(CoopResultsMs(true, cfg_.progressionClaimG));
            match_.Finish(kHumanTeam, now);
            infoDirty_ = true;
            HSM_LOG("host: Cellar boss barrel broken, the errand is won");
        }
        if (progression_ && !barrelTravel_ && (abyss || !bots_.empty()) && match_.phase() == MatchPhase::Live) {
            // Every opponent out, as the stock Enemy Count takes it: dead, given up or downed (Willie_BP Event Lose Match, build 26568321
            // :16134-16224: "Give Up" is set for every bot but a zombie, Skeletron or a sleeper, so a zombie yields only on the
            // AI controller's "My Give Up"; the Abyss's souls are zombies and are out by their death, Downed from Dying on),
            // and out for good (OutLatch). A hired mercenary need not fall. The fight then waits for G (CoopResultsMs).
            std::vector<CoopFighter> sides;
            bool missing = false, standing = false;
            int dead = 0, yielded = 0;
            for (auto& [e, ref] : bots_) {
                const bool alive = match_.Alive(e);
                bool gaveUp = false, downed = false;
                const bool present = alive && adapter_.StillValid(ref.obj, ref.index);
                if (present) { GetBool(ref.obj, "Give Up", gaveUp); GetBool(ref.obj, "Downed", downed); }
                const bool out = !alive || outLatch_.Note(e, gaveUp || downed);
                const StockSide side = BotSide(e);
                if (side != StockSide::Ally) {
                    dead += !alive; yielded += alive && out;
                    if (!out) { missing |= !present; standing |= present; }
                }
                sides.push_back({side, out});
            }
            const bool awaitingFoes = scale_.extra > 0 && !scale_.done;
            if (scannedStock && !abyss && adoptStock_ && !wavesEnabled_ && match_.config().format == Format::PlayersVsBots &&
                MissingFoeNotice(missingFoeScans_, missing, standing || awaitingFoes)) {
                HSM_LOG("host: career opponent missing without a confirmed defeat after %d scans", missingFoeScans_);
                ServerSay("An opponent disappeared before defeat was confirmed. To concede and return to the Tavern, everyone still standing must hold G.");
            }
            if (abyss ? AbyssWon(abyss_.SoulsLeft(), abyssCame_, bots_.empty() || CoopFoesDown(sides)) :
                        CoopFoesDown(sides, awaitingFoes) && !ScaleWinPending(now)) {
                match_.SetResultsMs(CoopResultsMs(true, cfg_.progressionClaimG));
                HSM_LOG("host: every opponent is out (%d dead, %d gave up or down): the fight is won%s", dead, yielded,
                        cfg_.progressionClaimG ? "; a player holds G to go on" : "");
                match_.Finish(kHumanTeam, now);
                infoDirty_ = true;
            }
        }
        if (wavesEnabled_ && ev.spawnBots) SpawnWaveBots(ev.spawnBots, ev.botRank);
        if ((wavesEnabled_ || abyss || CryptEnemiesHere()) && DueAt(now, nextCorpseSweep_)) {   // the Abyss: a soul's body goes by itself about 9 s after its death
            nextCorpseSweep_ = now + kScanIntervalMs;
            for (uint8_t e : match_.StaleBotCorpses(now, Match::kCorpseMs)) RemoveBot(e);
            // Sync audit 37: a bot whose body something else destroyed stayed alive in the match, holding its entity and
            // its wave; it goes.
            std::vector<uint8_t> vanished;
            for (auto& [e, ref] : bots_) if (!adapter_.StillValid(ref.obj, ref.index)) vanished.push_back(e);
            for (uint8_t e : vanished) { HSM_LOG("host: bot %u's body is gone (not destroyed by the mod); removed", e); RemoveBot(e); }
            if (CryptEnemiesHere() && !vanished.empty()) HSM_LOG("crypt coop: %zu enemy body/bodies the game destroyed were removed from the match", vanished.size());
        }
        if (wavesEnabled_ || abyss) BotWatchdogTick(now);
        if (wavesEnabled_ && match_.config().format == Format::PlayersVsBots)   // zombies disintegrate (the stock death)
            for (uint8_t e : match_.StaleBotCorpses(now, Match::kLootDelayMs)) {
                auto it = bots_.find(e);
                if (it == bots_.end() || !adapter_.StillValid(it->second.obj, it->second.index)) continue;
                UObject* body = it->second.obj;
                if (looted_.try_emplace(e, 0).second) { lootGate_.Forget(e); HSM_LOG("host: bot %u dropped %d weapon(s)", e, adapter_.DropHeldWeapons(body)); }
                size_t& tries = looted_[e];      // its armour: one piece per quiet time of its paint queue (combat/hsm_paintgate.h, #855)
                if (tries >= kLootArmorPieces) continue;
                const double at = game::SteadyNowMs();
                lootGate_.Observe(e, adapter_.PaintTasksQueued(body), at);
                if (!lootGate_.Quiet(e, at)) continue;
                ++tries;
                lootGate_.NoteChanged(e, at);
                const bool shed = adapter_.ShedArmour(body, uint32_t(e) * 2654435761u ^ now);
                HSM_LOG("host: bot %u's armour, piece %zu: %s", e, tries, shed ? "off" : "nothing to take off");
            }
        if (infoDirty_ || now >= nextInfo_) BroadcastInfo(now);
    }

    void DetectDeaths(uint32_t now) {
        std::vector<uint8_t> entities;
        for (const RosterMember& m : roster_.members()) entities.push_back(m.entity);
        for (auto& [e, ref] : bots_) entities.push_back(e);
        for (uint8_t e : entities) {
            if (!match_.Alive(e) || RespawnQueued(e)) continue;   // its old body is still dead until its respawn
            // Owner sync, a fighter simulated elsewhere (a client's, or mine held by a client): its DeathReport, else its vitals.
            if ((e >= 2 && e <= kMaxFighters && !HostDrives(e)) || (e == HostEntity() && MyFighterHanded())) {
                auto it = lives_.find(e);
                if (it != lives_.end() && it->second.deadSince && now - it->second.deadSince >= kVitalsDeathMs) {
                    HSM_LOG("host: entity %u reported dead by its vitals only", e);
                    if (UObject* victim = EntityActor(e)) adapter_.SilenceDeathAudio(victim, true);
                    HandleDeath(e, kills_.KillerOf(e, now), now);
                }
                continue;
            }
            UObject* w = EntityActor(e);
            if (!w || !adapter_.IsDead(w)) continue;
            adapter_.SilenceDeathAudio(w, true);
            HandleDeath(e, kills_.KillerOf(e, now), now);
        }
    }

    void HandleDeath(uint8_t e, uint8_t killer, uint32_t now) {
        {
            bool gaveUp = false;
            if (auto g = gaveUp_.find(e); g != gaveUp_.end()) { gaveUp = GaveUpDeath(g->second, now); gaveUp_.erase(g); }
            if (gaveUp && (killer == e || IsBotFormat(match_.config().format))) killer = 0;   // a give-up never scores -1: the attacker's kill, or nobody's (a bot's never)
            const int8_t teamBefore = match_.TeamOf(e);
            match_.OnDeath(e, killer, now);
            if (progression_ && match_.config().progressionOneLife) RecordProgressionElimination(e, gaveUp ? "give up" : "death");
            if (IsInfection(match_.config().format) && teamBefore != kInfectedTeam && match_.TeamOf(e) == kInfectedTeam) {   // killed by an infected fighter
                slotTeam_[uint8_t(e - 1)] = kInfectedTeam;    // it respawns infected (RespawnEntity reads the match's team)
                HSM_LOG("host: infection: entity %u infected by entity %u", unsigned(e), unsigned(killer));
                const ModeEventMsg ev{ModeEventKind::Infected, killer, e};
                net_->Broadcast(kChanReliable, Encode(ev), true);
                ApplyModeEvent(ev);                           // the feed line replaces the kill line
                infoDirty_ = true;
                return;
            }
            Kill k; k.killer = killer; k.victim = e;
            if (gaveUp) k.flags = 8;
            else if (killer == 0) k.flags = 4;
            else if (killer == e) k.flags = 2;
            else if (match_.TeamOf(killer) != kNoTeam && match_.TeamOf(killer) == match_.TeamOf(e)) k.flags = 1;
            HSM_LOG("host: entity %u died (killer %u, flags %u, round %d)", e, killer, unsigned(k.flags), match_.round());
            net_->Broadcast(kChanReliable, Encode(k), true);
            PushFeed(k);
            infoDirty_ = true;
        }
    }

    // ------------------------------------------------------------------ Wave 3 modes (match/hsm_modes.h)
    // Tag, per host tick: a round starting picks "it"; a round in play watches the fuse (it burns "it": out for the round) and
    // "it" leaving the living; a round over, or none, puts "it" away.
    void TagTick(const Match::Events& ev, uint32_t now) {
        if (!IsTag(match_.config().format)) return;
        std::vector<uint8_t> living;
        for (const RosterMember& m : roster_.members()) if (match_.Has(m.entity) && match_.Alive(m.entity) && !match_.Gone(m.entity)) living.push_back(m.entity);
        if (ev.live || ev.roundReset) {
            tag_.BeginRound(living, now);
            HSM_LOG("tag: round %d: %zu fighter(s), it is entity %u, fuse %u s", match_.round(), living.size(), unsigned(tag_.it()), unsigned(match_.config().fuseS));
            infoDirty_ = true;
        }
        if (!match_.RoundInPlay()) { if (tag_.active()) { tag_.EndRound(); infoDirty_ = true; } return; }
        const TagGame::Step st = tag_.Update(living, now);
        if (st.burned) TagBurn(st.burned, now);
        if (st.picked) { HSM_LOG("tag: entity %u is it (fuse %u s)", unsigned(st.picked), unsigned(match_.config().fuseS)); infoDirty_ = true; }
    }
    // The fuse of `e` ran out: it is out for the round (a death with no killer), every machine shows the line and the owner's body dies.
    void TagBurn(uint8_t e, uint32_t now) {
        HSM_LOG("tag: entity %u burned out (round %d)", unsigned(e), match_.round());
        match_.OnDeath(e, 0, now);
        const ModeEventMsg ev{ModeEventKind::TagBurn, e, 0};
        net_->Broadcast(kChanReliable, Encode(ev), true);
        ApplyModeEvent(ev);
        infoDirty_ = true;
    }
    // A landed hit of `attacker` on `victim` (host): "it" passing the fuse on.
    void TagNoteHit(uint8_t attacker, uint8_t victim) {
        if (!IsHost() || !IsTag(match_.config().format) || !match_.RoundInPlay() || !tag_.OnHit(attacker, victim, NowMs())) return;
        HSM_LOG("tag: entity %u tagged entity %u (fuse %u ms left)", unsigned(attacker), unsigned(victim), unsigned(tag_.FuseLeftMs(NowMs())));
        const ModeEventMsg ev{ModeEventKind::TagPass, attacker, victim};
        net_->Broadcast(kChanReliable, Encode(ev), true);
        ApplyModeEvent(ev);
        infoDirty_ = true;
    }
    // Hide and Seek, per host tick (match/hsm_modes.h HideSeekGame): a round starting takes its seekers from the roles just dealt
    // and starts the Hide time; a round in play lets the seekers go when it is over and ends the round for the side that won.
    void HideSeekTick(const Match::Events& ev, uint32_t now) {
        if (!IsHideSeek(match_.config().format)) return;
        if (ev.live || ev.roundReset) {
            std::vector<uint8_t> seekers;
            for (const auto& [e, role] : roleOf_) if (role == kRoleSeeker) seekers.push_back(e);
            hideSeek_.BeginRound(seekers, now, match_.config().fuseS, match_.config().timeLimitS);
            HSM_LOG("hideseek: round %d: %zu seeker(s) (the first: entity %u), hide %u s, seek %u s", match_.round(), seekers.size(), unsigned(hideSeek_.FirstSeeker()),
                    unsigned(match_.config().fuseS), unsigned(match_.config().timeLimitS));
            infoDirty_ = true;
        }
        if (!match_.RoundInPlay()) { if (hideSeek_.active()) { hideSeek_.EndRound(); infoDirty_ = true; } return; }
        std::vector<uint8_t> living;
        for (const RosterMember& m : roster_.members()) if (match_.Has(m.entity) && match_.Alive(m.entity) && !match_.Gone(m.entity)) living.push_back(m.entity);
        const HideSeekGame::Step st = hideSeek_.Update(living, now);
        if (st.released) { HSM_LOG("hideseek: the seekers are let go"); infoDirty_ = true; }
        if (st.outcome == HideSeekGame::Outcome::None) return;
        HSM_LOG("hideseek: round %d goes to the %s (%zu standing)", match_.round(), st.outcome == HideSeekGame::Outcome::Seekers ? "seekers" : "hiders", st.winners.size());
        match_.AwardRound(st.winners, now);
        infoDirty_ = true;
    }
    // One Crossbow's Head start (#776), per host tick: a round starting starts the holder's wait; it ends with its time or the
    // round. MatchInfo carries the holder (tagIt) and the time left (fuseLeftMs); each machine holds its own fighter.
    void HeadStartTick(const Match::Events& ev, uint32_t now) {
        const MatchConfig& c = match_.config();
        if (!IsOneCrossbow(c.format) || !c.headStartS) { headStartEnd_ = 0; return; }
        if (ev.live || ev.roundReset) {
            headStartEnd_ = (now + uint32_t(c.headStartS) * 1000u) | 1u;   // never 0 (0 is "none")
            HSM_LOG("onecrossbow: round %d: the crossbow's holder waits %u s", match_.round(), unsigned(c.headStartS));
            infoDirty_ = true;
        }
        if (headStartEnd_ && (!match_.RoundInPlay() || HeadStartLeftMs(now) == 0)) {
            headStartEnd_ = 0;
            HSM_LOG("onecrossbow: the head start is over");
            infoDirty_ = true;
        }
    }
    uint32_t HeadStartLeftMs(uint32_t now) const { return headStartEnd_ && int32_t(headStartEnd_ - now) > 0 ? headStartEnd_ - now : 0; }
    // Roulette, per host tick (match/hsm_modes.h RouletteGame): a round starting picks the first holder and spins the cylinder; a
    // round in play hands the crossbow on when its holder is gone or a live round was shot (or never was). MatchInfo.tagIt
    // carries the holder; every machine gives and takes the crossbow of the bodies it simulates from that (RouletteBodyTick).
    void RouletteTick(const Match::Events& ev, uint32_t now) {
        if (!IsRoulette(match_.config().format)) return;
        std::vector<uint8_t> living;
        for (const RosterMember& m : roster_.members()) if (match_.Has(m.entity) && match_.Alive(m.entity) && !match_.Gone(m.entity)) living.push_back(m.entity);
        if (ev.live || ev.roundReset) {
            roulette_.BeginRound(living, now);
            HSM_LOG("roulette: round %d: %zu fighter(s), entity %u holds the crossbow", match_.round(), living.size(), unsigned(roulette_.holder()));
            infoDirty_ = true;
        }
        if (!match_.RoundInPlay()) { if (roulette_.active()) { roulette_.EndRound(); infoDirty_ = true; } return; }
        const RouletteGame::Step st = roulette_.Update(living, now);
        if (st.wasted) HSM_LOG("roulette: the live round was never shot");
        if (st.moved) { HSM_LOG("roulette: entity %u holds the crossbow", unsigned(roulette_.holder())); infoDirty_ = true; }
    }
    // A pull, or a fired shot, asked by the machine of fighter `m.a` (the host's own included).
    void RouletteAsk(const ModeEventMsg& m, uint32_t now) {
        if (!IsHost() || !IsRoulette(match_.config().format) || !match_.RoundInPlay()) return;
        if (m.kind == ModeEventKind::RouletteFired) {
            if (roulette_.OnFired(m.a, now)) HSM_LOG("roulette: entity %u shot the live round", unsigned(m.a));
            return;
        }
        const RouletteGame::Pull p = roulette_.OnPull(m.a, m.b, now);
        if (p == RouletteGame::Pull::Refused) return;
        const bool live = p == RouletteGame::Pull::LiveSelf || p == RouletteGame::Pull::LiveOther;
        HSM_LOG("roulette: entity %u pulled on entity %u: %s (next: 1 in %d)", unsigned(m.a), unsigned(m.b), live ? "the live chamber" : "a blank",
                int(kRouletteChambers) - int(roulette_.pulls()));
        if (p == RouletteGame::Pull::BlankSelf) match_.AwardPoint(m.a, now);
        if (p == RouletteGame::Pull::LiveSelf) match_.OnDeath(m.a, 0, now);   // out for the round, a death with no killer (as Tag's burned fuse)
        const ModeEventMsg ev{live ? ModeEventKind::RouletteBang : ModeEventKind::RouletteClick, m.a, m.b};
        net_->Broadcast(kChanReliable, Encode(ev), true);
        ApplyModeEvent(ev);
        infoDirty_ = true;
    }
    // A mode event on this machine (the host's own too): the feed line, and a burned fuse kills the body this machine simulates.
    void ApplyModeEvent(const ModeEventMsg& m) {
        if (ModeEventIsAsk(m.kind)) return;             // a client's ask is the host's to answer, never the host's word
        feed_.push_back({NowMs(), MakeModeFeedRow(ShownInfo(), m, MyEntity())});
        while (feed_.size() > kFeedRows) feed_.pop_front();
        if (m.kind == ModeEventKind::RouletteClick) { rouletteView_.OnClick(); return; }
        if (m.kind == ModeEventKind::RouletteBang) {    // on themself: the body ends; on someone else: the crossbow is armed for real
            rouletteView_.OnBang(m.a == m.b);
            UObject* w = OwnedActorOf(m.a);
            if (!w) return;
            if (m.a == m.b) { adapter_.TakeCrossbow(w); adapter_.TriggerDeath(w); return; }
            const bool armed = adapter_.ArmCrossbow(w);
            rouletteShot_ = m.a; rouletteShotSeen_ = false; rouletteShotAt_ = NowMs();
            HSM_LOG("roulette: a live round for entity %u: %s", unsigned(m.a), armed ? "string drawn, bolt on its way" : "NOT armed (no crossbow in its hand?)");
            return;
        }
        if (m.kind != ModeEventKind::TagBurn) return;
        if (UObject* w = OwnedActorOf(m.a)) adapter_.TriggerDeath(w);   // the machine that simulates the body ends it (its owner, or the host for a driven one)
    }

    // Hide and Seek on every machine (unverified in game): while the hiders hide, the seeker this machine plays is held (the input
    // hook reads seekerHeld_) and its screen is dark. MatchInfo.fuseLeftMs carries the Hide time left; it runs on between infos.
    void HideSeekBodyTick() {
        const uint32_t now = NowMs();
        const uint8_t me = MyEntity();
        uint8_t role = kRoleFighter; bool alive = false;
        for (const FighterEntry& f : info_.fighters) if (f.entity == me) { role = f.role; alive = f.alive; }
        const uint32_t ran = now - infoAt_;
        const uint32_t left = info_.fuseLeftMs > ran ? info_.fuseLeftMs - ran : 0;
        const bool seeking = SeekerHeld(Format(info_.format), MatchPhase(info_.phase), role, alive, left);
        const bool shooting = ShooterHeld(Format(info_.format), MatchPhase(info_.phase), me != 0 && info_.tagIt == me, alive, left);   // One Crossbow's Head start (#776)
        const bool held = seeking || shooting;
        if (held != seekerHeld_.load()) {
            if (shooting || (!held && IsOneCrossbow(Format(info_.format)))) HSM_LOG("onecrossbow: my fighter %s", held ? "has the crossbow and waits out the head start: its input is held" : "is let go");
            else HSM_LOG("hideseek: my fighter %s", held ? "waits while the others hide: its input is held and the screen goes dark" : "is let go");
        }
        seekerHeld_.store(held);
        if (seeking == seekerBlind_ || !DueAt(now, seekerBlindAt_)) return;   // only a seeker's screen goes dark
        seekerBlindAt_ = now + 500;
        if (adapter_.SetBlind(seeking)) seekerBlind_ = seeking;
        else HSM_LOG("hideseek: the screen could not be made %s (no camera manager yet); trying again", seeking ? "dark" : "clear");
    }
    // Roulette on every machine, for the bodies it simulates (unverified in game): the holder (MatchInfo.tagIt) has the crossbow in
    // hand, unarmed and with an empty quiver, and nobody else has one; a live round this machine armed is watched until it has
    // left the crossbow, and the host is told.
    void RouletteBodyTick() {
        if (!IsRoulette(Format(info_.format))) { rouletteBody_.clear(); rouletteShot_ = 0; return; }
        rouletteView_.OnInfo(info_.round, info_.tagIt);
        const uint32_t now = NowMs();
        if (!DueAt(now, rouletteBodyAt_)) return;
        rouletteBodyAt_ = now + 250;
        const bool play = CombatPhase(MatchPhase(info_.phase));
        for (const FighterEntry& f : info_.fighters) {
            UObject* w = OwnedActorOf(f.entity);
            if (!w || !f.alive || adapter_.IsDead(w)) {      // down: a crossbow still in its hand goes with it, once
                if (rouletteBody_.erase(f.entity) && w) adapter_.TakeCrossbow(w);
                continue;
            }
            RouletteBody& b = rouletteBody_[f.entity];
            if (b.w != w) b = {w, now, 0};
            const bool holds = adapter_.CrossbowArmed(w) >= 0, holder = play && info_.tagIt == f.entity;
            if (holder && !holds && now - b.since >= 1500 && DueAt(now, b.tryAt)) {   // a new body settles first, as QueueCrossbow waits
                b.tryAt = now + 2000;
                HSM_LOG("roulette: the crossbow goes to entity %u: %s", unsigned(f.entity), adapter_.GiveCrossbow(w, false) ? "in hand" : "NOT in hand");
            } else if (!holder && holds) {
                HSM_LOG("roulette: the crossbow leaves entity %u (%d taken)", unsigned(f.entity), adapter_.TakeCrossbow(w));
            }
        }
        if (!rouletteShot_) return;
        UObject* w = OwnedActorOf(rouletteShot_);
        const int armed = w && !adapter_.IsDead(w) ? adapter_.CrossbowArmed(w) : -1;
        if (armed < 0 || info_.tagIt != rouletteShot_) { rouletteShot_ = 0; return; }   // the body or the crossbow is gone, or it has moved on
        if (armed == 1) { rouletteShotSeen_ = true; return; }
        if (!rouletteShotSeen_ && now - rouletteShotAt_ < 5000) return;                 // the string is drawn a moment after the call
        const ModeEventMsg ask{ModeEventKind::RouletteFired, rouletteShot_, 0};
        HSM_LOG("roulette: entity %u's live round left the crossbow%s", unsigned(rouletteShot_), rouletteShotSeen_ ? "" : " (it was never seen armed)");
        rouletteShot_ = 0;
        if (IsHost()) RouletteAsk(ask, now);
        else if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(ask), true);
    }
    // Roulette: who my fighter faces (match/hsm_modes.h FacedFighter), from the camera through my body to the others' bodies.
    uint8_t RouletteFaced(uint8_t me) {
        UObject* own = adapter_.PlayerWillie(0);
        FVector eye, body;
        if (!own || !adapter_.CameraLocation(eye) || !adapter_.BoneLocation(own, "spine_05", body)) return 0;
        std::vector<AimMark> marks;
        for (const FighterEntry& f : info_.fighters) {
            if (f.entity == me || !f.alive) continue;
            UObject* actor = IsHost() ? EntityActor(f.entity) : ClientActor(f.entity);
            FVector at;
            if (actor && adapter_.BoneLocation(actor, "spine_05", at)) marks.push_back({f.entity, at.x, at.y});
        }
        return FacedFighter(eye.x, eye.y, body.x, body.y, marks);
    }
    // Roulette: the holder's two keys. X pulls the trigger on yourself, C on the fighter you face. The host answers.
    void RouletteKeysTick() {
        const uint8_t me = MyEntity();
        if (!me || !IsRoulette(Format(info_.format)) || info_.tagIt != me || !CombatPhase(MatchPhase(info_.phase))) { rouletteSelfKey_ = rouletteAimKey_ = false; return; }
        bool ours = false;                               // not while typing, in a menu, or with another window in front
        if (!ui::Typing() && !adapter_.PauseMenuOpen() && !game::fetchlink::KeysHeld()) {
            DWORD pid = 0;
            if (HWND win = GetForegroundWindow()) GetWindowThreadProcessId(win, &pid);
            ours = pid == GetCurrentProcessId();
        }
        const bool x = ours && (GetAsyncKeyState('X') & 0x8000) != 0, c = ours && (GetAsyncKeyState('C') & 0x8000) != 0;
        const bool self = x && !rouletteSelfKey_, aim = c && !rouletteAimKey_;
        rouletteSelfKey_ = x; rouletteAimKey_ = c;
        if (!self && !aim) return;
        const uint8_t target = self ? me : RouletteFaced(me);
        if (!target) {
            HSM_LOG("roulette: C: nobody in front of my fighter");
            ui::Notify(notices::Id::NobodyInFront);
            return;
        }
        HSM_LOG("roulette: %s: I pull on entity %u", self ? "X" : "C", unsigned(target));
        const ModeEventMsg ask{ModeEventKind::RoulettePull, me, target};
        if (IsHost()) RouletteAsk(ask, NowMs());
        else if (hostPeer_) net_->Send(hostPeer_, kChanReliable, Encode(ask), true);
    }

    // Infection: an infected fighter's body is a zombie's (unverified in game): the zombie flag, the pain fields zeroed every frame and
    // Consciousness held above half of its spawn value. Only bodies this machine simulates; each body is logged once, with what it had.
    void InfectedTick() {
        if (!IsInfection(Format(info_.format)) || !CombatPhase(MatchPhase(info_.phase))) return;
        for (const FighterEntry& f : info_.fighters) {
            if (f.team != kInfectedTeam || !f.alive) continue;
            UObject* w = OwnedActorOf(f.entity);
            if (!w || adapter_.IsDead(w)) continue;
            const bool fresh = infectedBody_[f.entity] != w;
            if (fresh) { infectedBody_[f.entity] = w; infectedBaseline_[f.entity] = std::nan(""); }
            const game::Adapter::InfectedTraits t = adapter_.ApplyInfectedTraits(w, infectedBaseline_[f.entity]);
            if (fresh) {
                infectedBaseline_[f.entity] = t.baseline;
                HSM_LOG("%s", InfectedTraitLine(f.name.empty() ? "e" + std::to_string(f.entity) : f.name, t.zombieFlag, t.painFields, t.consciousness).c_str());
            }
        }
    }

    // Duel: a round nobody can finish is drawn (hsm_draw.h; test 2026-10-25: two rounds of almost four minutes with
    // both on the ground). No point to anyone; the usual gap, then both respawn. Every fighter of the round must be
    // seen, or nothing is decided this look.
    void CheckDraw(uint32_t now) {
        if (!match_.RoundInPlay() || !DueAt(now, nextDraw_)) return;
        nextDraw_ = now + kDrawSampleMs;
        std::vector<DownSample> live;
        for (const RosterMember& m : roster_.members()) {
            if (!match_.Has(m.entity) || !match_.Alive(m.entity) || RespawnQueued(m.entity)) continue;
            DownSample d;
            if (!SampleDown(m.entity, d)) return;
            live.push_back(d);
        }
        const DrawReason why = draw_.Update(live, now);
        if (why == DrawReason::None || live.empty() || !match_.Draw(now)) return;
        Kill k; k.victim = live[0].entity; k.killer = live.size() > 1 ? live[1].entity : 0;
        k.flags = why == DrawReason::Stalled ? 32 : 16;
        HSM_LOG("match: round %d drawn (%s, %zu fighters)", match_.round(), why == DrawReason::Stalled ? "no hits" : "all down", live.size());
        net_->Broadcast(kChanReliable, Encode(k), true);
        PushFeed(k);
        infoDirty_ = true;
    }

    // Item 9e: the first key or mouse button after a fight level loads, and where it went. For the -hsmauto -hsmmirror
    // case where the player's input never reached the fighter: a key seen with the game in front means the keys arrive
    // and the game's controller ignores them; another window in front, or nothing for a minute, means they never came.
    void InputProbeTick() {
        if (!probeSince_) return;
        const uint32_t now = NowMs();
        static constexpr int kKeys[] = {'W', 'A', 'S', 'D', VK_SPACE, VK_LBUTTON, VK_RBUTTON, VK_SHIFT, VK_CONTROL, 'E', 'Q', 'F', 'G', 'R'};
        int vk = 0;
        for (int k : kKeys)
            if (GetAsyncKeyState(k) & 0x8000) { vk = k; break; }
        if (!vk) {
            if (now - probeSince_ >= 60000) {
                HSM_LOG("input: no key or mouse button in the first 60 s of %s", currentLevel_.c_str());
                probeSince_ = 0;
            }
            return;
        }
        DWORD pid = 0;
        if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
        UObject* own = adapter_.PlayerWillie(0);
        HSM_LOG("input: first key after level load: vk 0x%02X, %u ms into %s; game window %s, chat %s, local fighter %s, game %s", vk,
                now - probeSince_, currentLevel_.c_str(), pid == GetCurrentProcessId() ? "in front" : "NOT in front",
                ui::Typing() ? "typing" : "closed", own ? (adapter_.IsDead(own) ? "dead" : "present") : "none",
                adapter_.GamePaused() ? "paused" : "running");
        probeSince_ = 0;
    }

    // Item 9c: the HUD's down mark (MatchInfo), from the draw check's last look (every kDrawSampleMs) while a round is fought.
    bool DownInRound(uint8_t e) const { return match_.RoundInPlay() && match_.Alive(e) && draw_.Down(e); }

    // What the draw check needs of a fighter: its body from the bones (a stand-in's follow its owner), its state from
    // its vitals (the owner's, for a stand-in).
    bool SampleDown(uint8_t e, DownSample& d) {
        UObject* w = EntityActor(e);
        FVector pelvis, footL, footR, handR, handL;
        if (!w || !adapter_.BoneLocation(w, "pelvis", pelvis) || !adapter_.BoneLocation(w, "foot_l", footL) ||
            !adapter_.BoneLocation(w, "foot_r", footR) || !adapter_.BoneLocation(w, "hand_r", handR) ||
            !adapter_.BoneLocation(w, "hand_l", handL)) return false;
        VitalsMsg own;
        const VitalsMsg* v = nullptr;
        if (e != MyEntity()) v = standIns_.Vitals(e);
        else if (adapter_.ReadVitals(w, e, own)) v = &own;
        if (!v) return false;
        d.entity = e;
        d.pelvisAboveFeetCm = pelvis.z - std::min(footL.z, footR.z);
        d.handR = {handR.x, handR.y, handR.z}; d.handL = {handL.x, handL.y, handL.z};
        d.fallen = (v->flags & 2) != 0; d.knockedOut = (v->flags & 4) != 0; d.health = v->health;
        return true;
    }

    // Held G: the fighter concedes the Duel round being fought (Match::Forfeit); the feed says they gave up. In the bot
    // formats' break between waves it is the player's vote to skip the break (Match::VoteSkip); in a fought wave of
    // Survival or Zombies it ends the fighter's life (GiveUpActionFor), so a stuck one is replaced at the next wave.
    // Host physics (and a held fighter): the body is simulated here, so the host kills it; otherwise its owner does.
    void KillDrivenBody(uint8_t e) {
        if (e == MyEntity() || e < 2 || e > kMaxFighters || !HostDrives(e)) return;
        if (UObject* w = EntityActor(e)) adapter_.TriggerDeath(w);
    }
    void HandleGiveUp(uint8_t e, uint32_t now) {
        if (progression_ && match_.phase() == MatchPhase::Results && match_.winner() == kHumanTeam) {   // won: G goes on (ClaimWin)
            coopOutcome_.Ended(match_.winner());          // the G may beat the match's ended event to here
            HSM_LOG("match: #%u held G after the win", e);
            ProgressionAdvance("G held after the win");
            return;
        }
        if (progression_ && !InWaveBreak(info_) && match_.GiveUpFight(e, now)) {
            RecordProgressionElimination(e, "give up");
            HSM_LOG("match: #%u gave up the Progression fight", e);
            Kill k; k.victim = e; k.flags = 8;
            net_->Broadcast(kChanReliable, Encode(k), true);
            PushFeed(k);
            infoDirty_ = true;
            return;
        }
        if (IsBotFormat(match_.config().format)) {
            if (match_.BreakLeftMs(now) == 0) {                // a wave being fought: G gives this life up
                const MatchPhase ph = match_.phase();
                if (progression_ || (ph != MatchPhase::Live && ph != MatchPhase::SuddenDeath) || RespawnQueued(e) || !match_.Alive(e)) {
                    HSM_LOG("match: #%u held G, but there is nothing to give up (dead, waiting, or no wave being fought)", e);
                    return;
                }
                gaveUp_[e] = now;                          // HandleDeath scores that death as a give-up (flag 8, no killer)
                HSM_LOG("match: #%u gave up the wave (%s)", e, match_.config().format == Format::Zombies ? "Zombies" : "Survival");
                KillDrivenBody(e);
                return;
            }
            if (!match_.VoteSkip(e, now)) { HSM_LOG("match: #%u held G, but it already voted to skip the break", e); return; }
            HSM_LOG("match: #%u votes to skip the break (%zu/%zu)", e, match_.SkipVotes(), match_.SkipVotesNeeded());
            infoDirty_ = true;
            return;
        }
        // Free-for-all, teams and Duel: G ends the fighter's life (its owner calls Death right after sending this). The
        // death that follows within kGaveUpWindowMs is scored as a give-up: the last attacker within a minute gets the
        // kill (in a Duel the round too), nobody otherwise. GiveUpFallbackTick ends it here if no death arrives.
        if (RespawnQueued(e) || !match_.Alive(e)) { HSM_LOG("match: #%u held G, but it is dead or waiting to respawn", e); return; }   // F6
        if (IsRoundFormat(match_.config().format) && !match_.RoundInPlay()) { HSM_LOG("match: #%u held G, but there is no round to give up", e); return; }
        gaveUp_[e] = now;                                  // HandleDeath scores that death as a give-up (flag 8)
        HSM_LOG("match: #%u gives up (last attacker #%u)", e, kills_.KillerOf(e, now));
        KillDrivenBody(e);
    }

    // A give-up whose death never came (the game's Death call did nothing, or the owner's report was lost): the host
    // scores it anyway once the window has passed, so G always ends the fight for that fighter.
    void GiveUpFallbackTick(uint32_t now) {
        for (auto it = gaveUp_.begin(); it != gaveUp_.end();) {
            const uint8_t e = it->first;
            if (GaveUpDeath(it->second, now)) { ++it; continue; }
            it = gaveUp_.erase(it);
            if (!match_.Alive(e) || RespawnQueued(e)) continue;
            HSM_LOG("match: #%u gave up but no death followed in %u ms; scoring it now", e, unsigned(kGaveUpWindowMs));
            uint8_t killer = kills_.KillerOf(e, now);
            if (killer == e || IsBotFormat(match_.config().format)) killer = 0;
            match_.OnDeath(e, killer, now);
            if (progression_ && match_.config().progressionOneLife) RecordProgressionElimination(e, "give up fallback");
            Kill k; k.killer = killer; k.victim = e; k.flags = 8;
            net_->Broadcast(kChanReliable, Encode(k), true);
            PushFeed(k);
            infoDirty_ = true;
        }
    }

    // Duel's new round, and free-for-all and teams' rematch, start without the weapons and armour pieces dropped before
    // (weapons piled up 5 -> 36 in test 13). Every machine clears its own copies; the prop sync lets go of the ones it
    // was moving. Armour the level had at the match start stays (LooseTimer's baseline). `mask` (kClear*): which passes run;
    // the timer, the Duel round and the rematch clear weapons and armour, the host's /clear any of the three (rocks: moved props).
    void ClearDroppedWeapons(uint8_t mask = kClearWeapons | kClearArmor, const char* why = nullptr) {
        if (!MatchLevel()) return;
        game::Adapter::DropClear weapons;
        if (mask & kClearWeapons) weapons = adapter_.DestroyDroppedWeapons([this](UObject* w) { return props_.IsLevelWeaponAtStart(w); });
        int armor = 0;
        if ((mask & kClearArmor) && looseOn_) {
            std::unordered_map<uint64_t, UObject*> byId;
            const std::vector<uint64_t> ids = LooseIds(byId);
            const double now = double(NowMs());
            looseTimer_.Sweep(ids, now);                                   // a piece dropped since the last sweep is timed too
            for (uint64_t id : looseTimer_.Sweep(ids, now + kIdleDespawnMs)) { adapter_.DestroyActor(byId[id]); ++armor; }   // all but the baseline
        }
        const size_t rocks = (mask & kClearRocks) ? props_.ClearMovedProps(game::SteadyNowMs()) : 0;
        HSM_LOG("drops: %s, cleared %d dropped weapon(s) (kept: held %d, sheathed %d, level %d), %d armour piece(s) and %zu prop(s) [%s]",
                why ? why : IsRoundFormat(Format(info_.format)) ? "new round" : "rematch", weapons.destroyed, weapons.held,
                weapons.sheathed, weapons.level, armor, rocks, ClearMaskText(mask).c_str());
    }

    // The host's /clear [all|weapons|armor|rocks] (ModerationLine, after the admin gate): every machine clears its own copy of
    // the ground (GroundClear), this one too, and everybody gets one SERVER line saying who did it.
    void HostClearGround(uint8_t mask, uint32_t from) {
        if (!mask) { Reply(from, "Usage: /clear [all|weapons|armor|rocks]"); return; }
        if (!MatchLevel()) { Reply(from, "Nothing to clear: no match is running."); return; }
        GroundClearMsg m;
        m.seq = ++groundClearSeq_; m.mask = mask;
        if (net_) net_->Broadcast(kChanReliable, Encode(m), true);
        ClearDroppedWeapons(mask, "/clear");
        HSM_LOG("moderation: %s cleared the ground (%s)", IssuerName(from).c_str(), ClearMaskText(mask).c_str());
        ServerSay("Ground cleared (" + ClearMaskText(mask) + ") by " + IssuerName(from));
    }

    // ---------------------------------------------------------------- map reload that keeps the match (session/hsm_map_reset.h)
    ReloadVerdict ReloadAllowed() const {
        const Format f = match_.config().format;
        return MidMatchReload(MatchLevel() && net_ != nullptr, match_.phase() != MatchPhase::Idle, IsBotFormat(f) || progression_,
                              reloadPending_ || keptMatch_.has_value());
    }

    // The same level again for everyone (every prop and structure as the level builds them); OnLevelLoaded keeps the match
    // and RestoreKeptMatch respawns the fighters once all are in.
    void HostReloadKeepMatch(const std::string& why) {
        reloadPending_ = true; reloadLevel_ = currentLevel_;
        if (!fightSettings_.empty()) game::ApplyGameSettings(fightSettings_);   // the travel's own settings, not what the level made of them
        HSM_LOG("reset: reloading %s (%s), round %d", currentLevel_.c_str(), why.c_str(), int(match_.round()));
        HostTravel(lastTravel_ ? lastTravel_->level : currentLevel_);
    }

    void HostResetMap(uint32_t from) {
        switch (ReloadAllowed()) {
            case ReloadVerdict::NoMatch: Reply(from, "Nothing to reset: no match is running."); return;
            case ReloadVerdict::Unsupported: Reply(from, "Map reset is not available in this mode."); return;
            case ReloadVerdict::Travelling: Reply(from, "The map is already reloading."); return;
            case ReloadVerdict::Reload: break;
        }
        ServerSay("Map reset by " + IssuerName(from));
        HostReloadKeepMatch("/resetmap by " + IssuerName(from));
    }

    void RestoreKeptMatch(uint32_t now) {
        match_ = std::move(*keptMatch_); keptMatch_.reset();
        roleOf_ = std::move(keptRoles_); keptRoles_.clear(); rolesDirty_ = true;
        respawnQueue_.clear(); batchPlaced_.clear();
        for (const RosterMember& m : roster_.members()) {
            if (!match_.Has(m.entity)) continue;   // joined during the load: the usual joiner path
            if (IsQueueFormat(match_.config().format) && match_.Benched(m.entity)) BenchEntity(m.entity, "map reload");
            else { respawnBatch_ = true; RespawnEntity(m.entity); batchPlaced_.push_back(m.entity); }
        }
        respawnBatch_ = false; batchPlaced_.clear();
        draw_.Reset(now); sidesValid_ = false; infoDirty_ = true;
        HSM_LOG("reset: reload done, match kept (round %d)", int(match_.round()));
    }

    // The "Clear ground" lobby setting (free-for-all, teams, Brawl): every clearGroundS seconds of a fought phase the host
    // clears its own drops and counts it in MatchInfo.clearCount; each client clears when that count changes (MatchInfo).
    // Held and worn gear stays: ClearDroppedWeapons skips what is held and armour that is attached.
    void GroundClearTick(uint32_t now) {
        const MatchConfig& c = match_.config();
        if (!c.clearGroundS || !CombatPhase(match_.phase())) { nextGroundClear_ = 0; return; }
        if (!nextGroundClear_) { nextGroundClear_ = now + uint32_t(c.clearGroundS) * 1000u; return; }
        if (!DueAt(now, nextGroundClear_)) return;
        nextGroundClear_ = now + uint32_t(c.clearGroundS) * 1000u;
        ++clearCount_; infoDirty_ = true;
        GroundCleared();
    }
    void GroundCleared() {
        ClearDroppedWeapons(kClearWeapons | kClearArmor, "timer");
        ui::Notify(notices::Id::GroundCleared);
    }

    // Map reset (session/hsm_map_reset.h): the host's setting map_reset sends one MapReset when the drops are cleared (a Duel
    // round, a rematch); every machine, the host too, runs it once the own respawn and the drop clear are done (MapResetGate).
    // Not before a travel (role=server, the Progression hub): the level is going away.
    void HostMapReset(bool rematch) {
        // A reset puts back the props and the weapons, never a structure nor a shattered board (its pieces cannot be joined
        // again). Pit Bridge Duels reload the map instead (HostReloadKeepMatch) unless map_reset is off.
        if (match_.config().format == Format::PitBridgeDuel && !pitBridgeNoted_) { pitBridgeNoted_ = true; HSM_LOG("pitbridge: map_reset is off; the bridge stays broken after a round"); }
        if (!cfg_.mapReset || !MatchLevel() || !net_ || (rematch && (IsServer() || progression_))) return;
        MapResetMsg m;
        m.seq = ++mapResetSeq_;
        m.round = uint16_t(match_.round());
        m.flags = rematch ? kMapResetRematch : 0;
        net_->Broadcast(kChanReliable, Encode(m), true);
        mapGate_.Queue(m, NowMs());
    }
    void MapResetTick() {
        if (!mapGate_.pending()) return;
        MapResetMsg m;
        const bool busy = ownDeadPending_ || dropClearPending_ || !respawnQueue_.empty();
        if (!mapGate_.Poll(NowMs(), busy, m)) return;
        if (MatchLevel()) props_.MapReset(game::SteadyNowMs(), m.flags);
    }

    // The loose armour pieces here, keyed by object (LooseTimer ids).
    std::vector<uint64_t> LooseIds(std::unordered_map<uint64_t, UObject*>& byId) {
        std::vector<uint64_t> ids;
        for (UObject* a : adapter_.LooseArmor()) { const uint64_t id = uint64_t(reinterpret_cast<uintptr_t>(a)); ids.push_back(id); byId[id] = a; }
        return ids;
    }

    // The Props row Off (#1252): every machine removes its own copy of the map's loose props, every 2 s while a match runs
    // in this level (a round reset puts moved props back, props tracked late are found), as /clear rocks does but moved
    // or not (session/hsm_ground_clear.h PropsOffClears). Each machine clears the same level props, so nobody is told.
    void PropsOffTick(bool running) {
        const uint32_t now = NowMs();
        if (!running || now < nextPropsOff_) return;
        nextPropsOff_ = now + 2000;
        if (!steamMode() || !lobby_.InLobby() || !lobby_.config().propsOff) return;   // Progression too (#4863); the Tavern is no MatchLevel
        props_.ClearMovedProps(game::SteadyNowMs(), true);
    }

    // Every machine, every frame: what clears the drops in this format (DropClearFor). The bot formats: weapons a
    // minute after they went FREE (the prop sync), loose armour a minute after it was first seen loose here. The timer's
    // baseline is taken when a match starts in this level, so armour the level had stays.
    void DropsTick() {
        const bool running = MatchLevel() && info_.phase != uint8_t(MatchPhase::Idle);
        if (running) props_.MarkBaseline();              // the map reset's baseline (the first call counts)
        PropsOffTick(running);
        const bool idle = running && DropClearFor(Format(info_.format)) == DropClear::AfterIdle;
        props_.SetIdleDespawn(idle);
        if (!running) { if (looseOn_) { looseTimer_.Reset(); looseOn_ = false; } return; }
        const uint32_t now = NowMs();
        if (looseOn_ && now < nextLooseSweep_) return;
        looseOn_ = true; nextLooseSweep_ = now + kLooseSweepMs;
        std::unordered_map<uint64_t, UObject*> byId;
        const std::vector<uint64_t> due = looseTimer_.Sweep(LooseIds(byId), double(now));
        if (!idle) return;                                                 // timed only, for the next clear
        for (uint64_t id : due) {
            if (++loosePurged_ <= 20)
                HSM_LOG("drops: loose armour %s despawned: a minute loose", ObjectName(byId[id]).c_str());
            adapter_.DestroyActor(byId[id]);
        }
    }

    // The Win by row (#1407, match/hsm_win_by.h): the game's own duel rules. Willie_BP checks first blood (1) or a
    // knockdown (2) from the fighter's own "Current Lose Condition", copied from the game instance at BeginPlay, and
    // calls Event Lose Match, which the stock flow guard turns into a ring-out. So the condition is set on the fighter
    // this machine simulates, every 250 ms (a new body each round, a respawn). Death sets nothing: the fighter keeps the
    // game's own value. Stand-ins are left alone; their Event Lose Match is dropped by RingOut anyway. Owner sync only.
    void WinByTick() {
        const uint32_t now = NowMs();
        if (now < nextWinBy_) return;
        nextWinBy_ = now + 250;
        if (!stockFlowGuard_ || !steamMode() || !lobby_.InLobby() || lobby_.Progression() || !MatchLevel()) { winByWillie_ = nullptr; return; }
        UObject* w = myWillie_.load();
        if (!w || OwnedEntityOf(w) != MyEntity() || adapter_.IsDead(w)) return;
        const WinBy rule = EffectiveWinBy(Format(info_.format), HostPhysics(), lobby_.config().winBy);
        const int want = WinByLoseCondition(rule);
        uint8_t* lc = Field<uint8_t>(w, "Current Lose Condition");
        if (!lc) return;
        if (want < 0) {   // back to Death (the host changed the row, or the format): the body gets its own value back
            if (w == winByWillie_) { *lc = winByWas_; winByWillie_ = nullptr; HSM_LOG("match: Win by off on #%u (lose condition %u)", MyEntity(), winByWas_); }
            // #4653: a first blood or knockdown condition the body brought from the game instance is no rule of this match: its
            // Event Lose Match was scored as a give-up (a knocked-down fighter "gave up" with G never held).
            if (const uint8_t keep = DeathRuleLoseCondition(*lc); keep != *lc) {
                if (++loseCleared_ <= 20) HSM_LOG("match: #%u had lose condition %u (the game's own %s rule) under Death; set to %u (%u)", MyEntity(), *lc, *lc == 1 ? "first blood" : "knockdown", keep, loseCleared_);
                *lc = keep;
            }
            return;
        }
        if (*lc == uint8_t(want)) return;
        if (w != winByWillie_) {   // once per body
            winByWillie_ = w; winByWas_ = *lc;
            const uint8_t* gm = Field<uint8_t>(w, "Current Game Mode Enum");
            HSM_LOG("match: Win by %s on #%u (lose condition %u -> %d, game mode %d; the game checks it only in game mode 1)",
                    WinByName(rule), MyEntity(), *lc, want, gm ? int(*gm) : -1);
        }
        *lc = uint8_t(want);
    }

    // Hold G to give up a fought round or wave (GiveUpHold), or in a bot format's break to vote to skip it: the host's
    // own here, a client's by asking the host.
    void GiveUpTick() {
        if (!localFighter_) return;
        const uint32_t now = NowMs();
        bool down = false;
        const MatchInfo mi = Extrapolate(info_, infoAt_, now);     // F6: the clocks run on between the once-a-second infos
        UObject* own = adapter_.PlayerWillie(0);
        const bool alive = own && !adapter_.IsDead(own) && EntityAlive(MyEntity());
        // GiveUpActionFor (hsm_giveup_action.h): free-for-all, teams, Duel and the waves of Survival and Zombies: G ends
        // this life at any time, downed or not (the game's knocked-down flags were missed in the pre1 test); the death
        // path credits the last attacker. Progression co-op: the stock give-up screen is suppressed, so G gives the fight
        // up. The break between waves: G votes to skip it. F6: G while out of the fight used to be dropped silently.
        const GiveUpAction act = GiveUpActionFor(mi, alive, !own || adapter_.IsDead(own) || ownDeadPending_, oneFight_);
        const bool pvp = act == GiveUpAction::GiveUp;
        const bool skip = act == GiveUpAction::SkipBreak;
        const bool coop = act == GiveUpAction::GiveUpFight;
        const bool claim = act == GiveUpAction::ClaimWin;   // a Progression fight won: G goes on (the next round or the Tavern)
        const bool waiting = act == GiveUpAction::Waiting;
        if (MatchLevel() && act != GiveUpAction::None && !ui::Typing() && !game::fetchlink::KeysHeld()) {
            if (GetAsyncKeyState('G') & 0x8000) {   // the key first: asking whose window is in front is the dearer call
                DWORD pid = 0;
                if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
                down = pid == GetCurrentProcessId();
            }
        }
        if (down && waiting) {
            if (!giveUpWait_) HSM_LOG("match: G held, but there is nothing to give up (dead or waiting for the next round)");
            giveUpWait_ = true;
            giveUp_.Update(false, now);
            return;
        }
        giveUpWait_ = false;
        if (!giveUp_.Update(down, now)) return;
        const uint8_t me = MyEntity();
        HSM_LOG("match: G held %u ms: %s (#%u)", unsigned(GiveUpHold::kHoldMs),
                skip ? "voting to skip the break" : claim ? "going on after the win" : coop ? "giving up the fight"
                : IsBotFormat(Format(mi.format)) ? "giving up the wave" : "giving up", me);
        if (IsHost()) HandleGiveUp(me, now);
        else if (hostPeer_) { GiveUpMsg g; g.entity = me; net_->Send(hostPeer_, kChanReliable, Encode(g), true); }
        // The normal death path: ReportOwnDeath / DetectDeaths credit the attacker. Only where this machine simulates the
        // fighter: under host physics (or while another machine holds it) mine is a replica, and the host kills it.
        if (pvp && own && !HostPhysics() && !MyFighterHanded()) adapter_.TriggerDeath(own);
    }

    // Team side point for a (re)spawn, farthest from living enemies; each entity has its own spread slot around it
    // (SpreadSlot: humans on ring 1, bots further out), moved on to the next free one when a body is there.
    // The spawn points and the team arcs they fall in (once per match): the spawners, else rings round the host.
    void EnsureSides(const std::vector<UObject*>& ignore) {
        if (sidesValid_) return;
        pitEnds_ = false;
        depthSides_ = false;
        botSpread_ = 0;
        sidePoints_.clear();
        std::vector<int> rows;
        sidePoints_ = SpawnerPoints(ignore, &rows);
        const bool spawners = sidePoints_.size() >= 2 && rows.size() == sidePoints_.size();
        if (sidePoints_.size() < 2) sidePoints_ = RingCandidates(kSideRingCm, ignore);   // no spawners: a ring around the host
        if (sidePoints_.size() < 2) sidePoints_ = RingCandidates(kNoSpawnerRingCm, ignore);   // a tighter one (a small yard)
        if (sidePoints_.size() < 2) {                  // nothing standable in view: around the host itself (StandableNear
            FVector c = hostWillie_ ? adapter_.ActorLocation(hostWillie_) : FVector{};
            if (IsServer()) { AnchorKind ak; if (!HostAnchor(c, ak)) c = FVector{}; }   // spreads with the wall checks);
            sidePoints_.assign(2, Point3{c.x, c.y, c.z});   // never an unchecked ring, which lands past fences
        }
        sides_ = PartitionSides(sidePoints_, std::max(TeamCount(match_.config().format, match_.config().teams), 1));
        if (match_.config().format == Format::PitBridgeDuel) PitBridgeSides();
        if (spawners && match_.config().format == Format::PlayersVsBots && game::cryptslayout::Active()) CryptsStartSides(rows);
        sidesArea_ = AreaOf(sidePoints_);
        sidesValid_ = !game::cryptslayout::Loading();   // a shared Crypts map's rooms still loading: again next time
    }
    // A shared Crypts map in Players vs Bots (match/hsm_crypts_start.h): the players' side is the entrance and the rooms
    // joined to it, the bots' every deeper room; a one-room map keeps the split by angle.
    void CryptsStartSides(const std::vector<int>& rows) {
        const crypts::Layout* l = game::cryptslayout::Current();
        if (!l) return;
        const std::vector<int> rowDepth = crypts::RowDepths(*l);
        std::vector<int> depth(rows.size(), -1);
        for (size_t i = 0; i < rows.size(); ++i)
            if (rows[i] >= 0 && size_t(rows[i]) < rowDepth.size()) depth[i] = rowDepth[size_t(rows[i])];
        std::vector<int8_t> s = crypts::DepthSides(depth);
        if (s.empty()) {
            if (cryptsStartLogged_ != currentLevel_) {
                cryptsStartLogged_ = currentLevel_;
                HSM_LOG("crypts layout: Players vs Bots on %s: no entrance-and-deeper split of %zu spawn point(s); sides by angle", l->name, rows.size());
            }
            return;
        }
        size_t players = 0, bots = 0, none = 0;
        for (int8_t t : s) { players += t == kHumanTeam; bots += t == kBotTeam; none += t == kNoTeam; }
        sides_ = std::move(s);
        depthSides_ = true;
        if (cryptsStartLogged_ != currentLevel_) {
            cryptsStartLogged_ = currentLevel_;
            HSM_LOG("crypts layout: Players vs Bots on %s: the players start at the entrance (%zu spawn point(s), depth %d or less), the bots spread through the rooms beyond (%zu point(s)); %zu in no room",
                    l->name, players, crypts::kStartDepth, bots, none);
        }
    }
    // A Progression co-op start (session/hsm_spawn.h CoopStartTaken): the host where the stock spawner put the player, the
    // others round it, clear of every fighter in the level and of every other spawner (an opponent's or the mercenary's).
    FVector CoopStartPoint(uint8_t e, double& yawDeg) {
        yawDeg = coopStart_->yaw;
        const Point3 c{coopStart_->at.x, coopStart_->at.y, coopStart_->at.z};
        if (e == HostEntity()) { HSM_LOG("host: Progression start: #%u where the stock spawner put the player (%.0f, %.0f, %.0f)", e, c.x, c.y, c.z); return coopStart_->at; }
        const std::vector<UObject*>& ignore = SpawnIgnore();
        EnsureSides(ignore);
        std::vector<Point3> fighters = BodiesExcept(e);
        for (UObject* w : adapter_.AllWillies()) { const FVector v = adapter_.ActorLocation(w); fighters.push_back({v.x, v.y, v.z}); }
        const std::vector<Point3> taken = CoopStartTaken(c, fighters, SpawnerPoints(ignore));
        size_t skipped = 0;
        const Point3 p = StandableSpot(c, taken, e, kMinFighterGapCm, sidesArea_, [&](const Point3& a, const Point3& b) { return Stands(a, b, ignore); }, &skipped);
        double nearest = 1e12;
        for (const Point3& t : taken) nearest = std::min(nearest, std::sqrt(FlatDist2(p, t)));
        HSM_LOG("host: Progression start: #%u at (%.0f, %.0f) by the player's spot, %.0f cm from the nearest fighter or other spawner (%zu slot(s) passed over)",
                e, p.x, p.y, taken.empty() ? 0.0 : nearest, skipped);
        return Grounded({p.x, p.y, p.z}, ignore);
    }

    FVector SidePoint(int8_t team, uint8_t entity, double& yawDeg, int pitSide = -1, bool nearMates = false) {
        const std::vector<UObject*>& ignore = SpawnIgnore();
        EnsureSides(ignore);
        std::vector<Point3> enemies, mates;
        for (const RosterMember& m : roster_.members()) AddEnemy(enemies, m.entity, team, entity);
        for (auto& [e, ref] : bots_) AddEnemy(enemies, e, team, entity);
        if (nearMates && pitSide < 0 && team != kNoTeam)
            for (const RosterMember& m : roster_.members()) AddMate(mates, m.entity, team, entity);
        const Point3& p = sidePoints_[pitSide >= 0 ? PickRespawn(sidePoints_, sides_, int8_t(pitSide), enemies)
                                      : depthSides_ && team == kBotTeam ? crypts::SpreadPick(sidePoints_, sides_, kBotTeam, botSpread_++, enemies)   // spread through the rooms
                                                   : PickRespawnNearTeam(sidePoints_, sides_, team, enemies, mates)];
        const Point3 spot = pitEnds_ ? p : StandableNear(p, entity, entity, sidesArea_, ignore, sidePoints_);   // a bridge end is stood on as it is: a spread slot lands in the Pit
        FVector at = Grounded({spot.x, spot.y, spot.z}, ignore);
        double cx = 0, cy = 0;
        for (const Point3& q : sidePoints_) { cx += q.x; cy += q.y; }
        cx /= double(sidePoints_.size()); cy /= double(sidePoints_.size());
        yawDeg = std::atan2(cy - at.y, cx - at.x) * 57.29577951308232;   // face the middle
        return at;
    }

    // Pit Bridge Duels: the two fighters start at the two ends of the bridge. The bridge board's bounds give the ends (hsm_pitbridge.h);
    // without a board the Pit's spawn points are split into two sides (PartitionSides) and each fighter takes the farthest point of its side.
    void PitBridgeSides() {
        pitEnds_ = false;
        std::vector<BridgeEnds> ends;
        std::vector<double> lengths;
        for (const game::Adapter::ActorBox& b : adapter_.BridgeBoards()) {
            ends.push_back(BridgeEndsFrom({b.origin.x, b.origin.y, b.origin.z}, {b.extent.x, b.extent.y, b.extent.z}));
            lengths.push_back(std::max(b.extent.x, b.extent.y));
        }
        const int at = PickBridge(ends, lengths);
        if (at >= 0) {
            sidePoints_ = {ends[size_t(at)].a, ends[size_t(at)].b};
            sides_ = {0, 1};
            pitEnds_ = true;
            HSM_LOG("pitbridge: spawning at the bridge's ends (BP_Structure_Board_Destructible_1X6M_C, %zu board(s)): (%.0f, %.0f, %.0f) and (%.0f, %.0f, %.0f)",
                    ends.size(), sidePoints_[0].x, sidePoints_[0].y, sidePoints_[0].z, sidePoints_[1].x, sidePoints_[1].y, sidePoints_[1].z);
            return;
        }
        sides_ = PartitionSides(sidePoints_, 2);
        std::vector<Point3> first(2);
        std::vector<int> n(2, 0);
        for (size_t i = 0; i < sidePoints_.size() && i < sides_.size(); ++i) {
            const size_t s = size_t(std::clamp<int>(sides_[i], 0, 1));
            if (!n[s]++) first[s] = sidePoints_[i];
        }
        HSM_LOG("pitbridge: no bridge board found (%zu candidate(s)); spawning on two sides of %zu spawn point(s): side 0 %d point(s) from (%.0f, %.0f, %.0f), side 1 %d from (%.0f, %.0f, %.0f)",
                ends.size(), sidePoints_.size(), n[0], first[0].x, first[0].y, first[0].z, n[1], first[1].x, first[1].y, first[1].z);
    }

    // Tournament, Pit Bridge Duels: who fights now, for the log.
    void LogPairing(const char* why) {
        const Format f = match_.config().format;
        if (!IsQueueFormat(f)) return;
        if (f == Format::Tournament) {
            Bracket::Game g;
            if (match_.bracket().Current(g))
                HSM_LOG("tournament: %s: %s %d/%d (round %d): entity %u vs %u, first to %u; bench:%s", why, match_.bracket().StageName(g.round).c_str(),
                        match_.bracket().GameNumber(g.round, g.index), match_.bracket().PlayedGames(g.round), match_.round(), unsigned(g.a), unsigned(g.b),
                        unsigned(match_.config().scoreLimit), BenchText().c_str());
            else HSM_LOG("tournament: %s: bracket decided", why);
        } else {
            std::string order;
            for (uint8_t e : match_.queue().order()) order += " " + std::to_string(e);
            HSM_LOG("pitbridge: %s: fight %d: entity %u vs %u (streak %u); queue:%s", why, match_.round(), unsigned(match_.PairA()), unsigned(match_.PairB()),
                    unsigned(match_.queue().streak()), order.c_str());
        }
    }
    std::string BenchText() const {
        std::string s;
        for (const RosterMember& m : roster_.members()) if (match_.Benched(m.entity)) s += " " + std::to_string(m.entity);
        return s.empty() ? " none" : s;
    }
    static const char* ModeLogName(Format f) { return f == Format::Tournament ? "tournament" : "pitbridge"; }

    // Tournament, Pit Bridge Duels: this fighter sits out (not in the pairing now, a late joiner). No body in the fight: a client's is
    // taken away from everyone (Despawn; the client's own pawn goes down at its end, BenchedBodyTick), the host's own is put down and
    // taken from the clients too (#636). Either way it spectates (SpectateTick) until the match puts it in a pairing and respawns it
    // (RespawnEntity).
    void BenchEntity(uint8_t e, const char* why) {
        if (e < 1 || e > kMaxFighters) return;
        const uint8_t slot = uint8_t(e - 1);
        if (!roster_.BySlot(slot)) return;
        std::erase(respawnQueue_, e);
        if (slot == 0) {
            ownRespawn_.Reset();
            if (hostWillie_ && !adapter_.IsDead(hostWillie_)) adapter_.TriggerDeath(hostWillie_);   // the host's own view dies
            ForgetPoseStream(e); standIns_.Forget(e); gore_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e); lives_.erase(e);
            severs_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e);
            Despawn dp; dp.entity = e;
            net_->Broadcast(kChanReliable, Encode(dp), true);   // the clients' copies of the body go (their Despawn handler)
            HSM_LOG("host: entity %u (the host) benched: %s; body taken from the clients", unsigned(e), why);
            return;
        }
        if (leases_.Active(e)) WriteLease(e, kNoSlot, 0, 0, "bench");
        DespawnFighter(slot);
        lostSlots_.erase(slot);   // a failed respawn must not put a benched fighter back in the arena
        ForgetPoseStream(e); standIns_.Forget(e); gore_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e); lives_.erase(e);
        severs_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e);
        Despawn dp; dp.entity = e;
        net_->Broadcast(kChanReliable, Encode(dp), true);
        HSM_LOG("host: entity %u (slot %u) benched: %s", unsigned(e), unsigned(slot), why);
    }

    // A client, benched: the host took its fighter out of the match, but its own pawn still stands here (the Duel bench too: a joiner
    // has the level's fresh one, #4257). It goes down once, so the spectator camera takes over and nothing of it fights.
    // Which bench, and how it is told from a fighter down between rounds: match/hsm_bench_pawn.h.
    void BenchedBodyTick() {
        if (IsHost() || !MatchLevel() || !world_.myEntity()) { benchKilled_ = nullptr; return; }
        UObject* own = adapter_.PlayerWillie(0);
        if (!own || adapter_.IsDead(own) || benchKilled_ == own) return;
        // ownDeadPending_ from the level change on: the host's Spawn has not replaced the level's stock pawn yet (OnOwnSpawn).
        if (!BenchedPawnGoesDown(info_, world_.myEntity(), HostCountsMeDown(), ownDeadPending_ && levelGate_.Open())) return;
        benchKilled_ = own;
        HSM_LOG("bench: I am on the bench (%s); my pawn goes down and I watch", BenchName(Format(info_.format)));
        adapter_.TriggerDeath(own);
    }

    void AddEnemy(std::vector<Point3>& out, uint8_t e, int8_t team, uint8_t self) {
        if (e == self || !match_.Alive(e) || (team != kNoTeam && match_.TeamOf(e) == team)) return;
        if (UObject* w = EntityActor(e)) { FVector v = adapter_.ActorLocation(w); out.push_back({v.x, v.y, v.z}); }
    }

    // A teammate whose body is where it fights now: alive, not waiting in the respawn queue, and in a batch respawn
    // (RespawnAll) only one already placed by it (the others still stand where the last round left them).
    void AddMate(std::vector<Point3>& out, uint8_t e, int8_t team, uint8_t self) {
        if (e == self || !match_.Alive(e) || match_.TeamOf(e) != team || RespawnQueued(e)) return;
        if (respawnBatch_ && std::find(batchPlaced_.begin(), batchPlaced_.end(), e) == batchPlaced_.end()) return;
        if (UObject* w = EntityActor(e)) { FVector v = adapter_.ActorLocation(w); out.push_back({v.x, v.y, v.z}); }
    }

    void RespawnEntity(uint8_t e) {
        if (e < 1 || e > kMaxFighters) return;            // bots come back as waves, not respawns
        if (ProgressionOneLifeEliminated(e)) { BenchEntity(e, "Progression One life"); return; }
        uint8_t slot = uint8_t(e - 1);
        if (!roster_.BySlot(slot)) { match_.MarkRespawned(e); return; }
        if (slot != 0 && cryptReady_.Armed() && !cryptReady_.IsReady(slot)) {
            // #3846: no "(now)" destroy and respawn of a client whose rooms are not in; SpawnDue gives it its body once they are.
            match_.MarkRespawned(e);
            return;
        }
        if (IsQueueFormat(match_.config().format) && match_.Benched(e)) return;   // on the bench: no body (BenchEntity)
        if (!BodyAllowed(bench_, e, travelSeq_)) return;                          // back in the lobby: no body until the next travel (OnBackToLobby)
        int8_t team = match_.TeamOf(e);
        double yaw = 0;
        const int pitSide = match_.config().format == Format::PitBridgeDuel ? PitSideOf(e == match_.PairA() ? 0 : 1) : -1;   // a side of the bridge, not a team
        FVector at = progression_ && coopStart_ ? CoopStartPoint(e, yaw) : SidePoint(team, e, yaw, pitSide, true);   // next to the team (2263)
        FlushRoles();
        game::Adapter::SpawnOptions o; o.at = at; o.yawDeg = yaw; o.teamInt = slot == 0 ? 1 : TeamIntFor(team, e);
        o.fighterClass = FighterClassFor(match_.config().format == Format::Zombies, slot != 0 && team == kBotTeam,
                                         IsInfection(match_.config().format) && team == kInfectedTeam);   // Infection: the infected come back as zombies
        o.brain = slot == 0 || HostPhysics();
        ApplyRole(o, e);
        if (slot != 0 && match_.Has(e)) MatchGearFor(slot);   // its own upload came in since the deal: the match's gear again
        uint32_t id = slot == 0 ? hostBlobs_.LatestFor(0) : director_.BlobFor(slot);
        o.blob = hostBlobs_.Get(id);
        UObject* w = nullptr;
        severs_.Forget(e);                           // a new body: its stuck blades, holds and severs start afresh
        claims_.Forget(e); fx_.Forget(e); equip_.Forget(e);
        if (leases_.Active(e)) WriteLease(e, kNoSlot, 0, 0, "respawn");   // a new body is its owner's: given back ahead of its Spawn
        if (slot == 0) {
            ownRespawn_.Begin();
            w = RespawnLocalNow(o);
            if (!w) {
                const bool retry = ownRespawn_.Failed(NowMs());
                match_.PlayerSpawnFailed(e);
                infoDirty_ = true;
                HSM_LOG("host: own respawn attempt %d/%d failed, %s", ownRespawn_.attempts(), RespawnRetry::kMaxAttempts,
                        retry ? "retrying in 1 s" : "waiting for the next round");
                return;
            }
            hostWillie_ = w;
            ownRespawn_.Reset();
        }
        else {
            DespawnFighter(slot);
            ForgetPoseStream(e); standIns_.Forget(e); gore_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e);   // the new body's stream starts afresh
            w = SpawnFighterNow(o); fighters_[slot].actor.Set(w);
            if (w && !HostPhysics()) standIns_.Attach(e, w);
        }
        lives_.erase(e);   // the last owner's death fallback belongs to the previous body, including slot zero
        Spawn sp; sp.entity = e; sp.ownerSlot = slot; sp.kind = EntityKind::Fighter; sp.team = team; sp.blobId = o.blob ? id : 0; sp.life = lifeBook_.Bump(e);
        sp.x = float(at.x); sp.y = float(at.y); sp.z = float(at.z); sp.yaw = float(yaw);
        // rev 36: the Crossbows row's draw; Crossbow TDM: everybody, a late joiner too. rev 38: kSpawnZombie, every machine
        // builds it as the zombie Willie; an infected holder comes back without the crossbow (match/hsm_crossbow.h).
        sp.flags = SpawnBodyFlags(xbowHolders_.count(e) || CrossbowForEveryone(match_.config().format, xbowChecked_ && xbowUsable_),
                                  IsZombieClass(o.fighterClass));
        director_.MarkSpawned(sp);
        Despawn dp; dp.entity = e;
        net_->Broadcast(kChanReliable, Encode(dp), true);
        net_->Broadcast(kChanReliable, Encode(sp), true);
        match_.MarkRespawned(e); kills_.Forget(e);
        props_.NoteGift(e, sp.flags);   // #3910: every stand-in of this fighter builds the gift's copy when its pose shows it
        if (w && (sp.flags & kSpawnCrossbow) && (slot == 0 || HostPhysics())) QueueCrossbow(w, e);   // a body this machine plays or drives; an owner's stand-in gets its owner's
        if (w) QueueTint(w, team);
        else { HSM_LOG("host: respawn of entity %u failed%s", e, slot ? "; retrying" : ""); if (slot) lostSlots_.insert(slot); }   // RecoverLostStandIns
    }

    // Owner sync: respawns wait here and go one per tick (about 60-120 ms each). A Duel round reset did them all in one
    // tick (two-player log 9: 410-470 ms). The match counts a queued fighter alive, but its old body is still the dead
    // one, so deaths, DeathReports and give-ups are ignored for it until its turn.
    bool RespawnQueued(uint8_t e) const { return std::find(respawnQueue_.begin(), respawnQueue_.end(), e) != respawnQueue_.end(); }

    // ------------------------------------------------------------------ crossbows (match/hsm_crossbow.h; experimental)
    // The Crossbows row: at the match start, a rematch and a round reset, PickCrossbowHolders draws which fighters spawn with one.
    // A fighter that falls and comes back mid-round keeps its draw. Everything waits on the game having the crossbow classes.
    void DrawCrossbows(const char* why) {
        xbowHolders_.clear();
        const uint8_t mode = match_.config().crossbows;
        if (!mode) return;
        if (!xbowChecked_) {
            xbowChecked_ = true;
            xbowUsable_ = adapter_.CrossbowAvailable(true);
            if (!xbowUsable_) HSM_LOG("%s", CrossbowMissingLine(match_.config().format));   // Crossbow TDM: it plays as Teams
        }
        if (!xbowUsable_) return;
        std::vector<uint8_t> fighters;
        for (const RosterMember& m : roster_.members()) {
            if (IsQueueFormat(match_.config().format) && match_.Benched(m.entity)) continue;   // Tournament, Pit Bridge Duels: the bench has no body to arm
            fighters.push_back(m.entity);
        }
        const std::vector<uint8_t> picked = PickCrossbowHoldersByRole(mode, fighters, roleOf_, NowMs() * 2654435761u + ++xbowDraws_);   // never the Knight or a Juggernaut
        xbowHolders_.insert(picked.begin(), picked.end());
        HSM_LOG("crossbow: %s: %zu of %zu fighter(s) get one (%s)", why, picked.size(), fighters.size(), CrossbowsName(mode));
    }

    // The crossbow goes into the hand once the new body has settled (its passport weapons attach a second or so after the spawn).
    void QueueCrossbow(UObject* w, uint8_t entity) {
        std::erase_if(xbowJobs_, [&](const XbowJob& j) { return j.entity == entity; });
        xbowJobs_.push_back({w, ObjectIndex(w), entity, NowMs() + 1500});
    }
    // One Crossbow: endless bolts for whoever holds the crossbow. Each machine keeps its own fighter's quiver (the reload
    // reads the quiver on the machine that plays the body); twice a second is plenty for a reload that takes seconds.
    void EndlessBoltsTick() {
        const uint32_t now = NowMs();
        if (!DueAt(now, endlessBoltsAt_)) return;
        endlessBoltsAt_ = now + 500;
        const Format f = IsHost() ? match_.config().format : Format(info_.format);
        const bool runs = IsHost() ? match_.phase() != MatchPhase::Idle : info_.phase != uint8_t(MatchPhase::Idle);
        if (!IsOneCrossbow(f) || !runs || !MatchLevel()) return;
        UObject* own = adapter_.PlayerWillie(0);
        if (!own) return;
        const bool alive = !adapter_.IsDead(own);
        const int added = alive ? adapter_.KeepQuiverFull(own) : -1;
        if (!EndlessBoltsFor(f, runs, alive, added >= 0) || added <= 0) return;
        if (++endlessBoltRefills_ <= 20) HSM_LOG("crossbow: One Crossbow: my quiver filled up (+%d bolts, refill %u)", added, endlessBoltRefills_);
    }
    void CrossbowTick() {
        if (xbowJobs_.empty()) return;
        const uint32_t now = NowMs();
        for (size_t i = 0; i < xbowJobs_.size();) {
            const XbowJob j = xbowJobs_[i];
            if (!DueAt(now, j.due)) { ++i; continue; }
            xbowJobs_.erase(xbowJobs_.begin() + long(i));
            if (adapter_.StillValid(j.w, j.index) && !adapter_.IsDead(j.w)) adapter_.GiveCrossbow(j.w);
        }
    }

    void RespawnAll() {
        ownRespawn_.Reset();
        respawnQueue_.clear();
        DrawCrossbows(match_.phase() == MatchPhase::Countdown || match_.phase() == MatchPhase::Idle ? "match start" : "rematch");
        respawnBatch_ = true; batchPlaced_.clear();
        for (const RosterMember& m : roster_.members()) {
            if (match_.Gone(m.entity)) continue;
            if (ProgressionOneLifeEliminated(m.entity)) BenchEntity(m.entity, "Progression One life");
            else if (IsQueueFormat(match_.config().format) && match_.Benched(m.entity)) BenchEntity(m.entity, "match start / rematch");
            else { RespawnEntity(m.entity); batchPlaced_.push_back(m.entity); }
        }
        respawnBatch_ = false;
        ClearBots();
        wave_ = 0;
    }

    void ClearBots() {
        for (auto& [e, ref] : bots_) {
            adapter_.DestroyFighter(ref.obj, ref.index);   // a bleeding one waits for its paint tasks out of sight
            Despawn dp; dp.entity = e; net_->Broadcast(kChanReliable, Encode(dp), true);
            director_.Forget(e); match_.RemoveFighter(e); kills_.Forget(e); kills_.ForgetAttacker(e); severs_.Forget(e); gore_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e);
        }
        bots_.clear();
        botSide_.clear();
        outLatch_.Clear();
        botWatch_.Clear(); botKillAt_.clear();
    }

    uint8_t FreeBotEntity() const {
        for (uint8_t e = kFirstBotEntity; e <= kLastBotEntity; ++e) if (!bots_.count(e)) return e;
        return 0;
    }

    // side: the stock fighter's own side in a career fight (session/hsm_career.h StockSideOf); the mod's wave bots are foes.
    void AnnounceBot(uint8_t e, UObject* w, StockSide side = StockSide::Foe) {
        bots_[e].Set(w);
        botSide_[e] = side;
        std::vector<uint8_t> bytes;
        const uint32_t id = adapter_.ExportPassportOf(w, bytes) ? StoreAndRelay(uint8_t(e - 1), std::move(bytes), 0) : 0;
        if (!id) HSM_LOG("host: bot %u has no passport for this spawn", unsigned(e));
        FVector at = adapter_.ActorLocation(w);
        botWatch_.Arm(e, at.z, NowMs());
        Spawn sp; sp.entity = e; sp.ownerSlot = 0xFF; sp.kind = EntityKind::Bot; sp.team = MatchTeamOf(side); sp.blobId = id; sp.life = lifeBook_.Bump(uint8_t(e));
        sp.x = float(at.x); sp.y = float(at.y); sp.z = float(at.z); sp.yaw = float(adapter_.ActorYaw(w));
        if (adapter_.IsZombieBody(w)) sp.flags |= kSpawnZombie;   // rev 38: the Abyss's own zombies, as built
        director_.MarkSpawned(sp);
        net_->Broadcast(kChanReliable, Encode(sp), true);
        match_.AddFighter({e, MatchTeamOf(side), false});
        infoDirty_ = true;
    }
    StockSide BotSide(uint8_t e) const { auto it = botSide_.find(e); return it == botSide_.end() ? StockSide::Foe : it->second; }

    // The shared Crypts (PR C): the host's director spawns the enemies; each living one nobody owns is adopted as a host bot, a foe
    // of every player. Nothing is purged here: a corpse the level placed, or an enemy that waits for a free bot entity, stays.
    bool CryptEnemiesHere() const { return adoptStock_ && IsHost() && SharedCryptsHere(); }
    void ScanCryptEnemy(UObject* w, int& adopted) {
        const bool dead = adapter_.IsDead(w);
        const uint8_t slot = FreeBotEntity();
        const crypt::EnemyVerdict v = crypt::EnemyVerdictOf(dead, slot != 0);
        const FVector at = adapter_.ActorLocation(w);
        const int32_t* teamInt = Field<int32_t>(w, "Team Int");
        if (v == crypt::EnemyVerdict::Adopt) {
            AnnounceBot(slot, w, StockSide::Foe); ++adopted;
            // It may fight a client far off the host's screen: its pose keeps ticking there (as a stand-in's does).
            const bool ticks = adapter_.AlwaysTickPose(w);
            HSM_LOG("crypt coop: enemy %s adopted as bot e%u at (%.0f, %.0f, %.0f): %s, Team Int %d (players are on 1), director list %d, %zu bot(s) now; "
                    "pose ticks off screen: %s",
                    ObjectName(w).c_str(), unsigned(slot), at.x, at.y, at.z, ObjectName(reinterpret_cast<UObject*>(ClassOf(w))).c_str(),
                    teamInt ? *teamInt : -1, game::cryptscoop::SpawnedWillies(), bots_.size(), ticks ? "yes" : "NO (mesh not read)");
            return;
        }
        if (stockLogLevel_ != currentLevel_) { stockLogLevel_ = currentLevel_; stockLogs_ = 0; }
        if (v == crypt::EnemyVerdict::Wait || stockLogs_ < 8) {
            if (v == crypt::EnemyVerdict::Wait && cryptEnemyWaitLogs_++ % 20) return;   // a waiting enemy is asked again every second
            ++stockLogs_;
            HSM_LOG("crypt coop: fighter %s at (%.0f, %.0f, %.0f) not adopted: %s (Team Int %d, %zu bot(s))", ObjectName(w).c_str(), at.x, at.y, at.z,
                    crypt::EnemyVerdictText(v), teamInt ? *teamInt : -1, bots_.size());
        }
    }

    // Scale fights (the Progression lobby's row, on by default; session/hsm_coop_foes.h): once the stock spawn of a career fight
    // has settled (its foes adopted as bots and steady for kScaleSettleMs), the host asks the level's own foe spawner for the
    // rest, one at a time through the spawn gap (crash family J), each confirmed by a new actor identity in the stock scan.
    static constexpr uint32_t kScaleSettleMs = 2000, kScaleConfirmMs = 4000;
    std::vector<ScaleFoeEntry> FoeEntries() const {
        std::vector<ScaleFoeEntry> out;
        out.reserve(bots_.size());
        for (const auto& [e, ref] : bots_)
            if (BotSide(e) != StockSide::Ally && adapter_.StillValid(ref.obj, ref.index)) out.push_back({e, ref});
        return out;
    }
    void ScaleFightsNotice(NoticeKind kind, int confirmed, int live, int players, const std::string& detail = std::string()) {
        const auto count = [](int n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); };
        std::string text;
        if (confirmed == live) text = count(confirmed, "opponent", "opponents") + " confirmed";
        else text = count(confirmed, "opponent entry", "opponent entries") + " confirmed; " + count(live, "opponent", "opponents") + " in the fight";
        text += " for " + std::to_string(players) + (players == 1 ? " player" : " players");
        if (!detail.empty()) text += ". " + detail;
        ui::Notify(notices::Plain(kind, "SCALE FIGHTS", text, "scale-fights"));
    }
    bool ReadScaleDraw(int64_t& won, int64_t& toWin, int64_t& amount) {
        return adapter_.GetCareerInt("Rounds Won", won) && adapter_.GetCareerInt("Rounds to WIn", toWin) &&
               adapter_.GetCareerInt("Combatants Amount", amount) && CoopDrawKnown(won, toWin, amount);
    }
    int ScaleFighters() {
        int players = 0;
        for (const RosterMember& m : roster_.members())
            if (!match_.Gone(m.entity) && !ProgressionOneLifeEliminated(m.entity)) ++players;
        return players;
    }
    bool CanHoldScaleWin() {
        if (match_.config().scaleFightsOff || roster_.size() < 2 || !openedAsHost_ || !saveGuard_.Blocking() ||
            !saveGuard_.CareerLoaded() || adapter_.FreeModeActive() || adapter_.CareerGameMode() != kArenaGameMode) return false;
        const int foes = int(scale_.seenEntries.size()), mode = adapter_.CareerCombatMode();
        return mode >= 0 && CoopFoesFor(true, mode, foes, ScaleFighters()) > foes;
    }
    // All foes can be out before the first scaling decision. Wait only for a funded draw,
    // and never move that deadline when a body is replaced. The settled count still decides.
    bool ScaleWinPending(uint32_t now) {
        if (scale_.done || scale_.settled || scale_.seenEntries.empty() || now - scale_.changedAt >= kScaleSettleMs) return false;
        if (scale_.holdWinUntil) return !DueAt(now, *scale_.holdWinUntil);
        int64_t won = -1, toWin = -1, amount = -1;
        if (!CanHoldScaleWin() || !ReadScaleDraw(won, toWin, amount)) return false;
        const int64_t keep = CoopStockRequired(int(won), int(toWin), int(scale_.seenEntries.size()), int(amount));
        if (adapter_.CareerArrayNum("Available Combatants") <= keep) return false;
        scale_.holdWinUntil = scale_.changedAt + kScaleSettleMs;
        return true;
    }
    void ScaleFightsTick(uint32_t now) {
        if (scale_.done || !IsHost()) return;
        // Recheck a held win at settlement and before each request. Leave outstanding requests to their confirmation timeout.
        if (scale_.holdWinUntil) {
            const bool deciding = scale_.settled ? !scale_.pendingAt : now - scale_.changedAt >= kScaleSettleMs;
            if (deciding && !CanHoldScaleWin()) { scale_.done = true; return; }
        } else if (adapter_.FreeModeActive()) return;
        const std::vector<ScaleFoeEntry> foeEntries = FoeEntries();
        const int foes = int(foeEntries.size());
        if (!scale_.settled) {                              // count the stock spawn by identity, not just count
            if (foeEntries != scale_.seenEntries) {
                scale_.seenEntries = foeEntries; scale_.changedAt = now;
                return;
            }
            if (foes == 0 || now - scale_.changedAt < kScaleSettleMs) return;
            scale_.settled = true;
            const int players = ScaleFighters(), mode = adapter_.CareerCombatMode();
            const bool on = !match_.config().scaleFightsOff;
            const int want = CoopFoesFor(on, mode, foes, players);
            int64_t won = -1, toWin = -1, amount = -1;
            const bool known = ReadScaleDraw(won, toWin, amount);
            const int left = known ? adapter_.CareerArrayNum("Available Combatants") : -1;
            const int roundsWon = known ? int(won) : -1, roundsToWin = known ? int(toWin) : -1, scheduled = known ? int(amount) : 0;
            const int requested = want - foes;
            const CoopExtrasStatus budget = CoopExtrasStatusOf(requested, left, roundsWon, roundsToWin, foes, scheduled);
            scale_.stock = foes; scale_.players = players;
            scale_.keep = CoopStockRequired(roundsWon, roundsToWin, foes, scheduled);
            scale_.extra = CoopExtrasAffordable(requested, left, roundsWon, roundsToWin, foes, scheduled);
            if (!on) {
                HSM_LOG("host: Scale fights off: the stock %d foe(s) for %d player(s)", foes, players);
                ScaleFightsNotice(NoticeKind::Info, foes, foes, players, "Scale fights is off.");
                scale_.done = true;
            } else if (want == foes) {
                HSM_LOG("host: Scale fights: the stock %d foe(s) for %d player(s) (combat mode %d): nothing to add", foes, players, mode);
                ScaleFightsNotice(NoticeKind::Info, foes, foes, players, "No extra opponent is needed.");
                scale_.done = true;
            } else if (budget == CoopExtrasStatus::Unreadable) {
                HSM_LOG("host: Scale fights: the career reserve could not be read; wanted %d foe(s), stock %d; no extra foe requested", want, foes);
                ScaleFightsNotice(NoticeKind::Warn, foes, foes, players, "The career reserve could not be read; no extra opponent was requested.");
                scale_.done = true;
            } else if (budget == CoopExtrasStatus::NoReserve) {
                HSM_LOG("host: Scale fights: no career reserve remains; wanted %d foe(s), stock %d; none added", want, foes);
                ScaleFightsNotice(NoticeKind::Warn, foes, foes, players, "No career reserve remains for another opponent.");
                scale_.done = true;
            } else if (budget == CoopExtrasStatus::ReservedForLaterRounds) {
                HSM_LOG("host: Scale fights: the career reserve is kept for the stock draw; wanted %d foe(s), stock %d; none added", want, foes);
                ScaleFightsNotice(NoticeKind::Warn, foes, foes, players, "The contest needs the remaining opponents.");
                scale_.done = true;
            } else {
                HSM_LOG("host: Scale fights: will try up to %d extra foe(s) on top of the stock %d for %d player(s) (combat mode %d; %d wanted, %d left to draw%s)",
                        scale_.extra, foes, players, mode, requested, left, scale_.extra < requested ? ", the rest kept for the stock draw" : "");
                ScaleFightsNotice(NoticeKind::Info, foes, foes, players, "Looking for " + std::to_string(scale_.extra) + " more.");
            }
            return;
        }
        if (scale_.pendingAt) {                                 // the last spawn: a new entry adopted yet?
            const std::vector<ScaleFoeEntry> added = AddedScaleEntries(scale_.pendingEntries, foeEntries);
            if (!added.empty()) {
                const int room = std::max(scale_.extra - scale_.spawned, 0);
                const int confirmed = std::min(int(added.size()), room);
                scale_.spawned += confirmed; scale_.pendingAt.reset(); scale_.pendingEntries.clear();
                HSM_LOG("host: Scale fights: %d new foe entr%s confirmed for request %d of %d (%d foe(s) in the fight; first entity e%u)",
                        confirmed, confirmed == 1 ? "y" : "ies", scale_.spawned, scale_.extra, foes, unsigned(added.front().entity));
                if (confirmed >= room || scale_.spawned >= scale_.extra) {
                    scale_.done = true;
                    ScaleFightsNotice(NoticeKind::Done, std::max(scale_.stock + scale_.spawned, foes), foes, scale_.players);
                } else {
                    ScaleFightsNotice(NoticeKind::Info, scale_.stock + scale_.spawned, foes, scale_.players,
                                      "Looking for " + std::to_string(scale_.extra - scale_.spawned) + " more.");
                }
            } else if (now - *scale_.pendingAt > kScaleConfirmMs) {
                const int left = adapter_.CareerArrayNum("Available Combatants");
                const char* reason = left == 0 ? "the career reserve ran out" : left < 0 ? "the career reserve could not be read" : "the spawner produced no new opponent identity";
                HSM_LOG("host: Scale fights: extra foe %d of %d was not confirmed: %s (%d foe(s) in the fight); no more this fight", scale_.spawned + 1, scale_.extra,
                        reason, foes);
                ScaleFightsNotice(NoticeKind::Warn, scale_.stock + scale_.spawned, foes, scale_.players,
                                  "No new opponent arrived; scaling stopped.");
                scale_.pendingAt.reset(); scale_.pendingEntries.clear(); scale_.done = true;
            }
            return;
        }
        if (!spawnPace_.Ready(now)) return;
        if (foes >= kMaxCoopFoes) {
            HSM_LOG("host: Scale fights: %d foe(s) already in the fight; the opponent cap is reached, no more added", foes);
            ScaleFightsNotice(NoticeKind::Done, foes, foes, scale_.players, "The opponent cap is reached.");
            scale_.done = true;
            return;
        }
        if (foes >= scale_.stock + scale_.extra) {
            HSM_LOG("host: Scale fights: the confirmed target is reached with %d foe(s); no more added", foes);
            ScaleFightsNotice(NoticeKind::Done, foes, foes, scale_.players, "The confirmed target is reached.");
            scale_.done = true;
            return;
        }
        const int left = adapter_.CareerArrayNum("Available Combatants");
        if (left == 0) {
            HSM_LOG("host: Scale fights: the career has nobody left to draw; %d of %d extra foe(s) confirmed", scale_.spawned, scale_.extra);
            ScaleFightsNotice(NoticeKind::Warn, scale_.stock + scale_.spawned, foes, scale_.players, "No career reserve remains for another opponent.");
            scale_.done = true;
            return;
        }
        if (left < 0) {
            HSM_LOG("host: Scale fights: the career reserve could not be read before extra foe %d of %d; no more this fight", scale_.spawned + 1, scale_.extra);
            ScaleFightsNotice(NoticeKind::Warn, scale_.stock + scale_.spawned, foes, scale_.players, "The career reserve could not be read; scaling stopped.");
            scale_.done = true;
            return;
        }
        if (left <= scale_.keep) {
            HSM_LOG("host: Scale fights: keeping the remaining %d opponent(s) for the stock draw", left);
            ScaleFightsNotice(NoticeKind::Warn, scale_.stock + scale_.spawned, foes, scale_.players, "The contest needs the remaining opponents.");
            scale_.done = true;
            return;
        }
        UObject* own = localFighter_ ? adapter_.PlayerWillie(0) : nullptr;
        const FVector away = own ? adapter_.ActorLocation(own) : coopStart_ ? coopStart_->at : FVector{};
        scale_.pendingEntries = foeEntries;
        if (!adapter_.SpawnCareerFoe(away)) {
            HSM_LOG("host: Scale fights: no usable foe spawner accepted extra foe %d of %d; %d foe(s) confirmed, none added", scale_.spawned + 1, scale_.extra,
                    scale_.stock + scale_.spawned);
            scale_.pendingEntries.clear();
            ScaleFightsNotice(NoticeKind::Warn, scale_.stock + scale_.spawned, foes, scale_.players, "The level could not bring another opponent.");
            scale_.done = true;
            return;
        }
        spawnPace_.Note(now);
        scale_.pendingAt = now;
    }

    // Only the current Cellar script's own barrel can win. The regular stock scan already checked the actor classes.
    bool BarrelDown(const std::vector<UObject*>& actors, bool& found) {
        if (!OwnBarrelTravel() || !lastGameMode_ || ObjectAt(lastGameModeIndex_) != lastGameMode_ ||
            adapter_.World() != lastGameMode_) return false;
        UObject* level = OuterOf(lastGameMode_);
        if (!level) return false;
        UObject* script = nullptr;
        for (UObject* o : actors) {
            if (OuterOf(o) != level || !SameNameAscii(ObjectName(reinterpret_cast<UObject*>(ClassOf(o))), game::Adapter::kCellarScriptClass) ||
                game::Adapter::BeingDestroyed(o)) continue;
            if (script) return false;
            script = o;
        }
        if (!script) return false;
        FProperty* ref = FindProperty(ClassOf(script), "Boss Barrel");
        if (!ref || PropertyType(ref) != "ObjectProperty" || PropertySize(ref) != int32_t(sizeof(UObject*))) return false;
        UObject** boss = Field<UObject*>(script, "Boss Barrel");
        if (!boss || !*boss || std::find(actors.begin(), actors.end(), *boss) == actors.end()) return false;
        UObject* b = *boss;
        if (OuterOf(b) != level || !SameNameAscii(ObjectName(reinterpret_cast<UObject*>(ClassOf(b))), game::Adapter::kCellarBarrelClass) ||
            game::Adapter::BeingDestroyed(b)) return false;
        if (bossBarrel_.obj && bossBarrel_.obj != b && ObjectAt(bossBarrel_.index) == bossBarrel_.obj &&
            !IsGarbage(bossBarrel_.obj) && !game::Adapter::BeingDestroyed(bossBarrel_.obj)) return false;
        bossBarrel_.Set(b);
        FProperty* hp = FindProperty(ClassOf(b), "Health");
        if (!hp || PropertyType(hp) != "DoubleProperty" || PropertySize(hp) != int32_t(sizeof(double))) return false;
        const double* health = Field<double>(b, "Health");
        found = health && std::isfinite(*health);
        return found && *health <= 0;
    }

    void EmptyFightTick(uint32_t now) {
        if (emptyFightScans_ >= kEmptyFightEnd || !adoptStock_ || wavesEnabled_ || match_.config().format != Format::PlayersVsBots) return;
        const bool sawFoe = std::any_of(bots_.begin(), bots_.end(), [&](const auto& bot) {
            return BotSide(bot.first) != StockSide::Ally && adapter_.StillValid(bot.second.obj, bot.second.index);
        });
        const EmptyFightStep step = EmptyFightScan(emptyFightScans_, sawFoe);
        if (step == EmptyFightStep::Wait) return;
        const MapInfo* map = FindMap(currentLevel_);
        if (!map || !map->arena || !map->pick || adapter_.FreeModeActive() || adapter_.CareerGameMode() != kArenaGameMode) return;
        const int mode = adapter_.CareerCombatMode();
        if (mode < 0 || mode == kRetributionCombatMode || mode == kTourneyCombatMode) return;
        if (step == EmptyFightStep::Explain) {
            ServerSay("No opponent appeared. To concede and return to the Tavern, everyone still standing must hold G.");
            return;
        }
        // A promoted guest can keep the arena, but its local career has a different opponent list.
        if (!openedAsHost_ || !saveGuard_.Blocking() || !saveGuard_.CareerLoaded()) return;
        if (!bots_.empty() || !FreeBotEntity() || !spawnPace_.Ready(now)) return;
        UObject* own = localFighter_ ? adapter_.PlayerWillie(0) : nullptr;
        if (!own || adapter_.IsDead(own)) return;
        int64_t amount = -1, won = -1, toWin = -1;
        if (!adapter_.GetCareerInt("Combatants Amount", amount) || !adapter_.GetCareerInt("Rounds Won", won) ||
            !adapter_.GetCareerInt("Rounds to WIn", toWin) ||
            !RetryEmptyDuel(mode, amount, won, toWin, adapter_.CareerArrayNum("Spawned Combatants"), adapter_.CareerArrayNum("Available Combatants"))) return;
        const bool asked = adapter_.SpawnCareerFoe(adapter_.ActorLocation(own));
        if (asked) spawnPace_.Note(now);
        HSM_LOG("host: empty Progression Duel: one stock spawn retry %s", asked ? "requested" : "unavailable");
    }

    // Stock NPCs: adopted as synced bots in players-vs-bots / Progression, removed otherwise.
    void ScanStockWillies(const std::vector<UObject*>& fighters) {
        int purged = 0, seen = 0, adopted = 0;
        const bool cryptEnemies = CryptEnemiesHere();
        for (UObject* w : fighters) {
            if (EntityOf(w)) continue;
            ++seen;
            if (cryptEnemies) { ScanCryptEnemy(w, adopted); continue; }
            // The Abyss's own spawner is held shut in a session (AbyssTick), so what it spawned before that goes too: its
            // enemies are the host's waves, or a career's souls (AbyssSoulsTick), alone (adopting them kept the level's tier-sized pack on the host, over the cap).
            uint8_t e = adoptStock_ && !adapter_.IsDead(w) ? FreeBotEntity() : 0;
            if (e) {
                // A career fight keeps the stock sides: the hired mercenary on the players' side, Carnage's everyone-for-himself.
                const int32_t* teamInt = Field<int32_t>(w, "Team Int");
                const int combatMode = adapter_.CareerCombatMode();
                const StockSide side = StockSideOf(!adapter_.FreeModeActive(), teamInt ? *teamInt : -1, combatMode);
                AnnounceBot(e, w, side); ++adopted;
                FVector at = adapter_.ActorLocation(w);
                HSM_LOG("host: stock fighter adopted as bot entity %u at (%.0f, %.0f, %.0f): Team Int %d, combat mode %d, %s", e, at.x, at.y, at.z,
                        teamInt ? *teamInt : -1, combatMode, side == StockSide::Ally ? "an ally" : side == StockSide::FreeForAll ? "on its own (Carnage)" : "a foe");
            }
            else {
                // #2141 (computer fighters in a duel): what the host found that no player or bot owns, before it goes.
                if (stockLogLevel_ != currentLevel_) { stockLogLevel_ = currentLevel_; stockLogs_ = 0; }
                if (stockLogs_ < 8) {
                    ++stockLogs_;
                    const FVector at = adapter_.ActorLocation(w);
                    const int32_t* teamInt = Field<int32_t>(w, "Team Int");
                    HSM_LOG("host: stock fighter %s at (%.0f, %.0f, %.0f) is no player's: Team Int %d, %s, %s, match format %u phase %u%s",
                            ObjectName(reinterpret_cast<UObject*>(ClassOf(w))).c_str(), at.x, at.y, at.z, teamInt ? *teamInt : -1,
                            adapter_.IsDead(w) ? "dead" : "alive", adapter_.IsZombieBody(w) ? "a zombie" : "not a zombie",
                            unsigned(match_.config().format), unsigned(info_.phase), stockLogs_ == 8 ? "; no more are listed on this level" : "");
                }
                adapter_.DestroyFighter(w, ObjectIndex(w)); ++purged;
            }
        }
        if (cryptEnemies) { if (adopted) HSM_LOG("crypt coop: %d enemy/enemies adopted this scan (%zu bot(s))", adopted, bots_.size()); return; }
        if (seen && (adopted || purged)) HSM_LOG("host: stock scan: %d stock fighter(s) seen, %d adopted, %d purged (adopt %s)", seen, adopted, purged, adoptStock_ ? "on" : "off");
        if (purged) HSM_LOG("host: removed %d unsynced stock fighter(s)", purged);
    }

    // The bot watchdog (match/hsm_bot_watchdog.h, bot_watchdog=1, #2413). A wave ends only when every bot is dead, and nothing else
    // ended a bot that spawned before its floor tile existed (it fell for ever), or that got wedged somewhere. Once a second, in
    // a fought wave: a bot far under its spawn height, or standing still for a long time with no living player near, dies by the
    // normal death path (the match scores it as a death with no killer); a wave where nothing spawned or died for five minutes
    // loses its bots the same way. A bot the death did not take off the match within kBotKillGraceMs is removed outright.
    static constexpr uint32_t kBotKillGraceMs = 3000;
    void BotWatchdogTick(uint32_t now) {
        if (!cfg_.botWatchdog || !DueAt(now, nextBotWatch_)) return;
        nextBotWatch_ = now + kScanIntervalMs;
        const MatchPhase ph = match_.phase();
        if (ph != MatchPhase::Live && ph != MatchPhase::SuddenDeath) { waveProgressAt_ = now; return; }
        // A bot told to die and still on the match's books after the grace period: gone.
        std::vector<uint8_t> overdue;
        for (auto it = botKillAt_.begin(); it != botKillAt_.end();) {
            if (!bots_.count(it->first) || !match_.Alive(it->first)) { it = botKillAt_.erase(it); continue; }
            if (uint32_t(now - it->second) >= kBotKillGraceMs) overdue.push_back(it->first);
            ++it;
        }
        for (uint8_t e : overdue) { HSM_LOG("host: watchdog: bot %u was still alive %u ms after its kill; removed", unsigned(e), unsigned(kBotKillGraceMs)); RemoveBot(e); }
        std::vector<FVector> players;
        for (const RosterMember& m : roster_.members())
            if (match_.Alive(m.entity) && !RespawnQueued(m.entity))
                if (UObject* w = EntityActor(m.entity)) players.push_back(adapter_.ActorLocation(w));
        int alive = 0;
        std::vector<std::pair<uint8_t, BotVerdict>> doomed;
        for (auto& [e, ref] : bots_) {
            if (!match_.Alive(e)) continue;
            ++alive;
            if (botKillAt_.count(e) || !adapter_.StillValid(ref.obj, ref.index) || adapter_.IsDead(ref.obj)) continue;
            FVector p;
            if (!adapter_.BoneLocation(ref.obj, "pelvis", p)) p = adapter_.ActorLocation(ref.obj);
            double nearest = -1;
            for (const FVector& q : players) {
                const double d = std::sqrt((q.x - p.x) * (q.x - p.x) + (q.y - p.y) * (q.y - p.y) + (q.z - p.z) * (q.z - p.z));
                if (nearest < 0 || d < nearest) nearest = d;
            }
            BotVerdict v = botWatch_.Observe(e, p.x, p.y, p.z, nearest, now);
            if (v == BotVerdict::Ok) {
                bool gaveUp = false;
                GetBool(ref.obj, "Give Up", gaveUp);
                if (botWatch_.OutBelow(e, p.z, gaveUp, now)) v = BotVerdict::GaveUpBelow;
            }
            if (v != BotVerdict::Ok) doomed.push_back({e, v});
        }
        for (const auto& [e, v] : doomed)
            KillWatchedBot(e, v == BotVerdict::BelowFloor ? "fell below the floor"
                              : v == BotVerdict::GaveUpBelow ? "fell out (gave up below the floor)" : "stood still too long", now);
        const uint32_t sig = uint32_t(match_.botsLeft()) * 64u + uint32_t(alive);   // a spawn or a death changes it
        if (alive == 0 || sig != waveSig_) { waveSig_ = sig; waveProgressAt_ = now; return; }
        if (!WaveStalled(waveProgressAt_, now, alive)) return;
        HSM_LOG("host: watchdog: wave %d had no spawn or death for %u s with %d bot(s) alive; killing them", match_.wave() + 1, unsigned(BotWatchLimits{}.waveStallMs / 1000), alive);
        waveProgressAt_ = now;
        std::vector<uint8_t> rest;
        for (auto& [e, ref] : bots_) if (match_.Alive(e) && !botKillAt_.count(e)) rest.push_back(e);
        for (uint8_t e : rest) KillWatchedBot(e, "was left over from a stalled wave", now);
    }
    // Host: the stock Event Lose Match ran on a wave bot (the Pit's pit and the other lose volumes; #3370). The stock
    // event only sets Give Up (a zombie gets no flag the mod reads), so BotWatchdogTick's OutBelow rule takes it from
    // here. The height logged says how deep the volume is, for the rule's 3 m.
    void NoteBotLoseMatch(UObject* w, bool atEnemyCount = false) {
        if (!IsHost()) return;
        uint8_t e = 0;
        for (auto& [b, ref] : bots_)
            if (ref.obj == w && adapter_.StillValid(w, ref.index)) { e = b; break; }
        if (!e) return;
        if (!atEnemyCount) botWatch_.NoteLoseMatch(e);
        bool downed = false;
        GetBool(w, "Downed", downed);
        // Death can set DED and enter Lose Match before the next census. The event alone proves nothing.
        if (progression_ && !barrelTravel_ && match_.phase() == MatchPhase::Live && match_.Alive(e) && !outLatch_.Out(e)) {
            bool yielded = false;
            GetBool(w, "Give Up", yielded);
            if (outLatch_.Note(e, downed || yielded || adapter_.IsDead(w)))
                HSM_LOG("host: recorded bot %u out before the next career census at %s", unsigned(e), atEnemyCount ? "Call Minus Enemy" : "Event Lose Match");
        }
        if (atEnemyCount || botLoseLogged_ >= 20) return;
        ++botLoseLogged_;
        FVector p;
        if (!adapter_.BoneLocation(w, "pelvis", p)) p = adapter_.ActorLocation(w);
        double spawnZ = 0;
        if (botWatch_.SpawnZ(e, spawnZ)) HSM_LOG("host: bot %u ran Event Lose Match at %.0f cm from its spawn height (downed %d)", unsigned(e), p.z - spawnZ, int(downed));
        else HSM_LOG("host: bot %u ran Event Lose Match at z %.0f (downed %d)", unsigned(e), p.z, int(downed));
    }
    void KillWatchedBot(uint8_t e, const char* why, uint32_t now) {
        auto it = bots_.find(e);
        if (it == bots_.end() || !adapter_.StillValid(it->second.obj, it->second.index)) return;
        const FVector at = adapter_.ActorLocation(it->second.obj);
        HSM_LOG("host: watchdog: bot %u %s at (%.0f, %.0f, %.0f); killed", unsigned(e), why, at.x, at.y, at.z);
        botKillAt_[e] = now;
        adapter_.TriggerDeath(it->second.obj);
    }

    // The match decides how many bots and of which rank; entities of dead bots are reclaimed when none are free.
    void SpawnWaveBots(int count, int rank) {
        int spawned = 0;
        if (match_.config().format == Format::Zombies) HSM_LOG("host: wave of %d zombie(s) at Abyss Tier %d", count, rank);
        for (int i = 0; i < count; ++i) {
            uint8_t e = FreeBotEntity();
            if (!e) for (auto& [b, ref] : bots_) if (!match_.Alive(b)) { e = b; break; }
            if (!e) break;
            if (bots_.count(e)) RemoveBot(e);
            double yaw = 0;
            FVector at = SidePoint(kBotTeam, e, yaw);
            UObject* bot = match_.config().format == Format::Zombies ? adapter_.SpawnAbyssNpc(at, rank) : nullptr;
            if (!bot) bot = adapter_.SpawnBot(rank, at, yaw, 2, match_.config().format == Format::Zombies);   // off the Abyss: the generator's zombie (#1349)
            if (!bot) break;
            AnnounceBot(e, bot); ++spawned;
        }
        if (spawned < count) { match_.SpawnFailed(count - spawned); HSM_LOG("host: spawned %d of %d bots", spawned, count); }
    }

    // The Abyss of a career (public #6029; session/hsm_abyss.h): the host brings the level's own souls in, one at a time. Live
    // only: the match start clears every bot, and a soul brought in before it would be off the level's list and lost.
    bool CareerAbyss() const { return progression_ && IsHost() && InAbyss(); }
    void AbyssSoulsTick(uint32_t now) {
        const int left = abyss_.SoulsLeft();
        if (left < 0) {
            if (!abyssUnread_) { abyssUnread_ = true; HSM_LOG("abyss: the level's list of souls could not be read; none can be brought in"); }
            return;
        }
        int alive = 0;
        for (const auto& [e, ref] : bots_) alive += match_.Alive(e) && !outLatch_.Out(e);
        if (!SoulDue(left, alive, abyssTried_, now - abyssLastAt_) || !spawnPace_.Ready(now)) return;
        const uint8_t e = FreeBotEntity();
        if (!e) return;                                   // a corpse's entity is free again within seconds
        sidesValid_ = false;                              // a ring round where the host stands now
        double yaw = 0;
        const FVector at = SidePoint(kBotTeam, e, yaw);
        abyssLastAt_ = now; abyssTried_ = true;          // one that could not be made waits the same gap
        UObject* soul = adapter_.SpawnAbyssNpc(at, 0);    // in a career the passport is the soul's own; the tier is not read
        if (!soul) { HSM_LOG("abyss: a soul could not be brought in (%d left on the level's list)", left); return; }
        spawnPace_.Note(now);
        ++abyssCame_;
        AnnounceBot(e, soul);
        HSM_LOG("abyss: soul %d brought in as bot entity %u at (%.0f, %.0f, %.0f); %d still to come", abyssCame_, unsigned(e), at.x, at.y, at.z, abyss_.SoulsLeft());
    }

    void RemoveBot(uint8_t e) {
        auto it = bots_.find(e);
        if (it == bots_.end()) return;
        if (CryptEnemiesHere()) {   // out of the director's list first, or its cap of living enemies would stay full
            const int out = game::cryptscoop::ForgetEnemy(it->second.obj);
            const std::string name = adapter_.StillValid(it->second.obj, it->second.index) ? ObjectName(it->second.obj) : "<gone>";
            HSM_LOG("crypt coop: enemy %s (bot e%u) removed (%d director list entr%s dropped)", name.c_str(), unsigned(e), out, out == 1 ? "y" : "ies");
        }
        adapter_.DestroyFighter(it->second.obj, it->second.index);   // its armour and weapons too (DestroyActor left them)
        looted_.erase(e);
        Despawn dp; dp.entity = e; net_->Broadcast(kChanReliable, Encode(dp), true);
        director_.Forget(e); match_.RemoveFighter(e); kills_.Forget(e); kills_.ForgetAttacker(e); severs_.Forget(e); gore_.Forget(e); claims_.Forget(e); fx_.Forget(e); equip_.Forget(e); grabs_.Forget(e); props_.ForgetEntity(e);
        bots_.erase(it);
        botSide_.erase(e);
        outLatch_.Forget(e);
        botWatch_.Forget(e); botKillAt_.erase(e);
        infoDirty_ = true;
    }

    // Host: the kit of a slot that brought none out of the gather (no run, a late join, nothing read): a new random character
    // of the tier, as the runs start (crypts_random_character), else the fresh run's blank peasant. Kept per slot for the
    // battle, so a re-deal brings back the same one.
    std::vector<uint8_t> CryptsFreshKit(const MatchConfig& cfg, uint8_t slot) {
        std::vector<uint8_t>& k = freshKits_[slot];
        if (k.empty() && cfg_.cryptsRandomCharacter) k = game::RandomPassportBlob(adapter_, cfg.tier, cfg.weapons);
        if (k.empty() && !adapter_.BlankCryptsKit(k)) k.clear();
        return k;
    }

    std::vector<uint8_t> AllSlots() const {
        std::vector<uint8_t> s;
        for (const RosterMember& m : roster_.members()) s.push_back(m.slot);
        return s;
    }

    // Generated gear (RegearFor): Each rolls a fresh loadout per slot, Shared one loadout for all of them. StoreAndRelay
    // makes it the slot's blob for its next Spawn; the chunks precede that Spawn on the reliable channel.
    void RegearSlots(const MatchConfig& cfg, const std::vector<uint8_t>& slots, Regear mode, const char* why) {
        if (mode == Regear::None || slots.empty()) return;
        if (IsCrypts(cfg)) {                             // Crypts (#3199): each player's gathered kit; none brought: a fresh one (CryptsFreshKit)
            int kits = 0, fresh = 0;
            for (uint8_t slot : slots) {
                std::vector<uint8_t> blob;
                const bool gathered = gatherKits_.count(slot) && !gatherKits_[slot].empty();
                const bool brought = !gathered && coopRun_ && entryKits_.count(slot) && !entryKits_[slot].empty();
                if (gathered) { blob = gatherKits_[slot]; ++kits; }
                else if (brought) { blob = entryKits_[slot]; ++kits; }
                else if (coopRun_) {                     // Co-op Crypts: no character brought (a first run, or it did not come in time): the game's blank peasant
                    if (!adapter_.BlankCryptsKit(blob)) { HSM_LOG("crypts co-op: no blank peasant for slot %u; it keeps its loadout", slot); continue; }
                    HSM_LOG("crypts co-op: slot %u brought no crypt character; dealt the blank peasant", slot);
                    ++fresh;
                } else {
                    blob = CryptsFreshKit(cfg, slot);
                    if (blob.empty()) { HSM_LOG("crypts: no kit for slot %u and no fresh one; it keeps its loadout", slot); continue; }
                    ++fresh;
                }
                HSM_LOG("crypts: entity %u fights in %s (%zu bytes)", unsigned(Roster::EntityForSlot(slot)),
                        gathered ? "its gathered kit" : brought ? "its own crypt character" : coopRun_ ? "peasant clothes"
                                 : cfg_.cryptsRandomCharacter ? "a new random character" : "peasant clothes", blob.size());
                Dealt(slot, StoreAndRelay(slot, std::move(blob), 0));
            }
            HSM_LOG("host: %s: %d gathered kit(s), %d fresh one(s)", why, kits, fresh);
            return;
        }
        const double t0 = game::SteadyNowMs();
        const bool byRole = HasRoles(cfg.format);        // Riot, Juggernaut: every slot rolls at its role's tier and weapons; a Mirror role shares one roll
        const bool swords = ScenarioBlossfechten(cfg);   // Blossfechten: every roll holds a sword, a role's and a Chaos draw's too
        int ahead = 0;
        auto next = [&](const MatchConfig& c) {          // one made ahead in the gap if there is one (for this tier and weapons only), else made now
            if (c.gear == Gear::HostKit) return ownLoadout_[0];   // #777: the host's own upload, for everyone (empty: the host has none)
            std::vector<uint8_t> b = gearPool_.Take(c.tier, c.weapons);
            if (!b.empty()) { ++ahead; return b; }
            return game::RandomPassportBlob(adapter_, c.tier, c.weapons);
        };
        std::map<std::pair<uint8_t, uint8_t>, std::vector<uint8_t>> shared;   // by (tier, weapons): the identical-gear slots' roll
        int generated = 0, stored = 0, kept = 0;
        const bool keep = !byRole && KeepsKit(cfg);      // the Loadouts row: Keep for the bracket (#2112)
        for (uint8_t slot : slots) {
            MatchConfig sc = cfg;
            if (byRole) { const FighterRole r = RoleSpec(RoleIdOf(Roster::EntityForSlot(slot)), cfg); sc.tier = r.tier; sc.gear = r.gear; sc.weapons = r.weapons; }
            if (IsChaos(cfg.format)) {                       // the deal's weapon type for this fighter
                sc.weapons = ChaosWeapons(roleSeed_, roleRematch_, Roster::EntityForSlot(slot));
                HSM_LOG("host: chaos: entity %u gets %s gear with %s", unsigned(Roster::EntityForSlot(slot)), TierName(sc.tier), WeaponMaskName(sc.weapons).c_str());
            }
            if (swords) sc.weapons = SwordsOnly(sc.weapons);
            const bool share = byRole ? sc.gear == Gear::Mirror : mode == Regear::Shared;
            std::vector<uint8_t> blob;
            if (share) {
                auto [it, fresh] = shared.try_emplace({sc.tier, sc.weapons});
                if (fresh) { it->second = next(sc); generated += it->second.empty() ? 0 : 1; }
                blob = it->second;
            } else if (keep) {
                bool reused = false;
                blob = keptKits_.For(Roster::EntityForSlot(slot), [&] { return next(sc); }, reused);
                if (reused && !blob.empty()) {
                    ++kept;
                    HSM_LOG("host: entity %u keeps its tournament loadout (Loadouts: Keep for the bracket)", unsigned(Roster::EntityForSlot(slot)));
                    Dealt(slot, StoreAndRelay(slot, std::move(blob), 0)); ++stored;
                    continue;
                }
            } else blob = next(sc);
            if (blob.empty()) { HSM_LOG("host: no generated gear for slot %u; it keeps its loadout", slot); continue; }
            if (!share) {
                ++generated;
                HSM_LOG("host: entity %u respawns with a new tier-%u loadout", unsigned(Roster::EntityForSlot(slot)), sc.tier);
            }
            Dealt(slot, StoreAndRelay(slot, std::move(blob), 0)); ++stored;
            if (slot == 0 && sc.gear != Gear::HostKit) NewGearNotice(sc.tier);
        }
        if (!byRole && mode == Regear::Shared && stored) {
            mirrorBlob_ = shared.begin()->second;
            if (cfg.gear == Gear::HostKit) HSM_LOG("host: %s: everyone in the host's loadout (%zu bytes, %d slot(s))", why, mirrorBlob_.size(), stored);
            else if (match_.round()) HSM_LOG("host: round %d: new loadout for everyone (tier %u)", match_.round(), cfg.tier);
            else HSM_LOG("host: %s: new loadout for everyone (tier %u)", why, cfg.tier);
        }
        HSM_LOG("host: %d loadout(s) generated in %.1f ms (%s; %d made ahead; %d kept for the bracket)", generated, game::SteadyNowMs() - t0, why, ahead, kept);
    }

    // Owner sync, before the match starts: its generated start loadouts, made one at a time while the players' fighters
    // come in. Made at the start they stalled that frame along with everyone's respawn (two-player log 9: 208 ms of a
    // 456 ms frame); RegearSlots takes them from the pool. Any not made by then are made there, as before.
    void MakeStartGearAhead(uint32_t now) {
        if (now < nextGearAhead_) return;
        const MatchConfig cfg = StartConfig();
        const size_t want = StartLoadoutsAhead(cfg, roster_.size());
        if (!want || !gearPool_.Wants(cfg.tier, cfg.weapons, want)) return;
        std::vector<uint8_t> blob = game::RandomPassportBlob(adapter_, cfg.tier, cfg.weapons);
        nextGearAhead_ = now + (blob.empty() ? 1000 : 250);
        if (blob.empty()) return;
        gearPool_.Put(cfg.tier, cfg.weapons, std::move(blob));
        HSM_LOG("host: start loadout %zu of %zu made ahead (tier %u)", gearPool_.size(), want, unsigned(cfg.tier));
    }

    // The coming respawns' generated loadouts, made one at a time while nobody fights: each stalls the frame about
    // 110 ms, and made together at the round reset they stalled it 230-260 ms just as the round began (test 13).
    // The first waits a second into the gap (not on the deciding blow), the next a quarter second after it.
    void MakeGearAhead(uint32_t now) {
        const uint8_t tier = match_.config().tier;
        const WeaponMask weapons = match_.config().weapons;
        const size_t want = match_.LoadoutsAhead();
        if (!want) { nextGearAhead_ = now + 1000; return; }
        if (now < nextGearAhead_ || !gearPool_.Wants(tier, weapons, want)) return;
        std::vector<uint8_t> blob = game::RandomPassportBlob(adapter_, tier, weapons);
        nextGearAhead_ = now + (blob.empty() ? 1000 : 250);
        if (blob.empty()) return;
        gearPool_.Put(tier, weapons, std::move(blob));
        HSM_LOG("host: loadout %zu of %zu made ahead (tier %u)", gearPool_.size(), want, unsigned(tier));
    }

    // A fighter joining a running match takes its generated gear: the current shared loadout, or a fresh one.
    void JoinerGear(uint8_t slot) {
        const MatchConfig& c = match_.config();
        if (IsCrypts(c)) { RegearSlots(c, {slot}, Regear::Each, "join"); return; }   // its gathered kit (a rejoin), else a fresh one (CryptsFreshKit)
        if (RegearFor(c, RespawnCause::Rematch) == Regear::Shared && !mirrorBlob_.empty()) {
            Dealt(slot, StoreAndRelay(slot, mirrorBlob_, 0));
            HSM_LOG("host: entity %u joins with the match's shared loadout", unsigned(Roster::EntityForSlot(slot)));
        } else RegearSlots(c, {slot}, IsBotFormat(c.format) ? JoinRegearFor(c) : RegearFor(c, RespawnCause::Individual), "join");
    }
    void Dealt(uint8_t slot, uint32_t id) { if (id && slot < dealtBlob_.size()) dealtBlob_[slot] = id; }

    // Before a player's body is built in a running match: the slot's loadout is the match's deal, or it gets one
    // (NeedsDealtGear). A player who left and came back, or who loaded the level after the start, uploaded their own
    // loadout again and it became the slot's: pre49 built them from it (report 2JP4Nyb2Hm: three lives in their own
    // Free Mode kit in a generated-gear match).
    void MatchGearFor(uint8_t slot) {
        const uint8_t e = Roster::EntityForSlot(slot);
        const bool in = match_.Has(e);
        const uint32_t cur = director_.BlobFor(slot), dealt = slot < dealtBlob_.size() ? dealtBlob_[slot] : 0;
        if (!NeedsDealtGear(match_.config(), match_.phase(), in, cur, dealt)) return;
        if (in) HSM_LOG("host: entity %u is in the match, but its loadout %08x is not the one the match dealt (%08x): its own upload came in since; dealing again",
                        unsigned(e), cur, dealt);
        JoinerGear(slot);
        if (in && director_.BlobFor(slot) == cur) HSM_LOG("host: entity %u: nothing to deal now (it keeps loadout %08x until the next deal)", unsigned(e), cur);
    }

    uint16_t PingOfSlot(uint8_t slot) {
        if (!net_ || slot == 0) return 0;
        for (const auto& [peer, p] : peers_) if (p.slot == slot) return uint16_t(std::min<uint32_t>(net_->RoundTripMs(peer), 65535u));
        return 0;
    }

    void BroadcastInfo(uint32_t now) {
        infoDirty_ = false; rolesDirty_ = false; nextInfo_ = now + kInfoIntervalMs;
        MatchInfo m;
        const MatchConfig& c = match_.config();
        m.format = uint8_t(c.format); m.teams = c.teams; m.scoreLimit = c.scoreLimit; m.timeLimitS = c.timeLimitS; m.respawnDelayS = c.respawnDelayS;
        m.friendlyFire = c.friendlyFire; m.phase = uint8_t(match_.phase()); m.timeLeftMs = match_.TimeLeftMs(now);
        m.winner = int16_t(match_.winner());
        m.gear = uint8_t(c.gear); m.tier = c.tier;
        m.freeCam = 1;                                   // rev 36: the dead may fly a free camera; always on since 0.9.0, the byte is written as on
        m.crossbows = c.crossbows;                       // rev 36: the Crossbows row
        m.forceStrength = ForcesBuild(cfg_.forceStrength, match_.phase() != MatchPhase::Idle ? match_.config() : StartConfig()) ? 1 : 0;    // rev 34: every machine builds its players the way the host does
        m.round = uint16_t(match_.round()); m.roundGapLeftMs = match_.RoundGapLeftMs(now); m.roundWinner = match_.roundWinner();
        m.damagePct = SessionDamage();
        m.teamKit = uint8_t(c.teamKit);
        if (IsTag(c.format) && tag_.active()) { m.tagIt = tag_.it(); m.fuseLeftMs = uint16_t(std::min<uint32_t>(tag_.FuseLeftMs(now), kFuseMaxS * 1000u)); }   // Wave 3: "it" and its fuse
        if (IsRoulette(c.format) && roulette_.active()) m.tagIt = roulette_.holder();   // Roulette: who holds the crossbow (no fuse)
        if (IsOneCrossbow(c.format) && HeadStartLeftMs(now) && !xbowHolders_.empty()) {   // One Crossbow's Head start: the holder and its wait
            m.tagIt = *xbowHolders_.begin();
            m.fuseLeftMs = uint16_t(std::min<uint32_t>(HeadStartLeftMs(now), kFuseMaxS * 1000u));
        }
        if (IsHideSeek(c.format) && hideSeek_.active()) {   // Hide and Seek: the Hide time left rides in the fuse (which needs an entity: a seeker), the round's clock in the time left
            m.tagIt = hideSeek_.FirstSeeker();
            m.fuseLeftMs = m.tagIt ? uint16_t(std::min<uint32_t>(hideSeek_.HideLeftMs(now), kFuseMaxS * 1000u)) : uint16_t(0);
            m.timeLeftMs = hideSeek_.RoundLeftMs(now);
        }
        m.physics = game::OwnPhysics();   // rev 31: the host's Gore Rate, Bone Snapping and Dead Weight Scale; rev 44: and Weapon Weight Scale
        {   // the two weights are the lobby's rows, not the host's own sliders
            const std::array<float, kPinnedPhysics> w = HostWeights();
            if (w[kPinnedBoneSnapping] >= 0.f) m.physics[kPinnedBoneSnapping] = w[kPinnedBoneSnapping];
            m.physics[kPinnedDeadWeight] = w[kPinnedDeadWeight];
            m.physics[kPinnedWeaponWeight] = w[kPinnedWeaponWeight];
        }
        m.waveBreakS = c.waveBreakS; m.clearGroundMin = ClearGroundWireMin(c.clearGroundS); m.clearCount = clearCount_;
        m.syncMode = uint8_t(nextSync_);   // rev 29: the mode the next map runs
        if (IsBotFormat(c.format)) {                     // the break between waves in the Duel gap's fields (InWaveBreak)
            m.roundGapLeftMs = match_.BreakLeftMs(now);
            m.roundWinner = uint8_t(std::min<size_t>(match_.SkipVotes(), 255));
        }
        if (c.format == Format::Tournament && match_.bracket().valid()) {   // rev 37: the bracket, and the pairing's rounds
            m.queueOrder = match_.bracket().seeds(); m.bracketWinners = match_.bracket().GameWinners();
            Bracket::Game g;
            if (match_.bracket().Current(g)) { m.fightWinsA = uint8_t(std::min(match_.PairingWins(g.a), 3)); m.fightWinsB = uint8_t(std::min(match_.PairingWins(g.b), 3)); }
        } else if (c.format == Format::PitBridgeDuel) { m.queueOrder = match_.queue().order(); m.streak = match_.queue().streak(); }   // rev 37: the queue
        for (const auto& [key, score] : match_.scores()) if (m.scores.size() < kMaxWillies) m.scores.push_back({int16_t(key), int16_t(score)});
        for (const RosterMember& r : roster_.members()) {
            const bool back = !BodyAllowed(bench_, r.entity, travelSeq_);   // rev 49: back in the lobby, shown so and not as dead
            m.fighters.push_back({r.entity, match_.TeamOf(r.entity), int16_t(match_.Kills(r.entity)), int16_t(match_.Deaths(r.entity)), r.name,
                                  PingOfSlot(r.slot), match_.Alive(r.entity) && !back, DownInRound(r.entity), ScoreId(r.entity), RoleIdOf(r.entity), back});
        }
        for (auto& [e, ref] : bots_)
            if (m.fighters.size() < kMaxWillies)
                m.fighters.push_back({e, match_.TeamOf(e), int16_t(match_.Kills(e)), int16_t(match_.Deaths(e)), BotSide(e) == StockSide::Ally ? "Ally" : "Bot", 0,
                                      match_.Alive(e), outLatch_.Out(e)});   // down: out of the fight (gave up or downed)
        net_->Broadcast(kChanReliable, Encode(m), true);
        info_ = std::move(m); infoAt_ = now;
        banner_.Observe(ShownInfo(), MyEntity(), now);
    }

    // ------------------------------------------------------------------ match (both)
    uint8_t MyEntity() const { return IsHost() ? HostEntity() : world_.myEntity(); }
    void PushFeed(const Kill& k) {
        feed_.push_back({NowMs(), MakeFeedRow(ShownInfo(), k, MyEntity())});
        while (feed_.size() > kFeedRows) feed_.pop_front();
    }
    // This machine's fighter comes back in generated gear.
    void NewGearNotice(uint8_t tier) { banner_.NewGear(tier, NowMs()); }

    // The team kit (match/hsm_team_kit.h). A fighter with a team is put in its colours on this machine's own copy: right
    // after a spawn (the armour attaches over the first moments: a short burst of tries), whenever its gear changes (the
    // equip, armour-on and pickup paths call RetintEntity; the poll below catches whatever they miss), on every machine.
    // The tint sits on the material instances, so a re-equipped piece (the game's own colours) needs it put back.
    TeamKit KitNow() const {
        const MatchConfig& c = match_.config();
        return IsHost() ? EffectiveKit(c.format, c.teamKit) : EffectiveKit(Format(info_.format), TeamKit(std::min<uint8_t>(info_.teamKit, uint8_t(kTeamKitCount - 1))));
    }
    void QueueTint(UObject* w, int8_t team) {
        team = KitTeamFor(IsHost() ? match_.config().format : Format(info_.format), team);   // Infection: the infected go dark green, the survivors stay as they are
        if (team == kNoTeam || !w) return;
        for (Tint& t : tints_)
            if (t.actor.obj == w) { t.team = team; t.tries = kTintTries; t.next = NowMs() + kTintRetryMs; t.logged = false; t.fallback = false; return; }   // a new spawn of the same body
        Tint t; t.actor.Set(w); t.team = team; t.next = NowMs() + kTintRetryMs; t.tries = kTintTries;
        tints_.push_back(t);
    }
    // Gear changed on an entity's fighter (here or a stand-in): put the kit back at the next tick, without waiting for the poll.
    void RetintEntity(uint8_t entity) {
        UObject* w = OwnedActorOf(entity);
        if (!w) w = standIns_.ActorOf(entity);
        if (!w) return;
        for (Tint& t : tints_) if (t.actor.obj == w) { t.dirty = true; t.next = 0; }
    }
    std::string TintLabel(UObject* w) {
        uint8_t e = OwnedEntityOf(w);
        if (!e) e = standIns_.EntityOf(w);
        return e ? "e" + std::to_string(e) : ObjectName(w);
    }

    // Every kTintRetryMs per fighter: the kit is applied when the gear's signature changed, a hook asked, or the spawn burst
    // is not over and nothing was found yet. The burst is short (kTintTries x 0.5 s) because a change of gear is caught by
    // the signature and the hooks; it stays for materials that are not loaded when the first piece attaches.
    void TintTick() {
        uint32_t now = NowMs();
        for (Tint& t : tints_) {
            if (now < t.next) continue;
            t.next = now + kTintRetryMs;
            if (!adapter_.StillValid(t.actor.obj, t.actor.index)) { t.gone = true; continue; }
            const TeamKit kit = KitNow();
            if (kit == TeamKit::Off) {
                if (!t.logged) { t.logged = true; HSM_LOG("tint: %s team %d kit Off (nothing tinted)", TintLabel(t.actor.obj).c_str(), int(t.team)); }
                continue;
            }
            const uint64_t sig = adapter_.GearSignature(t.actor.obj);
            if (sig == t.sig && !t.dirty && t.tries <= 0 && t.kit == kit) continue;
            const game::KitTally k = adapter_.TintKit(t.actor.obj, t.team, kit);
            t.sig = sig; t.dirty = false; t.kit = kit;
            if (t.tries > 0) t.tries = k.total() > 0 ? 0 : t.tries - 1;
            if (!t.logged && (k.total() > 0 || t.tries <= 0)) {
                t.logged = true;
                HSM_LOG("tint: %s team %d kit %s (armour %d, cloth %d, shield %d, grip %d parameters; skipped blade %d)", TintLabel(t.actor.obj).c_str(),
                        int(t.team), TeamKitName(kit), k.plate, k.cloth, k.shield, k.grip, k.skippedBlade);
            }
            if (k.total() == 0 && t.tries <= 0 && !t.fallback && kit == TeamKit::Full) {   // TintKit found nothing: the fabric tint it replaced
                t.fallback = true;
                const Rgba c = TeamColor(t.team);
                HSM_LOG("tint: %s: the kit found no parameters; fabric fallback tinted %d piece(s)", TintLabel(t.actor.obj).c_str(), adapter_.TintArmor(t.actor.obj, c.r, c.g, c.b));
            }
        }
        std::erase_if(tints_, [](const Tint& t) { return t.gone; });
    }

    HudScene BuildHud() {
        if (!localFighter_ || !MatchLevel() || info_.phase == uint8_t(MatchPhase::Idle)) return {};
        uint32_t now = NowMs();
        UObject* own = adapter_.PlayerWillie(0);
        bool dead = own && adapter_.IsDead(own);
        if (dead && !ownDiedAt_) ownDiedAt_ = now;
        if (!dead && !ownDeadPending_) ownDiedAt_ = 0;
        LocalHud l;
        l.me = MyEntity();
        l.host = hostHasFighter_ ? Roster::EntityForSlot(kHostSlot) : uint8_t(0);   // no HOST badge when the host has no fighter
        l.infoAtMs = infoAt_;            // MatchInfo comes once a second; the scene runs its clocks on between
        l.dead = ownDiedAt_ != 0; l.diedAtMs = ownDiedAt_;
        l.tab = ui::HudTabHeld() && !game::fetchlink::KeysHeld();
        l.oneFight = oneFight_;
        if (const MapInfo* map = FindMap(currentLevel_)) l.map = map->display;
        l.banner = banner_.shot();
        l.feed.assign(feed_.begin(), feed_.end());
        l.giveUp = giveUp_.progress();
        l.giveUpWait = giveUpWait_;
        l.watching = spectating_; l.flying = camState_.free();
        l.hidden = photoOn_.load();
        l.rouletteOneIn = rouletteView_.OneIn(); l.rouletteLoaded = rouletteView_.loaded;
        return BuildHudScene(ShownInfo(), l, now);
    }
    // The match as this screen draws it. HIDE PLAYER NAMES: a copy with every other player's name replaced (the name tags, the
    // scoreboard, the kill feed and the banners are all built from it); else info_ itself.
    const MatchInfo& ShownInfo() const {
        if (!cfg_.hideNames) return info_;
        shownInfo_ = HideNamesIn(info_, MyEntity());
        return shownInfo_;
    }

    // Name tags: the other living fighters whose heads we can place. The HUD projects and draws them; empty when off.
    std::vector<NameTagSrc> NameTags(const HudScene& hud) {
        std::vector<NameTagSrc> out;
        if (!cfg_.nameTags || !hud.visible || !MatchLevel()) return out;
        const uint8_t me = MyEntity();
        const uint32_t now = NowMs();
        const bool ruleOff = steamMode() && lobby_.NameTagsOff();   // the host's Name tags row (public #4852)
        int myTeam = kNoTeam;
        if (ruleOff) for (const FighterEntry& f : info_.fighters) if (f.entity == me) myTeam = f.team;
        tagSight_.Begin(now);
        FVector eye; int eyeKnown = -1;   // the camera, asked for once a frame and only when a trace is due
        std::vector<UObject*> ownGear;   // both traces in this pass can ignore the same local body and equipment
        for (const FighterEntry& f : info_.fighters) {
            if (f.entity == me || !f.alive || f.name.empty() || out.size() >= kMaxWillies) continue;
            if (NameTagHidden(Format(info_.format), f.role)) continue;   // Hide and Seek: a hider's tag would give its place away
            if (NameTagRuleHides(ruleOff, Format(info_.format), myTeam, f.team)) continue;   // the host turned every tag off
            UObject* actor = IsHost() ? EntityActor(f.entity) : ClientActor(f.entity);
            FVector head;
            if (!actor || !adapter_.BoneLocation(actor, "head", head)) continue;
            if (tagSight_.Due(f.entity)) {
                if (eyeKnown < 0) eyeKnown = adapter_.CameraLocation(eye) ? 1 : 0;
                // Our own body and the target's, with their weapons and armour, must not hide the tag. No camera: shown.
                bool clear = true;
                if (eyeKnown) {
                    std::vector<UObject*> skip = adapter_.CarriedActors(actor);
                    if (ownGear.empty()) {
                        if (UObject* own = adapter_.PlayerWillie(0)) {
                            ownGear = adapter_.CarriedActors(own);
                            ownGear.push_back(own);
                        }
                    }
                    skip.reserve(skip.size() + 1 + ownGear.size());
                    skip.push_back(actor);
                    skip.insert(skip.end(), ownGear.begin(), ownGear.end());
                    clear = adapter_.LineClear(eye, {head.x, head.y, head.z + 10.0}, skip);
                }
                tagSight_.Report(f.entity, clear);
                CountTagTrace(now);
            }
            NameTagSrc t;
            const std::string shown = DisplayNameOfEntity(cfg_.hideNames, me, f.entity, f.name);
            t.name = voice_.Talking(f.entity, now) ? "> " + shown : shown;   // talking (proximity voice)
            if (cfg_.classTags && f.entity <= kMaxWillies && !classTags_[f.entity].empty()) t.name += "\n" + classTags_[f.entity];
            t.wx = head.x; t.wy = head.y; t.wz = head.z + 25.0; t.team = f.team; t.alive = f.alive; t.it = info_.tagIt == f.entity;
            t.seen = tagSight_.Seen(f.entity);
            out.push_back(std::move(t));
        }
        return out;
    }

    // A fighter's name for the logs and the /net panel: the roster's, else MatchInfo's.
    std::string RosterNameOf(uint8_t entity) const {
        for (const RosterMember& m : roster_.members())
            if (m.entity == entity && !m.name.empty()) return DisplayNameOfEntity(cfg_.hideNames, MyEntity(), entity, m.name);
        return NameOf(ShownInfo(), entity);
    }

    // ------------------------------------------------------------------ voice chat (gameplay/voice.h, voice/hsm_voice.h)
    // 0.7.1: voice is each player's own setting (voice + voice_reach: Off / Proximity / Everyone; voice_cut), the host's
    // too, and the host relays every client's voice whatever its own setting. Each player's microphone (push to talk by
    // default, open, or off), device and volume are their own as well. A client sends its chunks to the host, which
    // relays each one to the machines that may hear it (near the speaker, everyone living, or dead with the dead); the
    // chunk's flags carry the speaker's reach and whether it keeps talking when cut off. A listener hears a speaker at
    // the narrower of the two reaches (PairReach). A fighter below voice_cutoff of full consciousness, knocked out or
    // dead is cut off from the living, unless its own voice_cut=0: by its own machine, by the host and by each
    // listener. With the mesh on, voice still goes through the host. A role=server host relays only: it records and
    // plays nothing.
    voice::Reach MyReach() const { return cfg_.voice ? cfg_.voiceReach : voice::Reach::Off; }
    bool VoiceOn() const { return net_ && MyReach() != voice::Reach::Off; }
    static voice::Reach FlagsReach(uint8_t flags) { return (flags & kVoiceEveryone) ? voice::Reach::Everyone : voice::Reach::Proximity; }
    voice::Range VoiceRange() const { return {cfg_.voiceNearM * 100.f, cfg_.voiceFarM * 100.f}; }

    // Alive: in the match list, not marked dead there or (when known) by its vitals. Not listed (waiting, spectating):
    // counts as dead, so it hears the dead and the living, and talks only to the dead.
    bool VoiceAlive(uint8_t e) const {
        if (e == 0 || e >= voice::kMaxSpeakers) return false;
        for (const FighterEntry& f : info_.fighters)
            if (f.entity == e) return f.alive && !(voiceState_[e].vitalsAt && voiceState_[e].dead);
        return false;
    }
    // Conscious enough to talk. Nothing known yet: an owner-sync fighter waits for its first vitals; with host sync a
    // client trusts the host's relay (the host reads the real bodies).
    bool VoiceAwake(uint8_t e) const {
        if (e == 0 || e >= voice::kMaxSpeakers) return false;
        const VoiceState& s = voiceState_[e];
        if (!s.vitalsAt) return false;
        return s.gate.ok();
    }
    void VoiceVitals(const VitalsMsg& v) {
        if (v.entity == 0 || v.entity > kMaxWillies) return;
        const bool dead = (v.flags & 1) != 0;
        if (dead) {
            // Vitals are authoritative for an owner-sync replica; the stand-in may not have copied DED yet, so pass the
            // confirmed network edge explicitly. The adapter filters this to the two stock looping breath/gurgle cues.
            UObject* const actor = IsHost() ? EntityActor(v.entity) : ClientActor(v.entity);
            if (actor) adapter_.SilenceDeathAudio(actor, true);
        }
        // The last fighter slot and bots have stock voice audio too. Only chat indexes the speaker array.
        if (v.entity >= voice::kMaxSpeakers) return;
        VoiceState& s = voiceState_[v.entity];
        s.vitalsAt = std::max(NowMs(), 1u);
        s.dead = dead;
        const bool was = s.gate.ok();
        s.gate.Update(v.consciousness, (v.flags & 5) != 0, cfg_.voiceCutoff);   // dead or knocked out: cut off
        if (s.gate.ok() != was && voiceCutLogs_ < 200) {
            ++voiceCutLogs_;
            HSM_LOG("voice: entity %u %s (consciousness %.1f, full %.1f%s)", unsigned(v.entity), s.gate.ok() ? "may talk again" : "cut off",
                    double(v.consciousness), double(s.gate.peak()), s.dead ? ", dead" : (v.flags & 4) ? ", knocked out" : "");
        }
    }
    void VoiceForget(uint8_t e) {
        if (e == 0 || e >= voice::kMaxSpeakers) return;
        voice_.Forget(e);
        voiceState_[e] = VoiceState{};
    }
    bool VoiceHead(uint8_t e, FVector& out) {
        UObject* a = IsHost() ? EntityActor(e) : ClientActor(e);
        return a && adapter_.BoneLocation(a, "head", out);
    }
    // The game window in front, nobody typing and Fetch's menu shut: push to talk may read its key.
    // The mod's own keys (push to talk, the build cards): only with the game window in front, not while typing.
    static bool GameKeysAllowed() {
        DWORD pid = 0;
        if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
        return pid == GetCurrentProcessId() && !ui::Typing() && !game::fetchlink::KeysHeld();
    }
    game::VoiceSettings VoiceSettingsFromConfig() const {
        game::VoiceSettings s;
        s.mic = cfg_.voiceMic; s.levelDb = cfg_.voiceLevelDb; s.key = cfg_.voiceKey; s.volume = cfg_.voiceVolume; s.device = cfg_.voiceDevice;
        return s;
    }
    bool VoiceMeterWanted(uint32_t now) const { return voiceMeterUntil_ && int32_t(voiceMeterUntil_ - now) > 0; }

    // No session: a menu's microphone meter and HEAR MYSELF still record; nothing is sent.
    void VoiceIdleTick() {
        const uint32_t now = NowMs();
        if (!voiceConfigured_) { voiceConfigured_ = true; voice_.Configure(VoiceSettingsFromConfig()); }
        const bool meter = VoiceMeterWanted(now);
        if (!meter && !voice_.Recording()) { if (voice_.Monitor()) voice_.SetMonitor(false); return; }
        if (meter && !steam::Ready() && !voiceSteamTried_) { voiceSteamTried_ = true; steam::Init(); }
        voice_.Capture(false, GameKeysAllowed(), meter, now, voiceOut_);
        if (!meter) { voice_.Stop(); voice_.SetMonitor(false); }
    }

    // Each frame, after the host or client tick.
    void VoiceTick() {
        if (!net_ || !localFighter_) return;   // role=server: VoiceRelay only, nothing recorded or played
        const uint32_t now = NowMs();
        const bool on = VoiceOn();
        if (!voiceConfigured_) { voiceConfigured_ = true; voice_.Configure(VoiceSettingsFromConfig()); }
        if ((on || VoiceMeterWanted(now)) && !steam::Ready() && !voiceSteamTried_) {   // Steam records the default microphone and decodes
            voiceSteamTried_ = true;
            if (!steam::Init()) HSM_LOG("voice: Steam is not running here; the microphone is recorded by the mod, Steam-compressed voices cannot be played");
        }
        const uint8_t me = MyEntity();
        if (on && now >= voiceVitalsAt_) {   // 10 Hz: my own fighter's consciousness, read here
            voiceVitalsAt_ = now + 100;
            if (me)
                if (UObject* own = adapter_.PlayerWillie(0)) { VitalsMsg v; if (adapter_.ReadVitals(own, me, v)) { v.entity = me; VoiceVitals(v); } }
        }
        // The dead talk (to the dead); the living only while conscious enough (or whatever, with voice_cut=0).
        // In the Progression Tavern nobody has a fighter to be cut off: anyone with voice on may talk (#4858).
        const bool mayTalk = on && me && InFightLevel() && (progressionHub_ || !VoiceAlive(me) || VoiceAwake(me) || !cfg_.voiceCut);
        voice_.Capture(mayTalk, GameKeysAllowed(), VoiceMeterWanted(now), now, voiceOut_);
        for (size_t i = 0; i < voiceOut_.chunks.size(); ++i) {
            if (voiceOut_.chunks[i].size() > kMaxVoiceBytes) { ++voiceDrops_.big; continue; }   // a long hitch: dropped, never cut
            VoiceMsg m; m.entity = me; m.seq = ++voiceSeq_;
            m.flags = uint8_t(((i == 0 && voiceOut_.spurt) ? kVoiceSpurt : 0) | (voiceOut_.adpcm ? kVoiceAdpcm : 0) |
                                  (MyReach() == voice::Reach::Everyone ? kVoiceEveryone : 0) | (cfg_.voiceCut ? 0 : kVoiceNoCut));
            m.data = std::move(voiceOut_.chunks[i]);
            const std::vector<uint8_t> bytes = Encode(m);
            if (IsHost()) VoiceRelay(m, bytes);
            else if (hostPeer_) net_->Send(hostPeer_, kChanUnreliable, bytes, false);
        }
        if (on) VoiceGains(now);
    }

    // Host: a client's chunk, for its own fighter only and at most VoiceRate, then on to whoever may hear it.
    void VoiceFromClient(const NetEvent& ev, const Peer& peer) {
        VoiceMsg m;
        if (!Decode(ev.data.data(), ev.data.size(), m)) { ++voiceDrops_.off; return; }
        if (m.entity != Roster::EntityForSlot(peer.slot) || m.entity >= voice::kMaxSpeakers) { ++voiceDrops_.sender; return; }
        if (!voiceState_[m.entity].rate.Allow(m.data.size(), NowMs())) { ++voiceDrops_.rate; return; }
        VoiceRelay(m, ev.data);
    }

    // Host: one chunk of speaker m.entity (a client's or the host's own) to every machine that may hear it, and to the
    // host's own player, by the speaker's own reach (its Voice flags). Proximity: a living listener gets it only within
    // voice_far_m (and a margin); a dead one wherever it is. Everyone: every living listener. Each listener's machine
    // then applies its own reach too.
    void VoiceRelay(const VoiceMsg& m, const std::vector<uint8_t>& bytes) {
        const uint8_t from = m.entity;
        const voice::Reach reach = FlagsReach(m.flags);
        const bool alive = VoiceAlive(from), awake = VoiceAwake(from) || (m.flags & kVoiceNoCut);
        if (alive && !awake && !progressionHub_) { ++voiceDrops_.cut; return; }
        FVector at{};
        const bool placed = reach == voice::Reach::Proximity && !progressionHub_ && VoiceHead(from, at);
        for (const auto& [peerId, p] : peers_) {
            const uint8_t e = Roster::EntityForSlot(p.slot);
            if (e == from) continue;
            const bool listenerAlive = VoiceAlive(e);
            const voice::Hear h = voice::AudibleWhere(progressionHub_, reach, alive, awake, listenerAlive);   // the Tavern: all flat
            if (h == voice::Hear::None) { ++voiceDrops_.deaf; continue; }
            float dist = -1.f;
            FVector to{};
            if (placed && h == voice::Hear::Spatial && listenerAlive && VoiceHead(e, to)) {
                const double dx = at.x - to.x, dy = at.y - to.y, dz = at.z - to.z;
                dist = float(std::sqrt(dx * dx + dy * dy + dz * dz));
            }
            if (!voice::RelayVoice(h, dist, listenerAlive, VoiceRange())) { ++voiceDrops_.distant; continue; }
            net_->Send(peerId, kChanUnreliable, bytes, false);
            ++voiceRelayed_;
        }
        if (localFighter_ && from != HostEntity()) VoiceIn(m);
    }

    // A chunk this machine may play: checked again as this machine sees the speaker and itself, then decoded.
    void VoiceIn(const VoiceMsg& m) {
        if (!localFighter_ || !VoiceOn()) { ++voiceDrops_.off; return; }
        const uint8_t me = MyEntity();
        if (m.entity == 0 || m.entity > kMaxFighters || m.entity == me) { ++voiceDrops_.sender; return; }
        if (!IsHost() && !voiceState_[m.entity].rate.Allow(m.data.size(), NowMs())) { ++voiceDrops_.rate; return; }
        VoiceState& st = voiceState_[m.entity];
        st.reach = FlagsReach(m.flags); st.noCut = (m.flags & kVoiceNoCut) != 0;
        const bool alive = VoiceAlive(m.entity);
        const voice::Hear h = voice::AudibleWhere(progressionHub_, voice::PairReach(st.reach, MyReach()), alive, VoiceAwake(m.entity) || st.noCut, VoiceAlive(me));
        if (h == voice::Hear::None) { ++(alive ? voiceDrops_.cut : voiceDrops_.deaf); return; }
        voice_.Receive(m.entity, m.seq, (m.flags & kVoiceAdpcm) != 0, m.data.data(), m.data.size(), NowMs());
    }

    // This player's own mute and volume for a speaker, by name (kept while the game runs).
    // By the same name the menu's SetPlayerListen keyed it under (RealNameOfSlot), so a rejoin keeps the setting.
    voice::Listen ListenFor(uint8_t entity) const {
        if (listen_.empty() || entity < 1 || entity > kMaxFighters) return {};
        const auto it = listen_.find(RealNameOfSlot(uint8_t(entity - 1)));
        return it == listen_.end() ? voice::Listen{} : it->second;
    }

    // Each frame: every speaker heard in the last second gets its left/right gain from this machine's camera (the
    // living hear the living by distance and side, or all at full volume under Everyone; the dead hear the dead at full
    // volume; a cut-off speaker goes silent), times this player's own volume for that speaker (0 when muted).
    void VoiceGains(uint32_t now) {
        FVector eye{};
        bool haveEye = adapter_.CameraLocation(eye);
        if (!haveEye) if (UObject* own = adapter_.PlayerWillie(0)) haveEye = adapter_.BoneLocation(own, "head", eye);
        float yaw = 0, pitch = 0;
        adapter_.ControlRotation(0, yaw, pitch);
        const uint8_t me = MyEntity();
        const bool meAlive = VoiceAlive(me);
        for (uint8_t e = 1; e <= kMaxFighters; ++e) {
            if (e == me || !voice_.Talking(e, now, 1000)) continue;
            voice::Gains g{0.f, 0.f};
            switch (voice::AudibleWhere(progressionHub_, voice::PairReach(voiceState_[e].reach, MyReach()), VoiceAlive(e), VoiceAwake(e) || voiceState_[e].noCut, meAlive)) {
                case voice::Hear::Flat: g = {1.f, 1.f}; break;
                case voice::Hear::Spatial: {
                    FVector at{};
                    if (!VoiceHead(e, at)) break;                    // not placed here: silent, as if out of range
                    if (!haveEye) { g = {1.f, 1.f}; break; }        // no camera: heard, unplaced
                    g = voice::Spatialize({float(eye.x), float(eye.y), float(eye.z)}, yaw, {float(at.x), float(at.y), float(at.z)}, VoiceRange());
                    break;
                }
                case voice::Hear::None: break;
            }
            const float mine = voice::ListenGain(ListenFor(e));
            g.left *= mine; g.right *= mine;
            voice_.SetGains(e, g);
        }
    }

    // With the health line, when anything happened: what was sent, heard, relayed and dropped, and why.
    void VoiceHealth() {
        const game::Voice::Stats s = voice_.TakeStats();
        const VoiceDrops d = voiceDrops_;
        voiceDrops_ = VoiceDrops{};
        const uint32_t relayed = voiceRelayed_;
        voiceRelayed_ = 0;
        const uint32_t dropped = d.cut + d.distant + d.deaf + d.rate + d.sender + d.big + d.off + s.late + s.badChunks;
        if (!s.sent && !s.received && !relayed && !dropped && !s.recording) return;
        std::string full;
        for (const FighterEntry& f : info_.fighters) {
            if (f.entity == 0 || f.entity >= voice::kMaxSpeakers || !voiceState_[f.entity].vitalsAt) continue;
            char b[48];
            std::snprintf(b, sizeof b, " e%u=%.0f%s", unsigned(f.entity), double(voiceState_[f.entity].gate.peak()), voiceState_[f.entity].gate.ok() ? "" : "(cut)");
            full += b;
        }
        HSM_LOG("voice: %s, mic %s (%s, %s), sent %u chunks %.1f KB (gate open %u ms), heard %u chunks %.1f KB, relayed %u; dropped: cut off %u, "
                "out of range %u, not for this listener %u, rate %u, wrong sender %u, too big %u, voice off %u, late %u, undecodable %u; "
                "mixer dropped %llu samples; output %s; full consciousness%s",
                voice::ReachIni(MyReach()), s.recording ? "on" : "off", voice::MicIni(cfg_.voiceMic), s.adpcm ? "own recording" : "Steam",
                s.sent, s.sentBytes / 1024.0, s.gateOpenMs, s.received, s.receivedBytes / 1024.0, relayed,
                d.cut, d.distant, d.deaf, d.rate, d.sender, d.big, d.off, s.late, s.badChunks, (unsigned long long)s.mixerDropped,
                s.device ? "open" : "closed", full.empty() ? " unknown" : full.c_str());
    }

    // One log line, after the first second of name tag traces: the cost of the wall test.
    void CountTagTrace(uint32_t now) {
        if (tagTraceLogged_) return;
        if (!tagTraces_) tagTraceSince_ = now;
        ++tagTraces_;
        if (now - tagTraceSince_ < 1000) return;
        tagTraceLogged_ = true;
        HSM_LOG("tags: wall test does %.1f traces/s for %zu fighter(s) (at most %d a frame, %u ms apart per fighter)",
                tagTraces_ * 1000.0 / double(now - tagTraceSince_), tagSight_.Tracked(), kOcclusionPerFrame, kOcclusionIntervalMs);
    }

    // F: follow <-> free camera. Entering the flight takes the camera as it is now and works out the box it may fly in: the
    // level's spawn points and wherever the camera and the fighter watched are, 10 m round (shared/match/hsm_freecam.h;
    // the level's kill-Z is not read, the floor is 3 m under the lowest of those points). Leaving always works.
    bool ToggleFreeCam(UObject* followed) {
        freecam::Pose cur;
        if (!camState_.free()) {
            if (!camState_.allowed()) { HSM_LOG("spectate: free camera toggle ignored (free camera is off for this match)"); return false; }
            if (!game::CameraPose(cur)) { HSM_LOG("spectate: free camera toggle ignored (no camera placed to fly from)"); return false; }
            std::vector<freecam::Vec3> pts;
            for (const FVector& v : adapter_.SpawnCandidates()) pts.push_back({v.x, v.y, v.z});
            pts.push_back(cur.pos);
            if (followed) { const FVector l = adapter_.ActorLocation(followed); pts.push_back({l.x, l.y, l.z}); }
            freeBounds_ = freecam::MakeBounds(pts.data(), pts.size());
            if (freeBounds_.valid && freeBoundsLevel_ != currentLevel_) {   // once a match (a level load)
                freeBoundsLevel_ = currentLevel_;
                HSM_LOG("spectate: free camera bounds [%.0f,%.0f,%.0f] [%.0f,%.0f,%.0f] from %zu point(s)", freeBounds_.min.x, freeBounds_.min.y,
                        freeBounds_.min.z, freeBounds_.max.x, freeBounds_.max.y, freeBounds_.max.z, pts.size());
            }
        }
        if (!camState_.Toggle(cur, freeBounds_)) { HSM_LOG("spectate: free camera toggle ignored (the flight box is not usable)"); return false; }
        if (camState_.free()) {
            // Nothing else in the spectate path asserts the game's input mode, so a UI flow that left the cursor unlocked
            // (the chat, a menu) would stick for the whole flight (#634): game-only input, the mouse locked, as the game's.
            adapter_.CloseGameScreens("the free camera");
            adapter_.RestoreGameInput();
            HSM_LOG("spectate: free camera on (game input restored)");
        } else {
            HSM_LOG("spectate: free camera off");
        }
        return true;
    }

    // The dead player's own input to our camera: F toggles follow / free, the mouse turns the view (orbit or free), the
    // wheel zooms, W A S D / Space / Ctrl / Shift fly. Off while typing, in the pause menu and with another window in
    // front, as the arrows are. True when the mode changed this frame.
    bool SpectateCameraInput(UObject* followed, float dt) {
        const bool wasFree = camState_.free();
        camState_.SetAllowed(true);                      // always on since 0.9.0: no row turns it off, and an older host's 0 in MatchInfo.freeCam is ignored
        const bool ours = GameWindowInput();
        auto down =[&](int vk) { return ours && (GetAsyncKeyState(vk) & 0x8000) != 0; };
        bool changed = false;
        const bool f = down('F');
        if (f && !spectateFDown_ && spectating_) changed = ToggleFreeCam(followed);
        spectateFDown_ = f;
        if (wasFree && !camState_.free() && !changed) { HSM_LOG("spectate: free camera off (the host turned it off)"); changed = true; }
        // The mouse: read from the controller; if that cannot be, the look axes the hook swallowed.
        double dx = spectateLookX_, dy = spectateLookY_, wheel = 0;
        spectateLookX_ = spectateLookY_ = 0;
        if (ours) {
            game::MouseDelta m;
            if (game::ReadMouse(adapter_, m)) {
                if (m.dx != 0 || m.dy != 0) { dx = m.dx; dy = m.dy; }   // a zero read keeps what the hook swallowed
                wheel = m.wheel;
            }
            // The controller reads no movement: if the input mode was left UI-only (a chat, a menu) it never will. Not
            // typing and no pause menu (ours), so put game input back, at most once a second.
            const uint32_t nowMs = NowMs();
            if (m.dx == 0 && m.dy == 0 && nowMs - spectateInputAt_ >= 1000) {
                spectateInputAt_ = nowMs;
                adapter_.CloseGameScreens("spectate");
                adapter_.RestoreGameInput();
                if (++spectateInputRestores_ <= 3) HSM_LOG("spectate: the controller read no mouse movement; game input re-asserted");
            }
            camState_.Mouse(dx, dy);
            camState_.Wheel(wheel);
        }
        if (camState_.free()) {
            freecam::FreeInput in;
            in.fwd = double(down('W')) - double(down('S'));
            in.right = double(down('D')) - double(down('A'));
            in.up = double(down(VK_SPACE)) - double(down(VK_CONTROL));
            camState_.Fly(in, down(VK_SHIFT), dt, freeBounds_);
        }
        return changed || camState_.free() != wasFree;
    }

    // The game's photo mode in a session match (#2624; match/hsm_freecam.h PhotoWorld). Every tick the pause switches of my
    // fighter's photo mode component are kept off and photoKey_ says what the key does (PhotoModeKey reads it in the key's
    // hook). While photo mode is open the input hook holds my fighter's own input (PhotoInput), the HUD is hidden and the
    // mod's hotkeys are quiet (fetchlink::SetPhotoMode). Its own key and buttons close it; the mod closes it when my
    // fighter dies, the match or the level ends, the host turns the Free cam row off, or the key reached my fighter and
    // its own screen did not take it.
    void PhotoTick() {
        UObject* own = adapter_.PlayerWillie(0);
        const uint32_t now = NowMs();
        freecam::PhotoWorld w;
        w.matchLevel = MatchLevel();
        w.fighting = info_.phase != uint8_t(MatchPhase::Idle) && info_.phase != uint8_t(MatchPhase::Results);
        w.alive = own && !adapter_.IsDead(own) && !spectating_ && !ownDeadPending_;
        w.allowed = true;                                // the free camera is always on (0.9.0); an older host's MatchInfo.freeCam 0 is ignored
        w.busy = ui::Typing() || ui::MenuTyping() || ui::PanelOpen() || modPanel_ || adapter_.SettingsVisit().Active() || adapter_.PauseMenuOpen();
        w.ready = adapter_.SetPhotoUnpaused(own, stockFlowGuard_);
        const game::Adapter::PhotoState s = adapter_.PhotoMode(own);
        const bool was = photoOn_.load();
        w.open = s.open || s.gallery;
        w.closedForMs = photoClosedAt_ ? std::min<uint32_t>(uint32_t(now - photoClosedAt_), freecam::kPhotoSettleMs) : freecam::kPhotoSettleMs;
        photoKey_.store(uint8_t(freecam::PhotoKeyAnswer(w)));
        photoFree_.store(w.open && s.freeCam);
        if (const uint8_t asked = photoAsk_.exchange(0)) {   // the key did nothing: say why, where there is something to say
            static const char* const kWhy[] = {"it may open", "it is open", "no match runs", "my fighter is down", "the host's Free cam row is off",
                                               "a mod screen has the keyboard, or photo mode only just closed", "its pause switches could not be turned off"};
            const size_t k = size_t(asked - 1);
            const notices::Id say = freecam::PhotoKeyNotice(freecam::PhotoKey(asked - 1));
            HSM_LOG("photo: the key did nothing (%s)", k < std::size(kWhy) ? kWhy[k] : "?");
            if (say != notices::Id::Count) ui::Notify(say);
        }
        if (w.open && !was) {                            // it opened: what my fighter holds is let go, then its input is held
            int released = 0;
            const uint32_t heldButtons = capture_.buttons() | nativeButtons_;
            {
                const game::fetchlink::Replaying replaying;   // Fetch's recorder is not told of these
                for (size_t i = 0; own && i < kActionCount; ++i) {
                    const Action a = Action(i);
                    if (!((heldButtons >> i) & 1u) || a == Action::ToggleCameraLock) continue;
                    adapter_.FireAction(own, a, false);
                    ++released;
                }
            }
            photoOn_.store(true);
            photoBody_ = own; photoBodyIndex_ = own ? ObjectIndex(own) : -1;
            photoCloseTries_ = 0; photoCloseAt_ = photoKeyAt_ = 0; photoFreeWas_ = false; photoCloseAsk_.store(false);
            HSM_LOG("photo: the game's photo mode is open, not paused (%d held button(s) let go; my fighter's input is held, the mod's HUD is hidden, its hotkeys are quiet)", released);
        }
        if (!w.open && was) {                            // it closed: by its own key or button, or by the call below
            photoOn_.store(false);
            photoClosedAt_ = now ? now : 1;
            photoKeyAt_ = 0; photoCloseAsk_.store(false);
            // my fighter changed under it (a respawn): the screen belongs to the body it opened on, if that one is still there
            const bool left = photoBody_ && photoBody_ != own && ObjectAt(photoBodyIndex_) == photoBody_ && adapter_.ClosePhotoMode(photoBody_);
            photoBody_ = nullptr; photoBodyIndex_ = -1;
            HSM_LOG("photo: closed; my fighter's input is back%s", left ? " (it was still open on my earlier body: closed there)" : "");
        }
        game::fetchlink::SetPhotoMode(w.open);
        if (!w.open) return;
        // Photo mode can disable input before the guard axes or the free camera's look axes send their zeros.
        if (!was || (s.freeCam && !photoFreeWas_)) capture_.ReleaseControls(!s.freeCam);
        if (s.freeCam != photoFreeWas_) {
            photoFreeWas_ = s.freeCam;
            HSM_LOG("photo: its free camera %s", s.freeCam ? "flies (my fighter's look axes are held too)" : "ended");
        }
        const freecam::PhotoEnd end = freecam::PhotoEnds(w);
        if (photoCloseAsk_.exchange(false) && !photoKeyAt_) photoKeyAt_ = now ? now : 1;
        const bool byKey = photoKeyAt_ && freecam::PhotoKeyCloses(true, uint32_t(now - photoKeyAt_));
        if ((end != freecam::PhotoEnd::Keep || byKey) && (!photoCloseAt_ || uint32_t(now - photoCloseAt_) >= 250)) {
            photoCloseAt_ = now ? now : 1;
            const bool called = adapter_.ClosePhotoMode(own);
            if (++photoCloseTries_ <= 5)
                HSM_LOG("photo: closing it (%s)%s", end != freecam::PhotoEnd::Keep ? freecam::PhotoEndText(end) : "the photo mode key reached my fighter and its own screen did not take it",
                        called ? "" : ": the call did not go through");
            if (byKey) photoKeyAt_ = 0;
        }
    }

    // A camera handoff is complete only after the current live pawn accepted the view target. During a respawn the
    // controller can still report the old dead body for a frame, so keep the spectator state until the new pawn is
    // valid instead of clearing it on the first failed reset.
    void EndSpectate(UObject* own, bool levelEnded) {
        const bool hadState = spectateEngaged_ || spectating_ || spectateHandoff_.active() || spectateActor_;
        const bool ownLive = own && !ownDeadPending_ && !adapter_.IsDead(own) && adapter_.StillValid(own, ObjectIndex(own));
        if (!hadState) {
            // A camera may have been spawned before its first SetViewTarget call succeeded. Always retire that orphan
            // once a live pawn (or a level transition) makes it safe to do so.
            if (ownLive || levelEnded) game::EndFollowCamera(adapter_);
            return;
        }
        if (!levelEnded && !ownLive) return;
        const bool restored = ownLive ? game::ResetViewToPawn(adapter_, own) : levelEnded;
        if (!restored) {
            if (++spectateRestoreFailures_ <= 3)
                HSM_LOG("spectate: live pawn is not ready for camera restore; retrying");
            return;
        }
        if (ownLive) {
            HSM_LOG("spectate: camera restored to live pawn after respawn");
            adapter_.KeepAudioListener(own);
        } else {
            HSM_LOG("spectate: camera handoff ended with the level");
        }
        if (camState_.free()) HSM_LOG("spectate: free camera off (the view returns to the pawn)");
        spectating_ = 0; spectateEngaged_ = false; spectateActor_ = nullptr; spectateIndex_ = -1; spectateBody_.store(nullptr);
        spectateHandoff_.Reset();
        camState_.Reset();   // the next death starts with a fresh orbit and a fresh body for swallowed look input
        spectateLookX_ = spectateLookY_ = 0;
        spectateKeyDown_ = false; spectateFDown_ = false;
        spectateWaitTarget_ = 0; spectateRestoreFailures_ = 0; spectateHandoffFailures_ = 0;
        game::EndFollowCamera(adapter_);
        game::RestoreDeathOverlays(adapter_);
    }

    void ResetSpectateForLevel() {
        spectating_ = 0; spectateEngaged_ = false; spectateActor_ = nullptr; spectateIndex_ = -1; spectateBody_.store(nullptr);
        spectateHandoff_.Reset();
        camState_.Reset();
        spectateKeyDown_ = false; spectateFDown_ = false;
        spectateWaitTarget_ = 0; spectateRestoreFailures_ = 0; spectateHandoffFailures_ = 0;
        game::EndFollowCamera(adapter_);
        game::RestoreDeathOverlays(adapter_);
    }

    // Dead and waiting: watch living fighters (teammates first); Left/Right arrows cycle.
    void SpectateTick() {
        UObject* own = adapter_.PlayerWillie(0);
        // ownDeadPending_ also marks "my fighter has not arrived yet" at a level start: only a death counts (V3).
        const bool inFight = MatchLevel() && info_.phase != uint8_t(MatchPhase::Idle) && info_.phase != uint8_t(MatchPhase::Results);
        bool watching = inFight
                        && (!own || adapter_.IsDead(own) || (ownDeadPending_ && (ownDiedAt_ != 0 || HostCountsMeDown())));
        if (!watching) {
            EndSpectate(own, !inFight);
            return;
        }
        spectateEngaged_ = true;
        uint8_t me = IsHost() ? HostEntity() : world_.myEntity();
        int8_t myTeam = kNoTeam;
        std::vector<SpectateCycler::Candidate> cands;
        for (const FighterEntry& f : info_.fighters) {
            if (f.entity == me) { myTeam = f.team; continue; }
            if (NoSuchFighter(f.entity)) continue;   // the host has none to watch
            cands.push_back({f.entity, f.team, EntityAlive(f.entity)});
        }
        spectate_.Refresh(me, myTeam, cands);
        bool right = GetAsyncKeyState(VK_RIGHT) & 0x8000, left = GetAsyncKeyState(VK_LEFT) & 0x8000;
        if ((right || left) && (ui::Typing() || adapter_.PauseMenuOpen() || game::fetchlink::KeysHeld())) right = left = false;   // arrows belong to the chat / menu / Fetch's menu
        if (right || left) {   // the keys first: asking whose window is in front costs more
            DWORD pid = 0;
            if (HWND w = GetForegroundWindow()) GetWindowThreadProcessId(w, &pid);
            if (pid != GetCurrentProcessId()) right = left = false;
        }
        if (right && !spectateKeyDown_) spectate_.Next();
        if (left && !spectateKeyDown_) spectate_.Prev();
        spectateKeyDown_ = right || left;
        if (spectateActor_ && !adapter_.StillValid(spectateActor_, spectateIndex_)) {
            HSM_LOG("spectate: target actor became invalid; waiting for a fresh actor");
            spectateActor_ = nullptr; spectateIndex_ = -1; spectateHandoff_.Invalidate();
        }
        std::optional<uint8_t> target = spectate_.Target();
        spectateHandoff_.Want(target ? *target : 0);
        UObject* actor = target && EntityAlive(*target) ? (IsHost() ? EntityActor(*target) : ClientActor(*target)) : nullptr;
        if (actor && !adapter_.StillValid(actor, ObjectIndex(actor))) actor = nullptr;
        if (!actor && spectateActor_) {
            // A lookup can miss while the fighter is being replaced even though the old UObject still looks valid.
            // Forget it so the first fresh actor gets a snapped orbit and a new SetViewTarget handoff.
            spectateActor_ = nullptr;
            spectateIndex_ = -1;
            spectateHandoff_.Invalidate();
        }
        if (target && !actor && spectateWaitTarget_ != *target) {
            spectateWaitTarget_ = *target;
            HSM_LOG("spectate: waiting for live target entity %u before camera handoff", unsigned(*target));
        }
        const uint32_t now = NowMs();
        const float dt = float(uint32_t(now - spectateMovedAt_)) / 1000.0f;
        const bool modeChanged = SpectateCameraInput(actor, dt);
        const bool flying = camState_.free() && spectating_;
        // Our camera, moved every frame, is the view target: re-applied on a new fighter and every 500 ms, since
        // the game resets the camera on its own events (V2). Following orbits the fighter by the mouse; flying keeps
        // the view target and sets the pose (a fighter that dies meanwhile does not end the flight).
        const bool fresh = actor != spectateActor_;
        if (fresh) spectateHandoff_.Invalidate();
        if (fresh && actor && !flying) camState_.OrientOnce(adapter_.ActorYaw(actor));   // the first fighter watched after a death: from behind it; later ones keep the angle
        UObject* cam = flying ? game::FreeCamera(adapter_, camState_.pose())
                     : actor ? game::FollowCamera(adapter_, actor, own, fresh || modeChanged, dt, camState_.orbit()) : nullptr;
        spectateMovedAt_ = now;
        const int viewTarget = flying ? int(spectating_) : target ? int(*target) : 0;
        const bool apply = !flying && target ? spectateHandoff_.NeedsApply(*target, now) : flying && spectating_ &&
                           ShouldApplyView(viewTarget, int(spectating_), spectateApplyAt_, now);
        if (cam && apply
            && game::SetViewTarget(adapter_, cam, 0.0f)) {
            const bool started = !spectating_;
            if (started) {
                spectateBody_.store(own);   // the body that is dead now: the only one whose look input is swallowed
                // As free cam does (#634): a chat or menu that left the cursor unlocked would leave the mouse delta at 0 for the
                // whole spectate (pre24 tester feedback: the camera sometimes would not turn).
                if (!ui::Typing() && !adapter_.PauseMenuOpen()) {
                    adapter_.CloseGameScreens("spectate");   // a wheel left up by the death (#3681, #4167): its keys would be gone with UI-only input
                    adapter_.RestoreGameInput(); HSM_LOG("spectate: game input restored");
                }
            }
            if (!flying) {
                spectating_ = *target; spectateActor_ = actor; spectateIndex_ = ObjectIndex(actor);
                spectateHandoff_.Applied(*target, now);
                spectateWaitTarget_ = 0; spectateHandoffFailures_ = 0; spectateRestoreFailures_ = 0;
            }
            spectateApplyAt_ = now;
            game::ClearCameraFade(adapter_);   // with the view target: the game's death fade would black it out (#8, #10)
            const bool logScreens = started && spectateScreensLogged_ < 10;
            if (logScreens) {
                ++spectateScreensLogged_;
                HSM_LOG("spectate: watching entity %u; widgets on screen: %s", unsigned(*target), game::WidgetsOnScreen().c_str());
            }
            if (started || now - spectateOverlaysAt_ >= 2000) {   // a scan of every object: not each 500 ms apply
                spectateOverlaysAt_ = now;
                game::HideDeathOverlays(own, logScreens);
            }
        } else if (cam && apply && ++spectateHandoffFailures_ <= 3) {
            HSM_LOG("spectate: camera handoff to entity %u did not apply; retrying", target ? unsigned(*target) : 0u);
        }
    }

    // K1/K2: a rejoiner the host holds down until the next round has no fighter announced yet (ownDeadPending_ stays set) and
    // is listed dead: it watches the others meanwhile.
    bool HostCountsMeDown() const {
        if (IsHost() || !world_.myEntity()) return false;
        for (const FighterEntry& f : info_.fighters) if (f.entity == world_.myEntity()) return !f.alive;
        return false;
    }

    bool EntityAlive(uint8_t e) {
        if (IsHost()) return HostAlive(match_.Alive(e), RespawnQueued(e));   // V6: a queued respawn's old body is dead
        // Clients: the host's roster says who lives (V1); the stand-in / snapshot guesses lagged and showed corpses.
        for (const FighterEntry& f : info_.fighters) if (f.entity == e) return ClientAlive(&f.alive);
        return ClientAlive(nullptr);
    }

    // ------------------------------------------------------------------ client
    void OnOwnSpawn(const Spawn& sp) {
        if (!levelGate_.Open()) return;   // the level would wipe it; ClientGateOpen applies it later
        if (progressionEliminated_ && ProgressionOneLifeEnabled()) {
            ownDeadPending_ = true;        // a stale/reordered Spawn cannot revive a One life spectator
            return;
        }
        if (!ownDeadPending_) { if (UObject* me = adapter_.PlayerWillie(0)) QueueTint(me, sp.team); return; }
        const bool retry = ownRespawn_.Active();       // a later attempt: the first one did the one-time work
        ownRespawn_.Begin();
        const std::vector<uint8_t>* assigned = sp.blobId ? clientBlobs_.Get(sp.blobId) : nullptr;   // e.g. generated gear
        const bool generated = HostDealsLoadout(Gear(info_.gear));
        if (generated && sp.blobId && !assigned)
            HSM_LOG("client: own Spawn names loadout %08x, which has not arrived; respawning in the uploaded loadout", sp.blobId);
        if (!retry && generated && assigned && ownBlob_ && sp.blobId != ownBlob_ && info_.gear != uint8_t(Gear::HostKit) && info_.gear != uint8_t(Gear::Crypts)) NewGearNotice(info_.tier);   // the host's loadout is no roll
        ownBlob_ = sp.blobId;
        game::Adapter::SpawnOptions o; o.blob = ClientSpawnLoadout(Gear(info_.gear), lastUpload_, assigned);
        o.at = {sp.x, sp.y, sp.z}; o.yawDeg = sp.yaw; o.teamInt = 1;
        if (sp.flags & kSpawnZombie) { o.fighterClass = FighterClassFor(false, false, true); HSM_LOG("client: my new body is a zombie (infected)"); }
        ApplyRole(o, world_.myEntity());
        severs_.Forget(world_.myEntity());          // a new body: its stuck blades and holds start afresh
        claims_.Forget(world_.myEntity()); fx_.Forget(world_.myEntity()); equip_.Forget(world_.myEntity());
        UObject* w = RespawnLocalNow(o);
        if (!w) {   // F1: no body (no controller, or the spawn failed): the dead one stays possessed, so try again
            const bool more = ownRespawn_.Failed(NowMs());
            HSM_LOG("client: own respawn attempt %d/%d failed%s", ownRespawn_.attempts(), RespawnRetry::kMaxAttempts,
                    more ? "; retrying in 1 s" : "; giving up until the next round");
            if (!more) ownDeadPending_ = false;
            return;
        }
        if (retry) HSM_LOG("client: own respawn succeeded on attempt %d", ownRespawn_.attempts() + 1);
        ownRespawn_.Reset();
        ownDeadPending_ = false;
        if (dropClearPending_) dropClearDue_ = NowMs() + kDropClearDelayMs;   // F5: let the new body's armour attach first
        bodyWork_ = true;
        snappedOwn_ = false;                         // input hooks are per function and follow myWillie_
        QueueTint(w, sp.team);
        if ((sp.flags & kSpawnCrossbow) && !HostPhysics()) QueueCrossbow(w, sp.entity);   // this machine plays its own body; the host gave the draw
    }

    // F1: the own respawn that returned no body is tried again.
    void RetryOwnRespawn() {
        if (!ownDeadPending_) { ownRespawn_.Reset(); return; }
        if (!ownRespawn_.Due(NowMs())) return;
        if (const Spawn* sp = world_.Find(world_.myEntity())) OnOwnSpawn(*sp);
    }

    // Everything that is not this player's fighter or a puppet of the host's world is local-only: remove it. Nothing is
    // removed while this machine has no fighter of its own to tell from the rest (the level has not given one yet).
    // `early`: this is one of the every-frame passes of the first seconds (hsm_foreign_purge.h); the log says so.
    void PurgeForeignClient(bool early = false) {
        UObject* me = adapter_.PlayerWillie(0);
        if (!me) return;
        int purged = 0;
        std::string what;
        for (UObject* w : adapter_.AllWillies()) {
            if (w == me) continue;
            bool puppet = false;
            for (auto& [e, ref] : puppets_) puppet = puppet || ref.obj == w;
            if (puppet) continue;
            if (purged < 3) { what += (purged ? ", " : "") + ObjectName(reinterpret_cast<UObject*>(ClassOf(w))); }
            adapter_.DestroyFighter(w, ObjectIndex(w));
            ++purged;
        }
        if (purged) HSM_LOG("client: removed %d local-only fighter(s) (%s)%s", purged, what.c_str(),
                            early ? " in the first seconds of the level" : info_.phase == uint8_t(MatchPhase::Idle) ? " between matches" : "");
    }

    void SendHello() {
        Hello h; h.buildKey = BuildKey(); h.name = MyName(); h.modBuild = game::ModBuild();
        h.password = lobby_.Password();   // the one typed to join (or the host's latest, after a migration)
        net_->Send(hostPeer_, kChanReliable, Encode(h), true);
        nextHello_ = NowMs() + 2000;
        HSM_LOG("client: hello sent to the host%s", hellosSent_++ ? " (no welcome yet; retrying)" : "");
    }

    // ------------------------------------------------------------------ host migration (session/hsm_migration.h)
    // The lobby's owner changed (Lobby::RefreshMembers): the old host left. The session closes at once (until the next
    // step this machine may be the lobby owner while its transport is still a client's) and waits for MigrationTick.
    bool OnLobbyOwnerChanged(steam::SteamId old, steam::SteamId now) {
        if (!cfg_.hostMigration || SteamServer()) return false;
        if (!MigrateWhenHostGone(cfg_.hostMigration, TogetherRun(), hostEndedRun_)) {
            HSM_LOG("session: the host left the shared Crypts run%s: no host migration; back to the menu", hostEndedRun_ ? " and ended it" : "");
            if (hostEndedRun_ && crypt::ResultsShowing(NowMs(), cryptResultsAt_)) menuAfterResults_ = true;   // ClientTick goes there after them
            return false;
        }
        HSM_LOG("session: host migration: the lobby owner changed (%s)", now == steam::MySteamId() ? "now this machine" : "another member");
        BeginMigration(old);
        return true;
    }

    // A client's host went silent or closed its session (HostLossMonitor) in a Steam lobby: wait for Steam to name the
    // next owner instead of leaving. False: no migration (off, not in a lobby): back to the menu as before.
    bool MigrateAfterHostLoss() {
        if (!cfg_.hostMigration || !steamMode() || SteamServer() || !lobby_.InLobby()) return false;
        if (migration_.Active()) return true;
        if (!MigrateWhenHostGone(cfg_.hostMigration, TogetherRun(), hostEndedRun_)) {
            HSM_LOG("client: host lost in the shared Crypts run%s: no host migration", hostEndedRun_ ? " (it ended the run)" : "");
            return false;
        }
        HSM_LOG("client: host lost; host migration: waiting up to %u s for Steam to name a new host", kMigrationOwnerWaitMs / 1000);
        ui::Notify(notices::Id::HostGone);
        BeginMigration(hostSteam_);
        return true;
    }

    void BeginMigration(steam::SteamId oldHost) {
        if (!migration_.Active()) {
            migration_.Start(oldHost, NowMs());
            // The map to open again (the new host) or to wait in (the others): the fight level the old host had open.
            migrateLevel_ = MigrationReopenLevel(InFightLevel(), IsSoloLevel(currentLevel_), currentLevel_, benchedFrom_);   // never a Crypts run; a guest back in the lobby reopens the level it left
            migrateBoard_ = ScoreCarryFrom(info_);   // the last MatchInfo heard: the new host restores these scores
            migrateObjects_ = props_.ExportKnown();  // the spawned objects this machine knows by id: the new host adopts them
            migrateReplica_ = (HostPhysics() || ownLeased_) && !IsHost() && InFightLevel();   // my fighter here is a replica: it cannot play on
        }
        ResetNetwork("host migration");
    }

    void MigrationTick() {
        if (!migration_.Active()) return;
        const uint32_t now = NowMs();
        const steam::SteamId owner = lobby_.InLobby() ? lobby_.owner() : 0;
        switch (migration_.Tick(owner, steam::MySteamId(), lobby_.InLobby(), cfg_.hostMigration, now)) {
            case MigrationStep::BecomeHost:
                HSM_LOG("session: host migration: this machine is the new host%s%s", migrateLevel_.empty() ? "" : "; reopening ",
                        migrateLevel_.c_str());
                ui::Notify(notices::Id::NewHostSelf);
                ResetNetwork("host migration");
                OnLobbyEntered();                 // as the owner: a host transport, every member allowed, BecomeHost next tick
                lobby_.SetPassword(lobby_.Password());   // the password the old host handed us: the lobby stays locked (open when we never got one)
                break;
            case MigrationStep::FollowHost:
                HSM_LOG("session: host migration: following the new host");
                ui::Notify(notices::NewHost(NewHostName(owner)));
                ResetNetwork("host migration");
                OnLobbyEntered();                 // a client of the new owner: Hello, Welcome (migration_.Welcomed)
                break;
            case MigrationStep::GiveUp:
                HSM_LOG("session: host migration gave up (%s); returning to the main menu",
                        !cfg_.hostMigration ? "off" : !lobby_.InLobby() ? "left the lobby" : "no new host in time");
                migrateLevel_.clear(); migrateBoard_ = ScoreCarry{}; migrateObjects_.clear(); migrateReplica_ = false;
                ui::NoticeClear("migration");     // "waiting for a new host" is over
                if (lobby_.InLobby() || net_ || InFightLevel()) ReturnToMenuAfterHostLoss();
                return;
            default: break;
        }
        if (migration_.StartDue(now)) {
            // A fight map opens again with the lobby's settings (the scores come back with migrateBoard_ at the match start);
            // the Progression hub through the stock path; anything else stays where it is. Nobody else in the lobby: the
            // match stays on the open map instead, and starts there when the others are in.
            const std::string level = std::move(migrateLevel_);
            migrateLevel_.clear();
            const MapInfo* map = level.empty() ? nullptr : FindMap(level);
            const bool replica = migrateReplica_;
            migrateReplica_ = false;
            if (travelSeq_) return;   // the new host already opened a level during the delay
            if (ReturnToCareerHub(map && map != FindMap(kHubLevel), lobby_.Progression(), adapter_.FreeModeActive())) {
                migrateBoard_ = ScoreCarry{}; migrateObjects_.clear(); progressionEliminations_.Clear();
                HSM_LOG("session: host migration: returning to the Tavern without claiming the previous host's fight");
                HostTravel(kHubLevel);
            } else if (map && lobby_.members().size() <= 1 && !replica) HSM_LOG("session: host migration: no other member; staying on %s", level.c_str());
            else if (map && FindMap(kHubLevel) == map) StartProgression();
            else if (map) StartOnMap(map->path);
            else if (!level.empty()) HSM_LOG("session: host migration: %s is not a catalog map; staying here", level.c_str());
            if (net_ && !travelSeq_ && InFightLevel() && !SoloHere())
                for (const auto& entry : peers_) SendRunningLevel(entry.first);
        }
    }

    // This machine leaves the lobby on its own and opens the menu itself: a host migration under way has nothing left to
    // follow. Left running, MigrationTick gave up on the menu's first tick ("left the lobby") and opened the menu a second
    // time with the fight level's freed game mode (public #855).
    void EndMigrationOnLeave(const char* why) {
        if (!migration_.Active()) return;
        HSM_LOG("session: host migration ended: this machine left the lobby (%s)", why);
        migration_.Clear();
        migrateLevel_.clear(); migrateBoard_ = ScoreCarry{}; migrateObjects_.clear(); migrateReplica_ = false;
        ui::NoticeClear("migration");     // "waiting for a new host" is over
    }

    void ReturnToMenuAfterHostLoss() {
        HSM_LOG("client: host lost; returning to the main menu");
        if (steamMode()) lobby_.Leave();
        ResetNetwork("host lost");
        game::OpenLevel(lastGameMode_, kMenuLevel, true, "");
    }

    void ClientTick(float dt) {
        bool hostGone = false;
        bodyWork_ = false;
        SetMyWillie(welcomed_ && FighterLevel() ? adapter_.PlayerWillie(0) : nullptr);   // before the pump: its messages read it
        Timed(kPumpNet, [&] {
            NetEvent ev;
            while (!bodyWork_ && net_->Poll(ev)) {   // the rest of the queue waits for the next frame (bodyWork_)
                if (!FromHost(ev)) { MeshEvent(ev); continue; }   // another client's session or stream, never the host's
                if (ev.kind == NetEvent::Connected) {
                    hostPeer_ = ev.peer;
                    hostBudget_ = MsgBudget{double(kMaxWillies)};   // what the host sends one client carries every fighter's streams
                    SendHello();
                } else if (ev.kind == NetEvent::Disconnected) {
                    HSM_LOG("client: disconnected from host");
                    const DisconnectAction act = ClientDisconnectAction(true, welcomed_, InFightLevel());
                    if (act == DisconnectAction::HostLossMonitor) hostGone = hostLoss_.OnDisconnect(NowMs()) == HostLossAction::ReturnToMenu;
                    welcomed_ = false; hostPeer_ = 0;
                } else { hostLoss_.OnPacket(NowMs()); ClientReceive(ev); }
            }
        });
        if ((meshOn_ || peerPingOn_) && welcomed_) MeshTick();
        // Only fights have steady host traffic (snapshots); menus, the Progression hub and loading screens never count
        // as silence.
        if (welcomed_ && FighterLevel()) {
            HostLossAction a = hostLoss_.Tick(NowMs());
            if (a == HostLossAction::ShowReconnecting) HSM_LOG("client: host silent; waiting for it to come back");
            hostGone = hostGone || a == HostLossAction::ReturnToMenu;
        } else hostLoss_.OnPacket(NowMs());
        if (rejected_) { const RejectReason why = *rejected_; rejected_.reset(); std::string detail; detail.swap(rejectedDetail_); OnRejected(why, detail); return; }
        if (modMapHost_ && !modMapChecked_) { ModMapTick(); if (!net_) return; }   // modded maps: the scan or a hash finished
        if (refuseNoHook_) { refuseNoHook_ = false; if (!ScriptHookMissing()) { HSM_LOG("client: refusing a host whose sync mode this build removed"); LeaveSession(); } return; }
        // The host left the shared run and sent its results: they stay on screen for their time, then the main menu.
        if (hostGone && hostEndedRun_ && !menuAfterResults_ && crypt::ResultsShowing(NowMs(), cryptResultsAt_)) {
            menuAfterResults_ = true;
            HSM_LOG("client: the host left the shared Crypts run: its results stay on screen for %u s, then the main menu", crypt::kRunResultsMs / 1000);
        }
        if (menuAfterResults_) {
            if (crypt::ResultsShowing(NowMs(), cryptResultsAt_)) return;
            menuAfterResults_ = false; hostGone = true;
        }
        if (hostGone) { if (!MigrateAfterHostLoss()) ReturnToMenuAfterHostLoss(); return; }
        if (!welcomed_ && hostPeer_ && NowMs() >= nextHello_) SendHello();   // the first message of a Steam session can be lost
        // Again when the report changes, or when the update check answers after the join (official-only lobbies need it).
        if (welcomed_ && hostPeer_ && (game::modrules::OwnVersion() != modListSent_ || game::modrules::OwnOfficial() != modListOfficial_)) SendModList();
        if (welcomed_ && hostPeer_ && DueAt(NowMs(), nextKeepAlive_)) {   // in every level: the host's silence check (public #9)
            const uint32_t now = NowMs();
            nextKeepAlive_ = now + kKeepAliveMs;
            pings_.OnSent(kHostSlot, now);                                   // its Pong is the host row of the ping table
            net_->Send(hostPeer_, kChanUnreliable, EncodePing(now, false), false);
        }
        if (!welcomed_ || !FighterLevel()) { SetMyWillie(nullptr); return; }
        if (!ClientGateOpen()) { SetMyWillie(adapter_.PlayerWillie(0)); return; }
        RecoverLostPuppets();
        CreatePuppets();
        if (MatchLevel()) {
            const uint32_t t = NowMs();
            // purge_early's burst ran AllWillies (two GObjects scans) every frame for 6 s; every 100 ms catches the same actors (P2-4).
            const bool burst = cfg_.purgeEarly && t - gateOpenAt_ < ForeignPurgeTiming{}.burstMs;
            constexpr uint32_t kEarlyPurgeEveryMs = 100;
            if (ForeignPurgeDue(cfg_.purgeEarly, info_.phase != uint8_t(MatchPhase::Idle), t - gateOpenAt_, t - lastForeignPurgeAt_) &&
                (!burst || t - lastForeignPurgeAt_ >= kEarlyPurgeEveryMs)) {
                lastForeignPurgeAt_ = t;
                PurgeForeignClient(burst);
            }
        }
        RetryOwnRespawn();
        CrossbowTick();
        EndlessBoltsTick();
        InfectedTick();
        RouletteBodyTick();
        HideSeekBodyTick();
        if (dropClearPending_) {
            const uint32_t t = NowMs();
            if (ownDeadPending_ && !DueAt(t, dropClearGiveUp_)) dropClearDue_ = t + kDropClearDelayMs;   // the own body is not here yet
            else if (DueAt(t, dropClearDue_)) { dropClearPending_ = false; ClearDroppedWeapons(); }
        }
        UObject* me = adapter_.PlayerWillie(0);
        SetMyWillie(me);
        if (me) StopStockFoes();
        if (HostPhysics()) ClientReplicaTick(me, dt);
        else ClientOwnerTick(me, dt);
    }

    // Owner sync, client: nothing is spawned before the level's own start-up is over (BP_LevelManager's Clean Up Map
    // destroys every fighter, weapon and armour piece it did not spawn). Probed every 100 ms until it opens; then my
    // dressed fighter replaces the stock pawn and the stand-ins are created.
    bool ClientGateOpen() {
        if (levelGate_.Open()) return true;
        if (NowMs() < nextGateProbe_) return false;
        nextGateProbe_ = NowMs() + 100;
        LevelProbe p;
        std::vector<UObject*> managers = FindInstances("BP_LevelManager_C");
        p.manager = !managers.empty();
        if (p.manager) GetBool(managers.front(), "Player Spawned", p.playerSpawned);
        p.pawn = adapter_.PlayerWillie(0) != nullptr;
        { const LevelProbe lp = LayoutProbe(); p.layout = lp.layout; p.layoutPending = lp.layoutPending; }   // a shared Crypts map
        const double now = game::SteadyNowMs();
        if (p.manager && !managerProbed_) {
            // Once per level: the delay the manager waits before it spawns the player (a Blueprint default the RE
            // tools cannot decode offline; test 5's line decides LevelSpawnGate::kMaxWaitMs).
            managerProbed_ = true;
            const double* delay = Field<double>(managers.front(), "Level Load Delay");
            if (delay) HSM_LOG("client: level manager found; Level Load Delay %.2f s, Player Spawned %d, pawn %d", *delay, p.playerSpawned, p.pawn);
            else HSM_LOG("client: level manager found; Level Load Delay unreadable, Player Spawned %d, pawn %d", p.playerSpawned, p.pawn);
            // Level props: 0.1 s into the level its manager destroys each prop tagged 'Random Delete' on a RandomBool of
            // this machine's own when "Purge Map" is set; the host's census decides which stay (ObjectSync purges the
            // rest), so the manager's own purge is turned off here. Best effort: the world time says whether in time.
            bool purge = false;
            const bool purgeRead = GetBool(managers.front(), "Purge Map", purge);
            const bool purgeOff = purgeRead && purge && SetBool(managers.front(), "Purge Map", false);
            HSM_LOG("client: level manager's Purge Map %s at world time %.2f s (its purge runs at 0.10 s)",
                    !purgeRead ? "unreadable" : !purge ? "already off" : purgeOff ? "turned off" : "on (could not turn it off)",
                    adapter_.WorldSeconds());
        }
        if (!levelGate_.Update(now, p)) return false;
        const char* why = levelGate_.why() == LevelSpawnGate::Why::LevelSpawned ? "the level spawned its player"
                        : levelGate_.why() == LevelSpawnGate::Why::NoManager ? "no level manager"
                        : levelGate_.why() == LevelSpawnGate::Why::LayoutShown ? "the shared Crypts rooms are in" : "timed out waiting for the level";
        const LevelProbe& last = levelGate_.lastProbe();
        if (levelGate_.why() == LevelSpawnGate::Why::TimedOut)
            HSM_LOG("client: level start-up over (%s, still waiting for %s; last probe: manager %d, Player Spawned %d, pawn %d); spawning fighters",
                    why, GateWaitingName(levelGate_.waitingFor()), last.manager, last.playerSpawned, last.pawn);
        else HSM_LOG("client: level start-up over (%s); spawning fighters", why);
        gateOpenAt_ = NowMs();
        if (ownDeadPending_) if (const Spawn* sp = world_.Find(world_.myEntity())) OnOwnSpawn(*sp);
        return true;
    }

    // Owner sync, client: a stand-in the game destroyed while its owner is still announced is spawned again
    // (at most every RecreateLimiter::kRetryMs per entity); the servo then snaps it onto its owner's stream.
    void RecoverLostPuppets() {
        const double now = game::SteadyNowMs();
        // #3906: a stand-in whose bodies left the world (NaN) is destroyed here and counts as lost, so it is made again below.
        // Reported once per body, so one the limiter refuses now waits here.
        for (const uint8_t e : standIns_.TakeDiverged()) divergedPuppets_.insert(e);
        for (const uint8_t e : std::vector<uint8_t>(divergedPuppets_.begin(), divergedPuppets_.end())) {
            if (e == world_.myEntity() || !puppets_.count(e)) { divergedPuppets_.erase(e); continue; }
            if (!recreate_.Allow(e, now)) continue;
            DestroyPuppet(e);
            if (world_.MarkLost(e)) HSM_LOG("client: entity %u's stand-in left the world; re-creating it", e);
        }
        for (auto it = puppets_.begin(); it != puppets_.end();) {
            const uint8_t e = it->first;
            if (adapter_.StillValid(it->second.obj, it->second.index) || !recreate_.Allow(e, now)) { ++it; continue; }
            standIns_.Detach(e);
            it = puppets_.erase(it);
            if (world_.MarkLost(e)) HSM_LOG("client: entity %u's stand-in was destroyed by the game; re-creating it", e);
        }
    }

    // Owner sync, client side: my fighter is mine to play. Moved once onto the spot the host announced for it (every
    // machine's stock spawner uses the same start), then streamed; every other fighter is a stand-in driven here.
    void ClientOwnerTick(UObject* me, float dt) {
        const double now = game::SteadyNowMs();
        const uint8_t mine = world_.myEntity();
        if (me && !snappedOwn_)
            if (const Spawn* sp = world_.Find(mine)) {
                snappedOwn_ = true;
                const FVector want{sp->x, sp->y, sp->z};
                if (Dist(adapter_.ActorLocation(me), want) > kTeleportDistance) {
                    adapter_.Teleport(me, want);
                    HSM_LOG("client: my fighter moved to its announced spawn");
                }
            }
        OwnHandOffTick(me, mine);
        if (me && ownLeased_) adapter_.TickLookSensitivity(me, dt);   // a replica while held elsewhere: its tick is blocked
        if (me && !hooksBound_ && adapter_.BindInputs(me)) BindClientInputHooks();
        OwnerInputDelayTick(me);   // rev 42: the match input delay
        SendInputs(dt);   // warm for hand-off when enabled; otherwise only host physics or an active lease needs input
        Timed(kPumpHandOff, [&] { HandOffTick(now); });
        std::vector<std::pair<uint8_t, UObject*>> owned;
        if (me && mine && snappedOwn_ && !ownLeased_ && !MyFighterHanded()) owned.push_back({mine, me});
        Timed(kPumpDrive, [&] {
            for (uint8_t e = 1; e <= kMaxFighters; ++e)   // a hand-off: another's fighter, held here from its player's input
                if (UObject* w = taken_[e] && HeldHere(e) ? ClientActor(e) : nullptr) { DriveFighter(heldInput_[e], w, dt); owned.push_back({e, w}); ++heldDrives_[e]; }
        });
        if (owned.size() > 1 && now >= nextListenerMs_) {   // a held fighter took my audio listener (item 17)
            nextListenerMs_ = now + 500.0;
            if (me) adapter_.KeepAudioListener(me);
        }
        Timed(kPumpStreams, [&] {
            StreamOwned(now, dt, owned);   // rev 42: late_send moves it after the physics step
            if (!ownLeased_) ReportOwnDeath(me, now);   // held elsewhere: its holder reports the death
        });
        Timed(kPumpServo, [&] { standIns_.Tick(adapter_, now, dt, OwnedPelvises(owned)); ShadowTimelines(now); });
        Timed(kPumpClaims, [&] { claims_.Tick(now); });
        Timed(kPumpSevers, [&] { severs_.Tick(now, owned); });
        Timed(kPumpGore, [&] { gore_.Tick(now); });
        Timed(kPumpGrabs, [&] { grabs_.Tick(now, dt, owned); });
        chests_.Tick(now, StandInActors());
        boxes_.Tick(now, StandInActors(), owned);
        Timed(kPumpProps, [&] { props_.Tick(now, owned); });
        Timed(kPumpEquip, [&] { equip_.Tick(now, owned); });
        fx_.Tick(claims_.BoltProbe());
    }

    // Once per life: my fighter died here, natively; the host referees the match and credits the last blow I took.
    void ReportOwnDeath(UObject* me, double now) {
        if (!me || !adapter_.IsDead(me)) { if (me) ownDeathReported_ = false; return; }   // alive: a new life
        // DED is the local confirmation even before the first Vitals packet/report. This is deliberately after the DED
        // check so a living/knocked-out fighter keeps every stock voice sound.
        adapter_.SilenceDeathAudio(me, true);
        if (ownDeathReported_ || !hostPeer_) return;
        ownDeathReported_ = true;
        DeathReport r; r.victim = world_.myEntity(); r.killer = LastAttacker(r.victim, now); r.victimLife = LifeOf(r.victim);
        net_->Send(hostPeer_, kChanReliable, Encode(r), true);
        HSM_LOG("client: my fighter died; reported to the host (last blow from entity %u)", r.killer);
    }

    UObject* ClientActor(uint8_t entity) {
        if (entity == world_.myEntity()) return adapter_.PlayerWillie(0);
        auto it = puppets_.find(entity);
        if (it == puppets_.end()) return nullptr;
        // An actor the game destroyed is left in puppets_ for RecoverLostPuppets, which detaches it and marks it lost so it
        // is made again (0.8.0-pre7, #86: erased here first, inside the re-create limiter's 2 s, it was never re-created).
        if (!adapter_.StillValid(it->second.obj, it->second.index)) return nullptr;
        return it->second.obj;
    }

    void CreatePuppets() {
        if (bodyWork_) return;
        const uint32_t now = NowMs();
        auto have = [this](uint32_t id) { return clientBlobs_.AtLeast(id) != nullptr; };
        for (uint8_t e : world_.StandInsDue(have)) {   // #4496: made in a stand-in loadout; its own has come
            HSM_LOG("client: entity %u's loadout arrived; its stand-in is made again in it", e);
            DestroyPuppet(e);
        }
        if (bodyWork_) return;                         // one body change per frame: it is made next frame
        for (const Spawn& sp : world_.PendingPuppets(have, now, uint32_t(cfg_.standInBlobWaitMs))) {
            if (!spawnPace_.Ready(now)) { if (!paceHeldAt_) paceHeldAt_ = now; return; }   // crash family J (spawn_gap_ms)
            if (spawnRetry_.Waiting(sp.entity) && !recreate_.Allow(sp.entity, game::SteadyNowMs())) continue;
            game::Adapter::SpawnOptions o;
            o.blob = sp.blobId ? clientBlobs_.AtLeast(sp.blobId) : nullptr;
            const bool stand = sp.blobId && !o.blob;   // #4496 (standin_blob_wait_ms): its loadout never came
            if (stand) {
                const int slot = BlobSlot(sp.blobId);
                const uint32_t older = slot >= 0 ? clientBlobs_.LatestFor(uint8_t(slot)) : 0;
                o.blob = older ? clientBlobs_.Get(older) : nullptr;
                HSM_LOG("client: entity %u's loadout %08x has not arrived after %d ms; its stand-in appears in %s %08x", sp.entity, sp.blobId,
                        cfg_.standInBlobWaitMs, o.blob ? "the last loadout here," : "the default loadout, not", older);
            }
            o.at = {sp.x, sp.y, sp.z}; o.yawDeg = sp.yaw; o.teamInt = TeamIntFor(sp.team, sp.entity); o.brain = false;   // follows its owner's pose
            // #561: the host says which bodies are zombies (rev 38); the format is the fallback for a bot the host announced
            // before it knew (a MatchInfo may still be on its way, pre24: Abyss clients saw human bots).
            o.fighterClass = FighterClassFor(Format(info_.format) == Format::Zombies, sp.kind == EntityKind::Bot, (sp.flags & kSpawnZombie) != 0);
            ApplyRole(o, sp.entity);
            if (paceHeldAt_) {
                HSM_LOG("client: stand-in of entity %u held %u ms for the spawn gap (spawn_gap_ms=%u)", sp.entity, now - paceHeldAt_, spawnPace_.gap());
                paceHeldAt_ = 0;
            }
            UObject* w = SpawnFighterNow(o);
            if (w) {
                puppets_[sp.entity].Set(w); QueueTint(w, sp.team); standIns_.Attach(sp.entity, w);
                if (sp.entity >= kFirstBotEntity || IsZombieClass(o.fighterClass))
                    HSM_LOG("client: puppet created for %s entity %u as %s", sp.entity >= kFirstBotEntity ? "bot" : "player", sp.entity, o.fighterClass);   // #37
            }
            if (w) spawnRetry_.Done(sp.entity);
            const bool again = !w && !spawnRetry_.Failed(sp.entity);
            if (!w) { recreate_.Allow(sp.entity, game::SteadyNowMs()); HSM_LOG("client: puppet for entity %u failed to spawn%s", sp.entity, again ? "; retrying" : "; given up for this level"); }
            if (!again) world_.MarkCreated(sp.entity, stand && w);
            bodyWork_ = true;
            break;                                   // one per frame
        }
    }

    void DestroyPuppet(uint8_t entity) {
        divergedPuppets_.erase(entity);
        auto it = puppets_.find(entity);
        if (it == puppets_.end()) return;
        bodyWork_ = true;
        standIns_.Detach(entity); adapter_.DestroyFighter(it->second.obj, it->second.index);
        puppets_.erase(it);
    }

    void UploadLoadout() {
        std::vector<uint8_t> bytes;
        if (!adapter_.ExportPassport(bytes) || bytes == lastUpload_) return;
        lastUpload_ = bytes;
        if (++uploadId_ == 0) uploadId_ = 1;
        std::vector<BlobChunk> chunks = SplitBlob(uploadId_, bytes);
        if (chunks.empty()) { HSM_LOG("client: loadout too large to send (%zu bytes)", bytes.size()); return; }
        for (const BlobChunk& c : chunks) net_->Send(hostPeer_, kChanReliable, Encode(c), true);
        HSM_LOG("client: loadout sent (%zu bytes, %zu chunks)", bytes.size(), chunks.size());
    }

    // A passport to the host as LoadoutChange chunks (a CHANGE LOADOUT, or a Crypts kit): the chunks sent, 0 when it is too large.
    size_t SendLoadoutChange(const std::vector<uint8_t>& bytes) {
        if (++uploadId_ == 0) uploadId_ = 1;
        auto chunks = SplitBlob(uploadId_, bytes);
        for (BlobChunk& c : chunks) net_->Send(hostPeer_, kChanReliable, Encode(LoadoutChangeMsg{std::move(c)}), true);
        return chunks.size();
    }

    // CHANGE LOADOUT, client side: the same rule on what this client knows, then the passport as LoadoutChange chunks. It is
    // kept (changeBytes_) and becomes the loadout this client's own body respawns in only when the host's verdict accepts it.
    std::string ClientChangeLoadout(NoticeKind& kind) {
        const uint32_t now = NowMs();
        const LoadoutVerdict v = ClientLoadoutVerdict();
        if (!MatchLevel() || !welcomed_) return "Not in a match";
        if (!LoadoutAllowed(v)) return LoadoutVerdictText(v);
        if (!changeLimit_.Allow(now)) return "Wait " + std::to_string((changeLimit_.WaitMs(now) + 999) / 1000) + " s before changing your loadout again";
        std::vector<uint8_t> bytes;
        std::string why;
        if (!adapter_.ExportPassport(bytes) || !CheckPassportSave(bytes.data(), bytes.size(), &why)) return "Could not read your loadout";
        if (bytes == lastUpload_) return "Your loadout has not changed: edit it in the game's menu first";
        const size_t chunks = SendLoadoutChange(bytes);
        if (!chunks) return "Your loadout is too large to send";
        changeLimit_.Used(now);
        changeBytes_ = std::move(bytes);
        HSM_LOG("loadout: change sent (%zu bytes, %zu chunks)", changeBytes_.size(), chunks);
        kind = NoticeKind::Info;   // on its way: the host's answer replaces this line (OnLoadoutResult)
        return "Sending your loadout to the host...";
    }

    LoadoutVerdict ClientLoadoutVerdict() const {
        const bool inMatch = info_.phase != uint8_t(MatchPhase::Idle);
        bool alive = !ownDeadPending_;
        for (const FighterEntry& f : info_.fighters) if (f.entity == world_.myEntity()) alive = alive && f.alive;
        return CanChangeLoadout(inMatch ? Gear(info_.gear) : Gear::Own, MatchPhase(info_.phase), alive, InRoundGap(info_) || InWaveBreak(info_));
    }

    void OnLoadoutResult(LoadoutVerdict v) {
        if (LoadoutAllowed(v) && !changeBytes_.empty()) lastUpload_ = std::move(changeBytes_);   // the next own respawn wears it
        changeBytes_.clear();
        ui::Notify(notices::LoadoutAnswer(LoadoutAllowed(v) ? NoticeKind::Done : NoticeKind::Warn, LoadoutVerdictText(v)));
        HSM_LOG("loadout: the host answered: %s", LoadoutVerdictLog(v));
    }

    // The Esc menu's CHANGE LOADOUT button: what it shows, and what a click does.
    MpLoadout LoadoutView() override {
        MpLoadout v;
        if (!InSession() || !MatchLevel()) return v;
        v.shown = true;
        if (GatherOn()) { v.hint = kGatherNoChange; return v; }   // the gathered kit is the loadout
        const LoadoutVerdict verdict = IsHost() ? HostLoadoutVerdict(HostEntity(), NowMs()) : ClientLoadoutVerdict();
        v.available = LoadoutAllowed(verdict);
        v.hint = v.available ? "" : LoadoutVerdictText(verdict);
        return v;
    }
    static constexpr const char* kGatherNoChange = "A Crypts run is on: you fight in what you gather";
    // The answer is a notice (key "loadout"): a refusal warns, "sending" informs, a change that took is done.
    std::string ChangeLoadout() override {
        NoticeKind kind = NoticeKind::Warn;
        const std::string line = GatherOn() ? std::string(kGatherNoChange) : IsHost() ? HostChangeLoadout(kind) : ClientChangeLoadout(kind);
        ui::Notify(notices::LoadoutAnswer(kind, line));
        return line;
    }

    // ------------------------------------------------------------------ mesh (client side)
    // Whether an event is the host's session or stream. Only the lobby owner's Steam ID is the host; every other peer a
    // Steam client has is a mesh peer the host's PeerMap named.
    bool FromHost(const NetEvent& ev) const { return !steamNet_ || ev.steamId == hostSteam_; }

    // The host's roster of mesh peers: allow the new ones (both ends allow each other, so SteamTransport admits them),
    // close the ones that went, and report what is heard again.
    void ApplyPeerMap(const PeerMapMsg& m) {
        const MeshPeers::Change c = meshPeers_.Apply(m, mySlot_, steam::MySteamId(), hostSteam_, &meshHearing_);
        for (uint64_t id : c.drop) steamNet_->DropPeer(id);
        for (uint64_t id : c.want) meshPeers_.Bind(id, steamNet_->AllowPeer(id));
        meshHearing_.Invalidate();
        HSM_LOG("client: mesh: %zu direct peers (%zu new, %zu gone)", meshPeers_.Named(), c.want.size(), c.drop.size());
    }

    // Anything but the host's own traffic: a peer connecting or going, or a message straight from another client: a ping
    // (per-player pings), a Pose or Vitals of the entity that peer's slot owns, or (Mesh v2) a direct copy of one of its
    // blows, cuts, stuck blades, paint, weapon, grab or prop states (MeshDirectType) that passes MeshSenderOk. Everything
    // else is dropped and counted.
    void MeshEvent(const NetEvent& ev) {
        if (ev.kind == NetEvent::Connected) return;
        if (ev.kind == NetEvent::Disconnected) {
            if (const uint8_t s = meshPeers_.SlotOfPeer(ev.peer); s < kMaxFighters) { meshHearing_.Forget(s); pings_.Forget(s); detour_.Forget(s); }
            poseLink_.ForgetPeer(ev.peer);
            meshPeers_.ForgetPeer(ev.peer); return;
        }
        const uint8_t* d = ev.data.data(); size_t n = ev.data.size();
        const uint8_t slot = meshPeers_.SlotOfPeer(ev.peer);
        MsgType t;
        if (slot >= kMaxFighters || !PeekType(d, n, t)) { ++meshDropped_; return; }
        if (t == MsgType::Batch) { if (!DispatchBatch(ev, [this](const NetEvent& item) { MeshEvent(item); })) ++meshDropped_; return; }
        CountFrameMsg(t);
        if (t == MsgType::Ping || t == MsgType::Pong) { if (peerPingOn_) MeshPing(ev.peer, slot, d, n); else ++meshDropped_; return; }
        if (t == MsgType::PoseAck) { PoseAckMsg a; if (meshOn_ && Decode(d, n, a)) OnPoseAck(ev.peer, a); else ++meshDropped_; return; }   // rev 58: what it holds of my fighter
        if (!meshOn_ || (t != MsgType::Pose && t != MsgType::Vitals && t != MsgType::InputBatch && t != MsgType::Forward && !MeshDirectType(t))) { ++meshDropped_; return; }
        if (!meshBudget_[slot].Allow(t, NowMs())) { BudgetDropped(meshBudget_[slot], t, "client: mesh", slot); return; }
        if (t == MsgType::Forward) { DetourEvent(ev, slot); return; }
        if (MeshDirectType(t)) {
            if (!ApplyEventMsg(t, d, n, slot, ArrivalMs(ev))) { ++meshDropped_; return; }
            // Only Pose or Vitals confirms that the direct stream can replace the host relay.
            ++meshRx_;
            return;
        }
        if (!MeshStreamIn(t, d, n, slot, ArrivalMs(ev), ev.peer)) ++meshDropped_;
    }

    // A Pose or Vitals of the entity fromSlot owns, straight from that client or (a detour) passed on by a relay.
    // peer: the mesh peer it came from (0: a detour, key frames only; nobody to acknowledge to).
    bool MeshStreamIn(MsgType t, const uint8_t* d, size_t n, uint8_t fromSlot, double arrivalMs, uint32_t peer) {
        if (t == MsgType::Pose) {
            PoseMsg m; sync::PoseFrame frame;
            VitalsMsg v;
            std::vector<uint8_t>& key = poseKeyMsg_;
            const auto in = poseLink_.ReceiveIf(peer, d, n, game::SteadyNowMs(), key, m, v, [&](const PoseMsg& pose) {
                return MayStream(fromSlot, pose.entity, leases_.holders()) && MayCacheClientPose(d, pose, frame, false);
            });
            if ((in != PoseDeltaLink::In::Key && in != PoseDeltaLink::In::Delta) || !DecodePoseBody(key.data(), m, frame, &poseIds_) ||
                !ClientStreamGate(m.entity, m.epoch)) return false;
            standIns_.OnPose(m, frame, arrivalMs);
            if (v.entity && standIns_.OnPoseVitals(m, frame.tsMs, v)) {
                gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
                severs_.OnVitals(v, game::SteadyNowMs());
                VoiceVitals(v);
            }
        } else if (t == MsgType::Vitals) {
            VitalsMsg v;
            if (!Decode(d, n, v) || !MayStream(fromSlot, v.entity, leases_.holders()) || !ClientStreamGate(v.entity, v.epoch)) return false;
            standIns_.OnVitals(v);
            gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
            severs_.OnVitals(v, game::SteadyNowMs());
            VoiceVitals(v);
        } else if (t == MsgType::InputBatch) {   // rev 42
            InputBatch m;
            if (!Decode(d, n, m) || !MayStream(fromSlot, m.entity, leases_.holders())) return false;
            OnInputBatch(m, arrivalMs);
            ++meshRx_;
            return true;   // not a stream the host relays: the mesh hearing mask stays as Pose and Vitals make it
        } else {
            return false;
        }
        meshHearing_.Note(fromSlot, NowMs());   // heard without the host: the host stops relaying it (MeshHeard)
        ++meshRx_;
        return true;
    }

    // ------------------------------------------------------------------ detours (session/hsm_detour.h, step R1)
    // The host plans each client pair's path from the ping tables (LogRoutePlan) and sends every client its RouteTable:
    // per other client the path and, for a detour, the pair's key; and the pairs it relays for. A client sends each Pose
    // and Vitals direct (the mesh) and, where a detour is planned, also wrapped in a Forward through the relay, whose tag
    // only the two ends can make. The receiver takes whichever copy comes first; the host relays only what it does not
    // hear (MeshHeard counts forwarded arrivals too).
    bool DetourHost() const { return cfg_.detour && MeshHost(); }
    bool DetourClientOn() const { return cfg_.detour && meshOn_; }

    // The system's secure random source (RtlGenRandom), for the pair keys.
    static void SecureRandom(uint8_t* p, size_t n) {
        using Gen = BOOLEAN(WINAPI*)(PVOID, ULONG);
        static Gen gen = [] {
            HMODULE m = LoadLibraryW(L"advapi32.dll");
            return m ? reinterpret_cast<Gen>(reinterpret_cast<void*>(GetProcAddress(m, "SystemFunction036"))) : nullptr;
        }();
        if (gen && gen(p, ULONG(n))) return;
        std::random_device rd;   // rand_s on this runtime: also the system's source
        for (size_t i = 0; i < n; ++i) p[i] = uint8_t(rd());
    }

    // A new level's dice seed (session/hsm_dice.h): the secure source mixed with the clock, so no two travels agree.
    static uint64_t NewLevelSeed() {
        uint8_t b[8] = {};
        SecureRandom(b, sizeof b);
        uint64_t v = 0;
        for (uint8_t x : b) v = v << 8 | x;
        return dice::Mix64(v ^ uint64_t(GetTickCount64()));
    }

    // Host: a new epoch of tables to every client (the plan or the roster changed).
    void SendRouteTables() {
        detourDirty_ = false;
        if (!DetourHost() || !net_) return;
        ++detourEpoch_;
        const std::vector<uint8_t> clients = ConnectedSlots();
        int detours = 0;
        for (const auto& [peer, p] : peers_) {
            const RouteTableMsg t = MakeRouteTable(p.slot, clients, routePlanner_, pairKeys_, detourEpoch_, SecureRandom);
            for (const RouteKey& k : t.keys) if (k.via != kRouteViaDirect && k.via != kRouteViaHost) ++detours;
            net_->Send(peer, kChanReliable, Encode(t), true);
        }
        HSM_LOG("host: detour: route tables epoch %u to %zu clients, %d one-way detours", unsigned(detourEpoch_), peers_.size(), detours);
    }

    // Client: the host's table for this client.
    void ApplyRouteTable(const RouteTableMsg& t) {
        if (!DetourClientOn()) return;
        detour_.SetTable(mySlot_, t);
        if (detourLoggedEpoch_ != int(t.epoch)) {
            detourLoggedEpoch_ = int(t.epoch);
            int via = 0;
            for (uint8_t s = 1; s < kMaxFighters; ++s) if (detour_.RelayFor(s)) ++via;
            HSM_LOG("client: detour: table epoch %u, %d peer(s) through a relay, relaying %d pair(s)", unsigned(t.epoch), via, detour_.RelayPairs());
        }
    }

    // Client: one encoded Pose/Vitals of mine, through each relay the table names.
    void DetourSend(const std::vector<uint8_t>& b) {
        if (!DetourClientOn() || !detour_.HasTable()) return;
        for (uint8_t s : meshPeers_.Slots()) {
            const uint8_t via = detour_.RelayFor(s);
            const uint32_t p = via ? meshPeers_.PeerOfSlot(via) : 0;
            ForwardMsg f;
            if (!p || !detour_.MakeForward(s, b, f)) continue;
            net_->Send(p, kChanUnreliable, Encode(f), false);
            ++detourStats_.sent;
        }
    }

    // Client: a Forward from mesh peer `slot`: passed on unchanged when this client relays the pair, taken as the sender's
    // own stream when it is for this client and checks out, else dropped and counted by reason.
    void DetourEvent(const NetEvent& ev, uint8_t slot) {
        ForwardMsg m;
        if (!DetourClientOn() || !Decode(ev.data.data(), ev.data.size(), m)) { ++meshDropped_; return; }
        const RelayVerdict rv = detour_.MayRelay(slot, m, NowMs());
        if (rv == RelayVerdict::Ok) {
            const uint32_t p = meshPeers_.PeerOfSlot(m.to);
            if (!p) { ++detourStats_.refused[size_t(RelayVerdict::NotListed)]; return; }
            net_->Send(p, kChanUnreliable, ev.data, false);
            ++detourStats_.relayed;
            return;
        }
        if (rv != RelayVerdict::ForMe) { ++detourStats_.refused[size_t(rv)]; return; }
        const DetourVerdict v = detour_.Accept(slot, m);
        if (v != DetourVerdict::Ok) { ++detourStats_.rejected[size_t(v)]; return; }
        MsgType inner;
        if (!PeekType(m.payload.data(), m.payload.size(), inner) || !MeshStreamIn(inner, m.payload.data(), m.payload.size(), m.from, ArrivalMs(ev), 0)) {
            ++detourStats_.rejected[size_t(DetourVerdict::NotForMe)];
            return;
        }
        ++detourStats_.accepted;
    }

    void LogDetourHealth(const char* who) {
        if (!DetourClientOn()) return;
        const DetourStats d = detourStats_;
        detourStats_ = DetourStats{};
        int via = 0;
        for (uint8_t s = 1; s < kMaxFighters; ++s) if (detour_.RelayFor(s)) ++via;
        if (!d.sent && !d.relayed && !d.accepted && !via && !detour_.RelayPairs()) return;
        HSM_LOG("%s: detour: epoch %u, %d peer(s) through a relay, relaying %d pair(s); sent %u, relayed %u, accepted %u; rejected: "
                "not for me %u, epoch %u, relay %u, tag %u, seq %u; not passed on: not listed %u, sender %u, budget %u",
                who, unsigned(detour_.Epoch()), via, detour_.RelayPairs(), d.sent, d.relayed, d.accepted,
                d.rejected[size_t(DetourVerdict::NotForMe)], d.rejected[size_t(DetourVerdict::Epoch)], d.rejected[size_t(DetourVerdict::Relay)],
                d.rejected[size_t(DetourVerdict::Tag)], d.rejected[size_t(DetourVerdict::Seq)], d.refused[size_t(RelayVerdict::NotListed)],
                d.refused[size_t(RelayVerdict::Sender)], d.refused[size_t(RelayVerdict::Budget)]);
    }

    // Tells the host which slots arrive directly (held 2 s after the last packet, at most one report a second), so it
    // relays the others as before. Per-player pings: a Ping to every mesh peer every 2 s, the table to the host every 10 s.
    void MeshTick() {
        uint32_t mask = 0;
        if (meshOn_ && hostPeer_ && meshHearing_.TakeChange(NowMs(), &mask)) {
            MeshHeardMsg m; m.mask = mask;
            net_->Send(hostPeer_, kChanReliable, Encode(m), true);
            HSM_LOG("client: mesh: hearing 0x%06x directly", unsigned(mask));
        }
        if (!peerPingOn_ || !net_) return;
        const uint32_t now = NowMs();
        for (uint8_t s : meshPeers_.Slots()) {
            const uint32_t p = meshPeers_.PeerOfSlot(s);
            if (!p || !pings_.Due(s, now)) continue;
            pings_.OnSent(s, now);
            net_->Send(p, kChanUnreliable, EncodePing(now, false), false);
        }
        if (hostPeer_ && DueAt(now, nextPingTable_)) {
            nextPingTable_ = now + kPingTableGapMs;
            const PingTableMsg m = MyPingTable(now);
            if (!m.entries.empty()) net_->Send(hostPeer_, kChanReliable, Encode(m), true);
        }
    }

    // A Ping from a mesh peer is answered (at most one Pong a second per peer: a flood gets nothing back); its Pong is
    // that peer's round trip.
    void MeshPing(uint32_t peer, uint8_t slot, const uint8_t* d, size_t n) {
        Ping p; bool pong = false;
        if (!DecodePing(d, n, p, pong)) { ++meshDropped_; return; }
        if (pong) { pings_.OnPong(slot, p.timeMs, NowMs()); return; }
        if (pongs_.Allow(slot, NowMs())) net_->Send(peer, kChanUnreliable, EncodePing(p.timeMs, true), false);
    }

    // This client's row: the host (its keep-alive Pong) and every mesh peer, with what Steam measures for the same link.
    PingTableMsg MyPingTable(uint32_t now) {
        PingTableMsg m;
        auto add = [&](uint8_t slot, uint32_t peer) {
            if (!pings_.Pinged(slot)) return;
            const PingSummary s = pings_.Summary(slot, now);
            PingTableEntry e; e.slot = slot; e.rttMs = s.medianMs; e.lossPct = s.lossPct;
            // What Steam measured, as already known: asking Steam here (every 10 s, and in the 5 s stats line) froze a client
            // 2-12 s while its networking was stuck (report iZp9pGEmAM). Display only; 0 (unknown) until another caller asked.
            const uint32_t known = peer ? net_->KnownRoundTripMs(peer) : 0;
            const uint32_t steam = known ? known : kPingUnknown;
            e.steamMs = uint16_t(std::min<uint32_t>(steam, kPingUnknown));
            m.entries.push_back(e);
        };
        add(kHostSlot, hostPeer_);
        for (uint8_t s : meshPeers_.Slots()) add(s, meshPeers_.PeerOfSlot(s));
        return m;
    }

    // Mesh v2: a copy of an event message straight to the mesh peers it concerns (MeshDirectSlots), next to the one to the
    // host. The host still checks, scores and relays its copy; whichever arrives first is used (MeshDedupe).
    void MeshCopy(MsgType t, uint8_t victim, const std::vector<uint8_t>& msg, bool reliable) {
        if (!meshOn_ || !net_) return;
        for (uint8_t s : MeshDirectSlots(t, victim, meshPeers_.Slots(), leases_.holders()))
            if (const uint32_t p = meshPeers_.PeerOfSlot(s)) { net_->Send(p, reliable ? kChanReliable : kChanUnreliable, msg, reliable); ++meshDirectTx_; }
    }

    // A client's event message, from the host (fromSlot kHostSlot: checked there) or straight from the mesh peer holding
    // fromSlot (checked here as the host would: MeshSenderOk, the body life, the friendly-fire rule). With the mesh on, the
    // second copy of anything is dropped (MeshDedupe; grab and prop states keep the newest on their own). False: a direct
    // copy refused.
    bool ApplyEventMsg(MsgType t, const uint8_t* d, size_t n, uint8_t fromSlot, double arrivalMs) {
        if (!FightMsgsOpen()) return false;
        const bool direct = fromSlot != kHostSlot;
        const uint8_t me = ClientOwnEntity();   // host physics: none, every fighter here is the host's
        const double now = game::SteadyNowMs();
        auto mine = [&](uint8_t victim) { return ClientOwnsVictim(me, victim, leases_.holders()); };
        auto sender = [&](uint8_t actor, uint8_t victim, bool strip) {
            if (!direct) return true;
            MeshMsgFacts f; f.actor = actor; f.victim = victim; f.stripRequest = strip;
            return MeshSenderOk(t, fromSlot, f, me, leases_.holders());
        };
        auto blowOk = [&](uint8_t a, uint8_t v) { return !direct || (CombatEnabled() && HitAllowed(true, KnownTeam(a), KnownTeam(v), info_.friendlyFire)); };
        auto first = [&](MeshStream s, uint8_t e, uint32_t id) {
            if (!meshOn_ || meshDedupe_.Accept(s, e, id)) return true;
            ++meshDupes_;
            return false;
        };
        switch (t) {
            case MsgType::HitClaim: {
                HitClaimMsg m;
                if (!Decode(d, n, m) || !sender(m.claim.attacker, m.claim.victim, false) || !blowOk(m.claim.attacker, m.claim.victim)) return false;
                if (mine(m.claim.victim) && !StaleLife(m.claim.victim, m.claim.victimLife) && first(MeshStream::HitClaim, m.claim.attacker, m.claim.claimId))
                    claims_.Replay(m.claim, now, arrivalMs);
                return true;
            }
            case MsgType::HitFx: {
                HitFxMsg m;
                if (!Decode(d, n, m) || !sender(m.claim.attacker, m.claim.victim, false) || !blowOk(m.claim.attacker, m.claim.victim)) return false;
                if (!StaleLife(m.claim.victim, m.claim.victimLife) && first(MeshStream::HitFx, m.claim.attacker, m.claim.claimId)) claims_.Effect(m.claim);
                return true;
            }
            case MsgType::SeverClaim: {
                combat::SeverClaimMsg m;
                if (!Decode(d, n, m) || !sender(m.claim.attacker, m.claim.victim, false) || !blowOk(m.claim.attacker, m.claim.victim)) return false;
                const bool replay = mine(m.claim.victim);
                if (replay && StaleLife(m.claim.victim, m.claim.victimLife)) return true;
                if (!first(MeshStream::SeverClaim, m.claim.attacker, m.claim.claimId)) return true;
                if (replay) severs_.Replay(m.claim, now, arrivalMs);
                else severs_.Remember(m.claim, now);
                return true;
            }
            case MsgType::SeverNotice: {
                combat::SeverNoticeMsg m;
                if (!Decode(d, n, m) || !sender(m.claim.victim, 0, false)) return false;
                if (!mine(m.claim.victim) && first(MeshStream::SeverNotice, m.claim.victim, m.claim.claimId)) severs_.Remember(m.claim, now);
                return true;
            }
            case MsgType::StuckBlade: {
                combat::StuckBladeMsg m;
                if (!Decode(d, n, m) || !sender(m.attacker, m.victim, false) || (m.stuck && !blowOk(m.attacker, m.victim))) return false;
                if (mine(m.victim) && first(m.stuck ? MeshStream::StuckAttach : MeshStream::StuckRelease, m.attacker, m.seq)) severs_.OnStuck(m, now);
                return true;
            }
            case MsgType::GrabState: {
                GrabStateMsg m;
                if (!Decode(d, n, m) || !sender(m.grabber, 0, false)) return false;
                if (m.grabber != me) grabs_.OnGrabState(m, now);
                return true;
            }
            case MsgType::PaintFx: {
                combat::PaintFxMsg m;
                if (!Decode(d, n, m)) return false;
                const bool strip = combat::IsStripRequest(m);
                if (!sender(m.entity, 0, strip)) return false;
                if (strip) {
                    // During takeover the lease can arrive before the fighter is ready for a paint check.
                    if (!mine(m.entity) || !OwnedActorOf(m.entity)) return true;
                } else if (m.entity == me || !first(MeshStream::PaintFx, m.entity, m.seq)) return true;
                if (fx_.Accept(m)) fx_.Apply(m);
                return true;
            }
            case MsgType::Equip: {
                combat::EquipStateMsg m;
                if (!Decode(d, n, m) || !sender(m.entity, 0, false)) return false;
                if (m.entity != me && first(MeshStream::Equip, m.entity, m.seq)) equip_.Apply(m);
                return true;
            }
            case MsgType::BodyState: {
                if (direct) {
                    BodyStateMsg m;
                    if (!Decode(d, n, m) || m.lessee != fromSlot || !sender(Roster::EntityForSlot(fromSlot), 0, false)) return false;
                }
                props_.OnBodyState(d, n, fromSlot);   // a direct one must come from the object's granted streamer
                return true;
            }
            case MsgType::ObjectEvent: {
                // Reliable and replayed idempotently, so a second copy (the host's relay of a direct one) does nothing.
                if (direct && !sender(Roster::EntityForSlot(fromSlot), 0, false)) return false;
                return props_.OnObjectEvent(d, n, fromSlot);   // a direct one must come from the object's granted streamer
            }
            default:
                return false;
        }
    }

    void ClientReceive(const NetEvent& ev) {
        const uint8_t* d = ev.data.data(); size_t n = ev.data.size();
        MsgType t; PeekType(d, n, t);
        if (t == MsgType::Batch) { DispatchBatch(ev, [this](const NetEvent& item) { ClientReceive(item); }); return; }
        CountFrameMsg(t);
        if (!hostBudget_.Allow(t, NowMs())) { BudgetDropped(hostBudget_, t, "client", kHostSlot); return; }   // M3: a hostile host's flood
        switch (t) {
            case MsgType::Welcome: {
                Welcome w; Decode(d, n, w);
                welcomed_ = true; hostEndedRun_ = false; mySlot_ = w.slot; world_.SetMyEntity(w.entity);
                clientNextSync_ = SyncMode(w.syncMode); SetSyncMode(clientNextSync_);   // the host's level runs it; a later one may differ (MatchInfo)
                if (!VmHookReady()) { refuseNoHook_ = true; break; }   // handled after the pump (ScriptHookMissing / OnRejected)
                hostHasFighter_ = !(w.flags & kWelcomeNoHostFighter);
                if (!hostHasFighter_) HSM_LOG("client: the host plays no fighter of its own (hosted server): nothing to watch, score or wait for from it");
                HSM_LOG("client: joined session %u as slot %u (entity %u), %s", w.sessionId, w.slot, w.entity, SyncName(syncMode_));
                if (w.modBuild != game::ModBuild())
                    HSM_LOG("client: host on mod build '%s', ours '%s' - update; the host will not start a match until both match",
                            w.modBuild.c_str(), game::ModBuild().c_str());
                if (!streams_.Started()) StartOwner();   // a repeated Welcome keeps the stream clock
                if (migration_.step() == MigrationStep::Following) { migration_.Welcomed(); migrateBoard_ = ScoreCarry{}; migrateObjects_.clear(); HSM_LOG("client: host migration done"); }
                meshOn_ = cfg_.mesh && steamNet_ && (w.flags & kWelcomeMesh);
                peerPingOn_ = cfg_.peerPing && steamNet_ && (w.flags & kWelcomePeerPing);
                if (!meshOn_ && !peerPingOn_ && meshPeers_.Named()) ApplyPeerMap(PeerMapMsg{});   // the host stopped offering it
                if (meshOn_ || peerPingOn_) HSM_LOG("client: mesh %s, per-player pings %s", meshOn_ ? "on" : "off", peerPingOn_ ? "on" : "off");
                meshHearing_.Invalidate();                                              // a new host-side mask table: report again
                UploadLoadout();
                modListSent_ = ~0u;                                                    // a (new) host: send the mod list again
                break;
            }
            case MsgType::PeerMap: { PeerMapMsg m; if ((meshOn_ || peerPingOn_) && Decode(d, n, m)) ApplyPeerMap(m); break; }
            case MsgType::Voice: { VoiceMsg m; if (Decode(d, n, m)) VoiceIn(m); break; }
            case MsgType::VoteState: { VoteStateMsg m; if (Decode(d, n, m)) voteState_ = m; break; }
            case MsgType::RouteTable: { RouteTableMsg m; if (Decode(d, n, m)) ApplyRouteTable(m); break; }
            case MsgType::Pong: { Ping p; bool pong = false; if (DecodePing(d, n, p, pong) && pong) pings_.OnPong(kHostSlot, p.timeMs, NowMs()); break; }
            case MsgType::Reject: { Reject r; Decode(d, n, r); rejected_ = r.reason; rejectedDetail_ = r.detail; bodyWork_ = true; break; }   // handled after the poll loop
            case MsgType::ModChallenge: { ModChallengeMsg m; if (Decode(d, n, m)) AnswerChallenge(m); break; }
            case MsgType::SessionMods: { SessionModsMsg m; if (Decode(d, n, m)) OnSessionMods(m); break; }
            case MsgType::Travel: {
                Travel tr; Decode(d, n, tr);
                if (!TravelAllowedWithModMap(tr.level, tr.options, modMapApproved_)) {   // H2: only catalog/menu levels (or the host's checked modded map), no options
                    if (modMapHost_ && !modMapChecked_ && TravelAllowedWithModMap(tr.level, tr.options, modMapHost_->path)) {
                        pendingTravel_ = tr;   // the pak check is still running: follow once it passes
                        break;
                    }
                    HSM_LOG("client: refused travel to '%.64s' (level or options not allowed)", TravelLogText(tr.level).c_str());
                    break;
                }
                FollowTravel(tr);
                break;
            }
            case MsgType::LoadoutChange: { LoadoutChangeResult m; if (Decode(d, n, m)) OnLoadoutResult(m.verdict); break; }
            case MsgType::Gather: { GatherMsg m; if (Decode(d, n, m)) OnGather(m); break; }   // rev 47: the Crypts gather's clock
            case MsgType::ProgressionVote: { ProgVoteMsg m; if (Decode(d, n, m) && m.kind != ProgVoteKind::Pick) OnProgVoteMsg(m); break; }
            case MsgType::ProgressionResult: { ProgResultMsg m; if (Decode(d, n, m)) OnProgResult(m); break; }   // rev 40: the fight just over, on this career
            case MsgType::LobbySecret: { LobbySecretMsg m; if (Decode(d, n, m)) lobby_.RememberPassword(m.password); break; }   // the host's latest password
            case MsgType::LevelSeed: { dice::LevelSeedMsg m; if (Decode(d, n, m)) game::shareddice::SetSeed(m.seed); break; }   // the host's dice for the level it sent us to
            case MsgType::CryptRoom: { crypt::CryptRoomMsg m; if (Decode(d, n, m)) OnCryptRoom(m); break; }   // rev 50: a room of the host's dungeon
            case MsgType::CryptDoor: { crypt::CryptDoorMsg m; if (Decode(d, n, m) && !IsHost()) game::cryptsloot::OnDoor(m, false); break; }   // rev 50: a door, gate or barricade and its state
            case MsgType::CryptLoot: { crypt::CryptLootMsg m; if (Decode(d, n, m) && !IsHost()) game::cryptsloot::OnLoot(m, false); break; }
            case MsgType::CryptRun: { crypt::CryptRunMsg m; if (Decode(d, n, m) && !IsHost() && m.kind == crypt::kRunResults) { if (m.reason == crypt::RunEnd::HostLeft) hostEndedRun_ = true; ShowCryptResults(m); } break; }   // rev 50: the shared run is over   // rev 50: a placed item of the host's rooms
            case MsgType::ModMap: {
                ModMapMsg m; if (!Decode(d, n, m)) break;
                modMapHost_ = m; modMapChecked_ = false; modMapApproved_.clear(); pendingTravel_.reset();
                bodyWork_ = true;
                ModMapTick();
                break;
            }
            case MsgType::HandOff: {   // rev 32: hand-off leases, written by an owner or a holder and relayed (sync/hsm_handoff.h)
                sync::HandOffMsg m; if (Decode(d, n, m)) ClientLeaseIn(m);
                break;
            }
            case MsgType::HandOffAsk: {   // another machine's fighter grabbed or stabbed mine
                sync::HandOffAskMsg m; if (Decode(d, n, m) && FightMsgsOpen()) AnswerAsk(m, OwnerSlotOf(m.by));
                break;
            }
            case MsgType::RelayInput: {   // the input of a fighter I hold, from its player (through the host)
                RelayInput m; if (Decode(d, n, m) && HeldHere(m.entity) && heldInput_[m.entity].Receive(m.frame)) ++heldRx_[m.entity];
                break;
            }
            case MsgType::MapReset: {
                MapResetMsg m; if (!Decode(d, n, m)) break;
                mapGate_.Queue(m, NowMs());
                break;
            }
            case MsgType::GroundClear: {   // the host's /clear: this copy of the ground (the line saying who is a SERVER chat line)
                GroundClearMsg m; if (!Decode(d, n, m)) break;
                if (groundClearSeen_ && m.seq == groundClearLast_) break;   // a repeat
                groundClearSeen_ = true; groundClearLast_ = m.seq;
                ClearDroppedWeapons(m.mask, "/clear");
                break;
            }
            case MsgType::Ready: {
                Ready r;
                if (welcomed_ && Decode(d, n, r) && r.travelSeq == travelSeq_ && r.level.empty()) streams_.NewObserver();
                break;
            }
            case MsgType::Spawn: {
                Spawn sp; Decode(d, n, sp);
                if (sp.entity <= kMaxWillies) clientLife_[sp.entity] = sp.life;
                if (sp.entity >= kFirstBotEntity)   // #37: a bot of the host's
                    HSM_LOG("client: bot entity %u spawn received (team %d)", sp.entity, int(sp.team));
                if (world_.OnSpawn(sp, NowMs())) { DestroyPuppet(sp.entity); fx_.Forget(sp.entity); }   // what waited for the old body goes with it
                props_.NoteGift(sp.entity, sp.flags);   // #3910
                if (sp.entity == world_.myEntity()) OnOwnSpawn(sp);
                break;
            }
            case MsgType::Despawn: {
                Despawn dp; Decode(d, n, dp);
                ForgetPoseStream(dp.entity);
                if (dp.entity != ClientOwnEntity()) {
                    standIns_.Forget(dp.entity); severs_.Forget(dp.entity); gore_.Forget(dp.entity); claims_.Forget(dp.entity); fx_.Forget(dp.entity); equip_.Forget(dp.entity);
                    grabs_.Forget(dp.entity); props_.ForgetEntity(dp.entity);
                }
                deflectSeen_.Reset(dp.entity);   // a rejoined machine numbers its knocks from 1 again
                meshDedupe_.Forget(dp.entity);             // a rejoined machine numbers its claims and fx from 1 again
                spawnRetry_.Done(dp.entity);   // the next body gets its own attempts even if this one never spawned
                if (world_.OnDespawn(dp.entity)) DestroyPuppet(dp.entity);
                if (dp.entity == world_.myEntity()) ownDeadPending_ = true;   // a respawn follows
                break;
            }
            case MsgType::MatchInfo: {
                MatchInfo m; if (!Decode(d, n, m)) break;
                clientNextSync_ = SyncMode(m.syncMode);   // rev 29: taken at the next level change
                const bool inFightBefore = MatchLevel() && (MatchPhase(info_.phase) == MatchPhase::Countdown || CombatPhase(MatchPhase(info_.phase)));
                const bool inFightNow = MatchLevel() && (MatchPhase(m.phase) == MatchPhase::Countdown || CombatPhase(MatchPhase(m.phase)));
                const bool groundClear = groundSeen_ && m.clearCount != info_.clearCount && CombatPhase(MatchPhase(m.phase));   // the host cleared its ground
                groundSeen_ = true;
                info_ = std::move(m); infoAt_ = NowMs();
                if (!IsHost() && ProgressionOneLifeEnabled() && Format(info_.format) == Format::PlayersVsBots && MatchPhase(info_.phase) != MatchPhase::Idle)
                    for (const FighterEntry& f : info_.fighters)
                        if (f.entity == world_.myEntity() && !f.alive) progressionEliminated_ = true;
                if (!inFightNow) vanillaGrabbing_ = false;
                else if (!inFightBefore) {
                    vanillaGrabbing_ = steamMode() && lobby_.InLobby() && lobby_.config().vanillaGrabbing;
                    HSM_LOG("grabs: vanilla fighter rule %s (client lobby metadata; owner-sync native hand-off %s; item grabs remain stock/local)",
                            vanillaGrabbing_ ? "on" : "off", vanillaGrabbing_ && !HostPhysics() ? "enabled" : "not needed");
                }
                if (groundClear) GroundCleared();
                if (MatchLevel()) {
                    adapter_.SetBuild(ForcedWeight(Format(info_.format), Gear(info_.gear), info_.tier), info_.forceStrength != 0 && !lobby_.Progression(), int(info_.tier));
                    adapter_.SetBare(IsBare(Gear(info_.gear)) || ScenarioBare(lobby_.config()));   // the scenario: the lobby's hsm_scen
                    adapter_.SetBlossfechten(ScenarioBlossfechten(lobby_.config()));
                }
                banner_.Observe(ShownInfo(), world_.myEntity(), infoAt_);
                if (dropWatch_.Observe(Format(info_.format), info_.phase, info_.round)) {   // F5: after the own body's armour is on
                    dropClearPending_ = true; dropClearDue_ = NowMs() + kDropClearDelayMs; dropClearGiveUp_ = NowMs() + kDropClearGiveUpMs;
                }
                break;
            }
            case MsgType::Kill: { Kill k; Decode(d, n, k); PushFeed(k); break; }
            case MsgType::ModeEvent: { ModeEventMsg m; if (Decode(d, n, m)) ApplyModeEvent(m); break; }
            case MsgType::Chat: {
                ChatLine c; Decode(d, n, c);
                if (c.fromSlot == kChatSystemSlot) ui::ShowLine("SERVER", style::kBone, c.text);
                else ui::ShowLine(NameOfSlot(c.fromSlot), ChatNameInk(info_, Roster::EntityForSlot(c.fromSlot)), c.text);
                break;
            }
            case MsgType::ReportShare: { ReportShareMsg m; Decode(d, n, m); if (m.fromSlot != mySlot_) OfferLog(m); break; }
            case MsgType::BlobChunk: {
                BlobChunk c; Decode(d, n, c);
                std::vector<uint8_t> blob;
                BlobAssembler::Result res = clientAssembler_.Add(c, GetTickCount64(), blob);
                std::string why;
                if (res == BlobAssembler::Result::Complete && !CheckPassportSave(blob.data(), blob.size(), &why)) {
                    HSM_LOG("client: refused loadout %08x (%zu bytes): %s", c.blobId, blob.size(), why.c_str());
                    break;
                }
                if (res == BlobAssembler::Result::Rejected && ++blobRejects_ <= 20)   // #4496: drops here were silent
                    HSM_LOG("client: loadout %08x chunk %u/%u refused (bad or conflicting chunk, or %zu loadouts half-received)", c.blobId,
                            unsigned(c.index) + 1, unsigned(c.count), clientAssembler_.pending());
                if (res == BlobAssembler::Result::Complete) {
                    const uint32_t had = BlobSlot(c.blobId) >= 0 ? clientBlobs_.LatestFor(uint8_t(BlobSlot(c.blobId))) : 0;
                    if (clientBlobs_.Put(c.blobId, std::move(blob))) HSM_LOG("client: loadout %08x for slot %d received", c.blobId, BlobSlot(c.blobId));
                    else HSM_LOG("client: loadout %08x for slot %d not kept (this machine has %08x)", c.blobId, BlobSlot(c.blobId), had);
                }
                break;
            }
            case MsgType::Pose: {
                PoseMsg m; sync::PoseFrame frame;
                std::vector<uint8_t>& key = poseKeyMsg_;
                VitalsMsg v;
                const auto in = poseLink_.ReceiveIf(ev.peer, d, n, game::SteadyNowMs(), key, m, v, [&](const PoseMsg& pose) {
                    return MayCacheClientPose(d, pose, frame, true);
                });
                if ((in == PoseDeltaLink::In::Key || in == PoseDeltaLink::In::Delta) &&
                    DecodePoseBody(key.data(), m, frame, &poseIds_) &&   // rev 58: a delta back to its key frame first
                    m.entity != ClientOwnEntity() && ClientStreamGate(m.entity, m.epoch)) {
                    standIns_.OnPose(m, frame, ArrivalMs(ev));
                    if (v.entity && standIns_.OnPoseVitals(m, frame.tsMs, v)) {
                        gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
                        severs_.OnVitals(v, game::SteadyNowMs());
                        VoiceVitals(v);
                    }
                }
                break;
            }
            case MsgType::InputBatch: {   // rev 42
                InputBatch m;
                if (Decode(d, n, m) && m.entity != ClientOwnEntity()) OnInputBatch(m, ArrivalMs(ev));
                break;
            }
            case MsgType::PoseAck: { PoseAckMsg a; if (Decode(d, n, a)) OnPoseAck(ev.peer, a); break; }   // rev 58: what the host holds of my fighter
            case MsgType::Vitals: {
                VitalsMsg v;
                if (Decode(d, n, v) && v.entity != ClientOwnEntity() && ClientStreamGate(v.entity, v.epoch)) {
                    standIns_.OnVitals(v);
                    gore_.OnVitals(v.entity, v.severed, v.dislocated, game::SteadyNowMs());
                    severs_.OnVitals(v, game::SteadyNowMs());
                    VoiceVitals(v);
                }
                break;
            }
            case MsgType::HitClaim: case MsgType::HitFx: case MsgType::SeverClaim: case MsgType::SeverNotice: case MsgType::StuckBlade:
            case MsgType::GrabState: case MsgType::PaintFx: case MsgType::Equip: case MsgType::BodyState: case MsgType::ObjectEvent:
                ApplyEventMsg(t, d, n, kHostSlot, ArrivalMs(ev));
                break;
            case MsgType::ObjectAnnounce: { props_.OnObjectAnnounce(d, n, kHostSlot); break; }
            case MsgType::PropLease: { props_.OnPropLease(d, n, kHostSlot); break; }
            case MsgType::PropCensus: { props_.OnPropCensus(d, n); break; }
            case MsgType::LevelWeapons: { props_.OnLevelWeapons(d, n); break; }   // rev 53: the level's loose weapons (#4297)
            case MsgType::RemoteWrite: {
                sync::RemoteWriteMsg m;
                if (FightMsgsOpen() && Decode(d, n, m)) {
                    const uint8_t mine = ClientOwnEntity();
                    const bool impulse = m.kind == sync::RemoteKind::Push || m.kind == sync::RemoteKind::Deflect;
                    if (impulse ? ClientOwnsVictim(mine, m.target, leases_.holders()) : m.target == mine)
                        ApplyRemote(m);   // OwnedActorOf also requires a completed takeover
                }
                break;
            }
            default: break;
        }
    }

    // Chaos contacts reach Blueprints only through component hit delegates; a client fighting in a session
    // blocks them so damage is computed by the host only.
    void InstallClientSuppression() {
        HookFunctionsMatching([](const std::string& n) { return n.find("ComponentHitSignature") != std::string::npos; },
                              [this](UObject* obj, UFunction* fn, void* params) {
                                  return HitHook(obj, fn, params);
                              });
    }

    Config cfg_;
    const bool localFighter_ = cfg_.role != Role::Server;
    game::Lobby lobby_;
    std::unique_ptr<ITransport> net_;
    SteamTransport* steamNet_ = nullptr;
    game::Adapter adapter_;
    game::Mirror mirror_;
    game::SaveGuard saveGuard_;                      // the player's GameProgress, kept out of the session
    game::Recorder recorder_{cfg_.record};           // [mod] record=1: HSMRec-*.hsmrec per fight level
    bool selfTested_ = false, selfTestOk_ = false;
    bool vmHookDone_ = false, vmHookWaitLogged_ = false;   // InstallVmHook
    uint32_t vmHookAskedAt_ = 0;
    UObject* lastGameMode_ = nullptr;
    int32_t lastGameModeIndex_ = -1;
    std::string currentLevel_;
    bool progressionHub_ = false;   // currentLevel_ is the Tavern outside Free Mode (FighterLevel)
    uint32_t travelSeq_ = 0;
    std::string pendingLevel_;
    bool followingTravel_ = false;
    uint32_t lastLinkMs_ = 0;
    // host
    bool hostPending_ = false, refuseNoHook_ = false;
    HostMigration migration_;      // survives ResetNetwork: it spans the old session and the new one
    bool joinSoundDue_ = false;    // a member joined in the lobby part of this tick: the sound plays once the level resolved
    std::string migrateLevel_;     // the fight level open when the old host left
    ScoreCarry migrateBoard_;      // its scores by SteamID, until the new host's match starts (ResetNetwork drops it outside a migration)
    std::vector<ObjectAnnounceMsg> migrateObjects_;   // the spawned objects this machine knew when the host left (the new host adopts them)
    bool serverReadyLogged_ = false;
    uint32_t serverLobbyAt_ = 0, serverConfigAt_ = 0;   // role=server over Steam: next lobby open try, next settings push
    // role=server
    std::unique_ptr<AutoFlow> flow_;
    bool serverTravelling_ = false;                  // a map change is under way: no match starts on the old level
    std::optional<FVector> serverAnchor_;
    AnchorKind serverAnchorKind_ = AnchorKind::None;
    uint32_t serverPawnSeenAt_ = 0, serverStripAt_ = 0;
    AnchorSearch anchorSearch_;
    int serverStripped_ = 0;
    Roster roster_;
    HostDirector director_;
    BlobStore hostBlobs_;
    std::array<uint32_t, kMaxWillies> blobVersion_{};
    std::array<uint32_t, kMaxWillies> dealtBlob_{};   // each slot's loadout as the match dealt it (RegearSlots, JoinerGear); 0: none
    std::array<std::vector<uint8_t>, kMaxFighters> ownLoadout_{};   // each slot's own upload (KeepOwnLoadout)
    std::array<uint32_t, kMaxFighters> ownBlobId_{};
    std::vector<uint8_t> hostExport_;
    std::vector<uint8_t> mirrorBlob_;            // the match's shared generated loadout (Everyone identical), for joiners
    KeptKits keptKits_;                          // host: the Loadouts row's kept Tournament loadouts, by entity (#2112)
    std::map<uint8_t, uint8_t> roleOf_;          // host, Riot / Juggernaut: entity -> role id (match/hsm_roles.h); empty in every other format
    uint32_t roleSeed_ = 0, roleRematch_ = 0;    // the roles' seed (one per match start) and the rematch count the Knight / Juggernauts rotate by
    uint32_t shuffleN_ = 0;                      // the Shuffle teams row's deals so far: each takes a seed of its own
    bool rolesDirty_ = false;                    // roles dealt that no MatchInfo has carried yet (FlushRoles)
    TagGame tag_;                                // host, Tag: who is "it" and its fuse (match/hsm_modes.h)
    RouletteGame roulette_;                      // host, Roulette: who holds the crossbow, and the cylinder (match/hsm_modes.h)
    uint32_t headStartEnd_ = 0;                  // host, One Crossbow: when the round's Head start ends (0: none)
    HideSeekGame hideSeek_;                      // host, Hide and Seek: the round's seekers and its two clocks (match/hsm_modes.h)
    std::atomic<bool> seekerHeld_{false};        // Hide and Seek: this machine's fighter is a seeker waiting out the Hide time (the input hook holds it)
    bool seekerBlind_ = false;                   // ... and its screen is dark now (Adapter::SetBlind took)
    uint32_t seekerBlindAt_ = 0;
    RouletteView rouletteView_;                  // every machine: the blanks since the spin and a loaded round, from the mode events
    struct RouletteBody { UObject* w = nullptr; uint32_t since = 0, tryAt = 0; };
    std::map<uint8_t, RouletteBody> rouletteBody_;   // the bodies this machine simulates: since when (a new body settles before it is handed the crossbow)
    uint8_t rouletteShot_ = 0;                   // the fighter whose live round this machine armed and watches (RouletteBodyTick)
    bool rouletteShotSeen_ = false, rouletteSelfKey_ = false, rouletteAimKey_ = false;
    uint32_t rouletteShotAt_ = 0, rouletteBodyAt_ = 0;
    uint32_t infectionSeed_ = 0, infectionRematch_ = 0;   // host, Infection: the patient zeros' seed (one per match start) and the rematch count they rotate by
    std::map<uint8_t, UObject*> infectedBody_;   // Infection: the body the zombie traits were last put on, per entity (logged once per body)
    std::map<uint8_t, double> infectedBaseline_; // ...and the Consciousness read when they were first put on it
    std::map<uint32_t, Peer> peers_;
    std::array<Fighter, kMaxFighters> fighters_;
    std::optional<Travel> lastTravel_;
    std::vector<Setting> fightSettings_;            // the settings of the session travel into this level (re-asserted on load)
    bool picksValid_ = false;
    bool respawnBatch_ = false;                 // RespawnAll / a kept match: AddMate counts only batchPlaced_
    std::vector<uint8_t> batchPlaced_;
    bool pitEnds_ = false;               // Pit Bridge Duels: sidePoints_ are the bridge's two ends (stood on as they are)
    bool pitBridgeNoted_ = false;
    // Host: a reload that keeps the match (HostReloadKeepMatch): pending until the level loads, then held until all are in.
    bool reloadPending_ = false;
    std::string reloadLevel_;
    std::optional<Match> keptMatch_;
    std::map<uint8_t, uint8_t> keptRoles_;        // the "bridge stays broken" line is logged once a game run
    UObject* benchKilled_ = nullptr;     // a client: the pawn BenchedBodyTick put down
    FVector spawnCenter_;
    SpawnArea spawnArea_;                     // AreaOf the spawn candidates (picksValid_)
    std::string spawnersLogged_;              // the level SpawnerPoints last logged its count for
    std::vector<Point3> spawnPool_;            // the candidates they were picked from (StandableNear's fallback)
    std::vector<Point3> spawnSpots_;           // SpreadPositions per slot (picksValid_)
    uint32_t sessionId_ = NowMs();
    // match (host)
    struct Tint { ActorRef actor; int8_t team = kNoTeam; int tries = 0; uint32_t next = 0; uint64_t sig = 0; TeamKit kit = TeamKit::Off; bool dirty = false, logged = false, fallback = false, gone = false; };
    Match match_;
    KillLog kills_;
    std::map<uint8_t, int8_t> slotTeam_;
    std::map<uint8_t, ActorRef> bots_;
    std::map<uint8_t, StockSide> botSide_;            // host: each bot's stock side in a career fight (session/hsm_career.h)
    std::optional<uint32_t> barrelTravel_;           // only the host's accepted Tavern to Cellar errand
    ActorRef bossBarrel_;
    int emptyFightScans_ = 0;                         // host stock scans until the first opponent arrives
    int missingFoeScans_ = 0;
    OutLatch outLatch_;                               // host: the opponents out of this Progression fight (gave up, downed)
    ProgressionEliminations progressionEliminations_; // host: players out for every later round of the current Progression fight
    bool progressionEliminated_ = false;               // client: the host's One life state for this machine across round travels
    struct CoopStart { FVector at; double yaw = 0; };
    // Scale fights (the Progression row, session/hsm_coop_foes.h): this fight's extra opponents.
    struct ScaleState {
        bool done = false;            // decided (and spawned, or nothing to add) for this fight
        bool settled = false;
        uint32_t changedAt = 0;       // last change to the stock opponents
        std::optional<uint32_t> holdWinUntil;    // keep the first deadline when a defeated fighter is replaced
        int64_t keep = 0;             // stock opponents needed when each paced spawn is requested
        int stock = 0, extra = 0, spawned = 0, players = 0;
        std::vector<ScaleFoeEntry> seenEntries;    // identities used to settle the stock spawn
        std::vector<ScaleFoeEntry> pendingEntries; // identities present when the last extra spawn was asked for
        std::optional<uint32_t> pendingAt;        // request awaiting confirmation, including one sent at tick zero
    } scale_;
    std::optional<CoopStart> coopStart_;              // host: a Progression fight's start, where the stock spawner put the player
    UObject* hostWillie_ = nullptr;
    int cryptEnemyWaitLogs_ = 0;                             // PR C: the log of an enemy waiting for a free bot entity, every 20th scan
    int abyssCame_ = 0;               // a career's Abyss: the souls the host brought in this fight, and when the last
    uint32_t abyssLastAt_ = 0;
    bool abyssUnread_ = false, abyssTried_ = false;
    bool adoptStock_ = false, wavesEnabled_ = false, sidesValid_ = false, infoDirty_ = false, progression_ = false;
    bool oneFight_ = false;                          // this level holds a Progression fight: the HUD shows one fight, no waves
    bool progressionPaidThisFight_ = false;          // host: this Progression fight's purse has been decided (#620)
    ResultOnce progResultOnce_;                      // client: the Progression fights whose result this career took (ProgressionResult 69)
    CoopOutcome coopOutcome_;                        // host: the human side won the match just ended (read at its rematch)
    int wave_ = 0;
    uint32_t nextCorpseSweep_ = 0;
    BotWatch botWatch_;                              // host: the wave bots' watchdog (BotWatchdogTick)
    std::map<uint8_t, uint32_t> botKillAt_;          // bots the watchdog killed, and when
    unsigned botLoseLogged_ = 0;                     // NoteBotLoseMatch lines logged this level (at most 20)
    uint32_t nextBotWatch_ = 0, waveProgressAt_ = 0, waveSig_ = 0;
    bool openedAsHost_ = false;
    uint32_t nextScan_ = 0, nextInfo_ = 0, nextDraw_ = 0, nextIdleLog_ = 0;
    uint32_t gateOpenAt_ = 0, lastForeignPurgeAt_ = 0;   // client: the level's start-up ended; the last purge of local-only fighters
    DrawCheck draw_;
    std::vector<Point3> sidePoints_;
    SpawnArea sidesArea_;                     // AreaOf(sidePoints_)
    std::vector<int8_t> sides_;
    bool depthSides_ = false;                 // sides_ is a shared Crypts map's entrance/deeper split (CryptsStartSides)
    size_t botSpread_ = 0;                    // its bots' next step of the spread walk (crypts::SpreadPick)
    std::string cryptsStartLogged_;           // the level CryptsStartSides last logged for
    // match (both)
    MatchInfo info_;
    bool vanillaGrabbing_ = false;   // latched once per fight from the host match/lobby setting; hot grab paths do not read the lobby
    uint32_t infoAt_ = 0;     // when info_ was made (host) or arrived (client), for Extrapolate
    std::deque<FeedItem> feed_;
    BannerTracker banner_;    // the centre banner the match's changes raise
    std::string buildWarnLogged_;   // BuildsAllowStart's last logged warning
    size_t notJoinedLogged_ = 0;    // the last lobby-member count it warned about
    std::vector<Tint> tints_;
    bool ownDeadPending_ = false;
    // Host physics (0.9.0): the mode this level runs; the host's pick for the next one (host) or the last one heard
    // (client); the client's input uplink.
    SyncMode syncMode_ = SyncMode::Owner, nextSync_ = SyncMode::Owner, clientNextSync_ = SyncMode::Owner;
    InputCapture capture_;
    ReplicaLook replicaLook_;
    bool lookRecoveryLogged_ = false;
    util::SendCadence inputCadence_;   // Input / RelayInput at input_hz, remainder carried (util/hsm_cadence.h)
    uint32_t inputsTx_ = 0;
    std::optional<bool> inputSending_;   // log the input gate once and on mode/lease changes
    bool hooksBound_ = false;
    // Hand-off (rev 32, sync/hsm_handoff.h): the leases, what is held here, my asks; the buttons my fighter itself last got.
    sync::LeaseTable leases_;                                   // rev 32: hand-offs, every machine's view
    std::array<bool, kMaxFighters + 1> taken_{};                // a fighter held here is a live fighter here (TakeFighter ran)
    lockon::Tracker lock_;                                      // client, host physics: the camera lock's target (ClientLockOn)
    uint8_t lockTarget_ = 0;                                    // ... as last sent and logged
    std::array<InputApplier, kMaxFighters + 1> heldInput_{};    // client: the input of a fighter held here (RelayInput)
    std::array<uint32_t, kMaxFighters + 1> heldRx_{}, heldDrives_{};   // while held here: its player's frames that came, frames driven
    std::array<double, kMaxWillies + 1> reAskAt_{};             // no ask for this entity before (a give-back just happened)
    std::array<double, kMaxWillies + 1> askedAt_{};             // my last ask per victim
    std::array<uint8_t, kMaxWillies + 1> asking_{};             // victim -> my fighter coupled to it (the crossed-asks rule)
    std::array<double, kMaxFighters + 1> leaseSince_{};         // when a lease started (its log line on the way back)
    std::array<bool, kMaxFighters + 1> heldDeathSent_{};        // client: a held fighter's death was reported
    std::array<std::pair<uint8_t, double>, kMaxFighters + 1> nativeHits_{};   // client: the last fighter simulated here to hit one here
    uint64_t leasesRefused_ = 0, asksRefused_ = 0;
    bool ownLeased_ = false;                                    // my fighter is a replica of its holder's stream
    uint32_t nativeButtons_ = 0;
    // drive_lean and host_input_delay (hsm_drivelean.h, hsm_inputdelay.h)
    std::unordered_map<const InputApplier*, LeanFeed> leanFeed_;   // per driven fighter, by its applier
    uint64_t driveFed_ = 0, driveSkipped_ = 0;                     // axis events played / spared in this health window
    HostDelayGovernor hostDelay_;
    DelayedInput delayedIn_;
    bool replayingDelayed_ = false, hostDelayLogged_ = false;
    // Rev 42, competitive netcode (docs/PLAN_COMPETITIVE_NETCODE.md): the match input delay, the input timelines, deflects.
    uint16_t matchDelayMs_ = 0, nextMatchDelayMs_ = 0;   // in force this fight / the host's pick for the next
    bool delayFight_ = false;                            // inFight_ as of the last AdoptMatchDelay
    sync::InputBatchSender inputBatch_;
    std::array<sync::InputTimeline, kMaxWillies + 1> timelines_{};
    sync::DeflectGate deflects_;
    uint64_t inputBatchesTx_ = 0, inputBatchesRx_ = 0, deflectsTx_ = 0;
    combat::ClaimCopyFilter claimCopies_;                // host: combat_copies' second copy of a client's blow
    sync::DeflectSeen deflectSeen_;
    std::vector<LateOwned> lateOwned_;                   // late_send: what the next widget tick streams
    float lateDt_ = 0;
    bool lateDue_ = false;
    uint64_t lateSends_ = 0;
    sync::FrameFloor frameFloor_;
    game::Twin twin_;
    std::vector<std::string> twinArgs_;                  // -hsmtwin as a "twin on ..." command; empty when not given
    bool twinDone_ = false;
    uint32_t twinSince_ = 0, nextTwin_ = 0;
    float twinAccum_ = 0;
    UObject* delayPawn_ = nullptr;
    bool migrateReplica_ = false;           // a migration left a host-physics level: my fighter there was a replica, the map opens again               // the input hooks are per function and stay; they act only on myWillie_ under host physics
    RespawnRetry ownRespawn_;
    static constexpr uint32_t kDropClearDelayMs = 1500, kDropClearGiveUpMs = 5000;
    uint32_t nextGroundClear_ = 0;                   // host: when the Clear ground timer fires next, 0 = not running
    uint8_t clearCount_ = 0;                         // host: the ground clears so far (MatchInfo.clearCount)
    uint8_t groundClearSeq_ = 0;                     // host: the /clear commands so far (GroundClear.seq)
    uint8_t groundClearLast_ = 0;                    // client: the seq of the last GroundClear applied (groundClearSeen_: any yet)
    bool groundClearSeen_ = false;
    bool groundSeen_ = false;                        // client: info_ holds a MatchInfo of this session (clearCount to compare)
    bool dropClearPending_ = false;                  // F5: client, a rematch / Duel round: ClearDroppedWeapons waits for the own body
    uint32_t dropClearDue_ = 0, dropClearGiveUp_ = 0;
    std::deque<uint8_t> respawnQueue_;   // host, owner sync: entities whose respawn waits for its tick (RespawnQueued)
    uint32_t ownDiedAt_ = 0;
    GiveUpHold giveUp_;
    std::unordered_map<uint8_t, uint32_t> gaveUp_;   // host: entity -> when it held G (free-for-all, teams, Duel)
    uint32_t loseCleared_ = 0;                       // WinByTick: stale first blood / knockdown conditions cleared under Death (logged 20)
    uint32_t nextWinBy_ = 0;                         // WinByTick's next run
    UObject* winByWillie_ = nullptr;                 // the body WinByTick set the lose condition on (compared, never read through)
    uint8_t winByWas_ = 0;                           // that body's own lose condition before
    uint32_t nextPropsOff_ = 0;                      // PropsOffTick's next pass
    uint32_t dedCleared_ = 0, wonSet_ = 0;         // TickStockFlags: times the game mode's flags were changed
    bool giveUpWait_ = false;                        // G is held but there is nothing to give up yet (queued for respawn / round gap)
    MapResetGate mapGate_;                           // a queued map reset waits for the respawn and the drop clear
    // Progression vote (ProgVoteTick). Host: the engine and the options; every machine: the state it last heard.
    ProgVote progVote_;
    std::vector<std::string> progNames_;
    std::vector<std::string> progStockNames_;   // the same fights under the game's own names (the Fencer's list)
    ProgVoteMsg progState_;
    uint16_t progSeq_ = 0;
    uint32_t progSentAt_ = 0, progStateAt_ = 0, progHubSince_ = 0;
    bool progDirty_ = false, progAutoDone_ = false;
    bool progHubListSeen_ = false;     // host: this hub visit's first fight-list read (diagnostics, refill) is done (#621)
    uint32_t scenarioLogAt_ = 0;                     // when the combat-event spike log runs for this level (0: not pending)
    uint16_t mapResetSeq_ = 0;                      // host: the count of MapResets sent
    DropClearWatch dropWatch_;                       // Duel round / rematch: the drops are cleared (DropClearFor)
    LooseTimer looseTimer_;                          // loose armour pieces here (DropsTick)
    bool looseOn_ = false;                           // the timer has its baseline for this match
    uint32_t nextLooseSweep_ = 0;
    uint64_t loosePurged_ = 0;
    std::map<uint8_t, size_t> looted_;               // Survival bots that dropped their weapons, and the armour pieces tried since
    combat::PaintGate lootGate_;
    static constexpr uint32_t kLooseSweepMs = 5000;
    GearPool gearPool_;
    uint32_t nextGearAhead_ = 0;
    uint32_t ownBlob_ = 0;    // the loadout blob of this machine's last own Spawn (client): a change is new gear
    uint8_t chatPhase_ = 0;   // the match phase the chat last saw (MatchPhase)
    // client
    uint32_t hostPeer_ = 0, uploadId_ = 0;
    // Mesh (session/hsm_mesh.h). Client: hostSteam_ is the lobby owner (the only host peer); meshPeers_ the other clients the
    // PeerMap named and their transport peers; meshHearing_ which of them arrive directly. Host: meshMasks_ per
    // client, and the PeerMap goes out when the roster changed.
    uint64_t hostSteam_ = 0;
    bool meshOn_ = false, peerMapDirty_ = false;
    MeshPeers meshPeers_;
    MeshHearing meshHearing_;
    MeshMasks meshMasks_;
    uint32_t meshRx_ = 0, meshDropped_ = 0, meshRelaySkipped_ = 0;   // per health window
    // Mesh v2 (client): first copy wins; a budget per mesh peer; direct copies sent and second copies dropped per window.
    MeshDedupe meshDedupe_;
    std::array<MsgBudget, kMaxFighters> meshBudget_{};
    uint32_t meshDirectTx_ = 0, meshDupes_ = 0;
    // Per-player pings (session/hsm_peer_ping.h). Client: pings_ to the host (keep-alive) and to every mesh peer, pongs_
    // caps the answers; the table goes to the host every kPingTableGapMs. Host: every client's last table.
    bool peerPingOn_ = false;
    // proximity voice
    struct VoiceState {
        voice::ConsciousGate gate;
        uint32_t vitalsAt = 0;          // the last vitals for this entity (0: none yet)
        bool dead = false;
        voice::Reach reach = voice::Reach::Proximity;   // the speaker's own setting, from its last chunk (Voice flags)
        bool noCut = false;             // ...and whether it keeps talking when knocked out
        voice::VoiceRate rate;          // host: per sender; client: per speaker as relayed
    };
    struct VoiceDrops { uint32_t cut = 0, distant = 0, deaf = 0, rate = 0, sender = 0, big = 0, off = 0; };
    game::Voice voice_;
    std::array<VoiceState, voice::kMaxSpeakers> voiceState_{};
    VoiceDrops voiceDrops_;
    game::Voice::CaptureOut voiceOut_;
    uint32_t voiceRelayed_ = 0, voiceVitalsAt_ = 0, voiceCutLogs_ = 0;
    uint32_t voiceMeterUntil_ = 0;   // a menu shows the microphone meter until then
    uint16_t voiceSeq_ = 0;
    bool voiceConfigured_ = false, voiceSteamTried_ = false;
    std::map<std::string, voice::Listen> listen_;   // this player's own mute and volume per speaker, by name, while the game runs
    RegionGuess regionGuess_;                       // what Auto found (RegionTick)
    uint32_t regionPollAt_ = 0;
    bool regionLogged_ = false;
    mutable MatchInfo shownInfo_;                   // ShownInfo's copy while HIDE PLAYER NAMES is on
    // votekick: the client's view of the host's vote; the host's broadcast state
    VoteStateMsg voteState_;
    uint32_t voteSentAt_ = 0;
    bool voteDirty_ = false, voteWasActive_ = false;
    // detours: client tables and counters; host pair keys and the table epoch
    struct DetourStats {
        uint32_t sent = 0, relayed = 0, accepted = 0;
        std::array<uint32_t, 6> rejected{};   // by DetourVerdict
        std::array<uint32_t, 5> refused{};    // by RelayVerdict
    };
    DetourClient detour_;
    PairKeys pairKeys_;
    uint8_t detourEpoch_ = 0;
    bool detourDirty_ = false;
    int detourLoggedEpoch_ = -1;
    DetourStats detourStats_;
    PeerPings pings_;
    PongLimiter pongs_;
    uint32_t nextPingTable_ = 0;
    std::map<uint8_t, PingTableMsg> pingTables_;
    RouteLinks routeLinks_;              // host: every client's last ping table, for the route planner
    RoutePlanner routePlanner_;
    uint32_t nextRoutePlan_ = 0;
    bool routeLogged_ = false;

    MsgBudget hostBudget_{double(kMaxWillies)};   // the client's budget for what the host sends (M3)
    bool welcomed_ = false, snappedOwn_ = false;
    bool hostHasFighter_ = true;   // client: false when the Welcome carried kWelcomeNoHostFighter
    // A fighter was destroyed or spawned this tick (about 60 ms each): the next one waits for the next frame. A Duel
    // round reset did four in one tick (two-player logs 8 and 9: 250 ms).
    bool bodyWork_ = false;
    uint32_t blobRejects_ = 0;      // #4496: refused loadout chunks logged (the first 20)
    hsm::SpawnPace spawnPace_;    // crash family J: fighter spawns on this machine at least spawn_gap_ms apart
    uint32_t paceHeldAt_ = 0;     // when a stand-in (client) or a queued respawn (host) was first held for the gap (0: none held)
    uint32_t paintCensusAtMs_ = 0;   // crash family E1: the last paint queue census handed to the crash log
    uint8_t mySlot_ = 0;
    ReportOffer reportOffer_;                     // another player's report this player may add a log to
    BanList bans_;                                // HSMMod.bans plus the short blocks of kicked players (host)
    bool bansLoaded_ = false, adminsParsed_ = false;
    std::vector<uint64_t> admins_;                // server_admins= (role=server)
    VoteKick vote_;
    std::string voteTargetName_;
    std::vector<std::pair<uint32_t, uint32_t>> pendingDrops_;   // rejected peer, when its connection closes
    static constexpr uint32_t kRejectLingerMs = 1000;
    uint32_t nextConsolePoll_ = 0, nextBanPrune_ = 0;
    std::optional<RejectReason> rejected_;
    std::string rejectedDetail_;               // the Reject's detail (mod rules: what to remove or install)
    // Mod rules (gameplay/mod_rules.h). Client: the report version last sent as ModList. Host: the rule in force, the last
    // SessionMods sent, the challenge ids. Both: the last SessionMods seen (logged).
    uint32_t modListSent_ = ~0u;
    Official modListOfficial_ = Official::Unknown;   // the official-build status that list carried
    SessionModsMsg sessionMods_;
    bool sessionModsSeen_ = false;   // client: a SessionMods came this session (the MODS tab)
    bool sessionModsDirty_ = true;
    uint32_t sessionModsOwnVersion_ = ~0u;
    ModRule hostRule_;
    bool hostRuleSet_ = false;
    uint32_t nextModTick_ = 0, challengeSeq_ = 0;
    std::optional<ModMapMsg> modMapHost_;      // client: the host's modded map (empty path for a stock one) and its pak
    bool modMapChecked_ = false;
    std::string modMapApproved_;               // the host's map path once this machine has the pak: the one non-catalog level a Travel may open
    std::optional<Travel> pendingTravel_;      // a Travel that waits for the pak check
    uint32_t bugHintAt_ = 0;   // when to show the /bug hint (0: not due)
    bool bugHintShown_ = false;
    std::string notice_;   // why the host turned this player away, for the multiplayer page (TakeNotice)        // client: the host's Reject, acted on after the poll loop
    PendingShare pendingShare_;                   // a crash report filed before any session: shared with the next one
    static constexpr size_t kCrashTailBytes = 256u << 10;   // how much of HSMMod.prev.log is read for a crash line
    static constexpr uint32_t kCrashFactsSnapshotMs = 1000;
    bool crashChecked_ = false, autoAttachDue_ = false;
    bool crashFactsLoaded_ = false, crashReportInFlight_ = false, crashReportResolved_ = false;
    uint32_t crashFactsSnapshotAt_ = 0, crashReportRetryAt_ = 0;
    unsigned crashReportAttempts_ = 0;
    int64_t crashLastAt_ = 0;
    std::string crashLine_, crashSignature_, crashLastSig_, crashFactsSnapshotJson_;
    ReportFacts crashFacts_ = UnknownReportFacts();
    std::deque<std::pair<std::string, notices::Msg>> reportHeld_;   // outcomes waiting for the chat or the multiplayer page: the full line, and its notice (ReportOutcomeToPlayer)
    std::string reportStatus_; uint32_t reportStatusSeq_ = 0;   // the last outcome told, for the menu's note
    uint32_t lastReportAt_ = 0; bool reportedOnce_ = false;
    uint32_t sessionGen_ = 0;                     // counts sessions (bumped when one starts and when it ends)
    uint32_t reportSession_ = 0; bool reportIsManual_ = false;   // the session the report in flight was filed in; typed by the player
    LobbyChatGate lobbyGate_;        // incoming lobby chat, a limit per sender
    ChatRateLimiter lobbyChatOut_;   // our own lines from the lobby chat box
    ClientWorld world_;
    BlobStore clientBlobs_;
    BlobAssembler clientAssembler_;
    std::vector<uint8_t> lastUpload_;
    struct XbowJob { UObject* w; int32_t index; uint8_t entity; uint32_t due; };
    std::vector<XbowJob> xbowJobs_;          // crossbows waiting for a settled body (CrossbowTick)
    uint32_t endlessBoltsAt_ = 0, endlessBoltRefills_ = 0;   // One Crossbow: the next quiver check; refills logged (EndlessBoltsTick)
    std::set<uint8_t> xbowHolders_;          // host: the fighters drawn to spawn with one (DrawCrossbows)
    bool xbowChecked_ = false, xbowUsable_ = false;
    uint32_t xbowDraws_ = 0;
    std::vector<uint8_t> changeBytes_;       // client: the passport of a change the host has not answered yet
    LoadoutChangeLimiter changeLimit_, hostChangeLimit_;   // one CHANGE LOADOUT per kLoadoutChangeGapMs on this machine
    uint32_t lobbyPageUntil_ = 0;            // back in the menu with the lobby kept: until when the main menu is to open the lobby page (TakeLobbyPage)
    SlotBench bench_;                        // host: the guests who went back to the lobby, by the travel they left (session/hsm_bench.h)
    std::string benchedFrom_;                // guest: the fight level this machine left for the lobby, until the host's next travel
    std::map<uint8_t, ActorRef> puppets_;
    LevelSpawnGate levelGate_;                   // owner sync: the level's start-up cleanup is over (hsm_level_gate.h)
    uint32_t nextGateProbe_ = 0;
    bool managerProbed_ = false;   // this level's manager seen by ClientGateOpen (its Level Load Delay logged)
    bool pauseLiftArmed_ = false;                    // LiftPauseFromWidgetTick: set per tick, cleared on travel
    uint32_t lastPauseButton_ = 0;                   // PauseReportTick's throttle (ms)
    bool modPauseMatch_ = false;                     // a session match: Esc is the mod's (ModPauseTick)
    bool modPanel_ = false;                          // the mod's pause panel is open
    bool loadoutVisit_ = false;                      // loadout_trial: LOADOUT opened the game's inventory screen; the panel waits out of sight
    UObject* loadoutScreen_ = nullptr; int32_t loadoutScreenIndex_ = 0;   // that screen (OpenLoadoutTrial)
    UObject* loadoutPawn_ = nullptr; int32_t loadoutPawnIndex_ = 0;       // the fighter the player had when it opened
    uint32_t loadoutVisitAt_ = 0;
    uint32_t settingsVisitAt_ = 0, quitDesktopAt_ = 0;   // quitDesktopAt_: QUIT TO DESKTOP left the session, the game closes once the save is back
    bool escPauseEvent_ = false;                     // BlockPauseInput saw the game's pause event (Esc, P, Start)
    bool escBusyWas_[6] = {};                        // last tick's chat, text box, Fetch, lobby page, settings screen and open dropdown (an Esc that closes one is not ours)
    EscPress escPress_;
    uint32_t timeInputBlocked_ = 0, timeReset_ = 0;
    double nextListenerMs_ = 0;
    static constexpr uint32_t kRingOutEveryMs = 3000;   // a volume fires on every overlap; the death takes a moment
    std::unordered_map<uint8_t, uint32_t> ringOutAt_;   // BlockTimeInput, ResetTimeDilation
    bool stockFlowGuard_ = false;                    // GuardStockFlow's hooks block while set (per tick)
    uint32_t stockFlowBlocked_ = 0, unpaused_ = 0;
    bool fenceFight_ = false;                        // GuardFence's post hook re-sets lose condition 3 while set (per level load)
    bool fenceLogged_ = false;                       // its one "fence kept" line per fight
    RecreateLimiter recreate_;                   // owner sync: lost stand-ins, both sides
    SpawnRetry spawnRetry_;                      // client: stand-ins whose spawn failed
    std::set<uint8_t> divergedPuppets_;          // client: stand-ins out of the world, still to be made again
    std::set<uint8_t> lostSlots_;                // host, owner sync: client stand-ins the game destroyed
    std::atomic<UObject*> myWillie_{nullptr};
    UObject* ownBuildActor_ = nullptr;          // TickOwnBuild: the own body the forced build was last put on, and that build
    double ownBuildWeight_ = -1.0;
    std::atomic<int32_t> myWillieIndex_{-1};   // ue::ObjectIndex of myWillie_ when it was stored (MyWillieLive)
    uint32_t hitsBlocked_ = 0;
    struct FnOffset { util::ObjectIdent ident; int32_t off = -1; };   // a parameter offset and the function it was read on
    std::unordered_map<UFunction*, FnOffset> otherActorOffset_, normalImpulseOffset_;
    uint64_t hitJunk_ = 0;   // HitOtherActor: OtherActor slots that held no object
    struct HitClass { util::ObjectIdent ident; HitKind kind; };
    std::unordered_map<UClass*, HitClass> hitKind_;
    std::unordered_map<UObject*, UObject*> fighterOfFrame_;
    enum class SpawnIgnoreState : uint8_t { Outside, InTick, Cached };
    std::vector<UObject*> spawnIgnore_;     // SpawnIgnore, this Tick only
    SpawnIgnoreState spawnIgnoreState_ = SpawnIgnoreState::Outside;
    bool inFight_ = false;          // InFightLevel() cached per tick for the hit hook
    HostLossMonitor hostLoss_{0};
    PeerSilenceMonitor peerSilence_;
    // Crypts (#3199): the host's gather; every machine's view of its clock and its own player's part in it.
    CryptsGather gather_;                            // host
    GatherClock gatherClock_;
    GatherSelf gatherSelf_ = GatherSelf::None;
    std::string battleMap_;                          // host: where the gathered kits fight (and the rematch's gather leads)
    std::map<uint8_t, std::vector<uint8_t>> gatherKits_;   // host: each slot's last kit, dealt at the battle's start
    std::map<uint8_t, std::vector<uint8_t>> freshKits_;   // host: the kit of each slot that brought none (CryptsFreshKit)
    std::vector<uint8_t> gatherKit_, gatherKitSent_; // this machine's last kit read, and the last one sent
    uint32_t gatherClockSentAt_ = 0, kitSnapAt_ = 0, gatherMenuAt_ = 0, kitReadFails_ = 0;
    uint16_t gatherRunSeq_ = 0;                      // client: the gather this machine opened (or waits for)
    bool kitSnapNever_ = true, gatherOpening_ = false, gatherMinuteWarned_ = false;
    crypt::RoomList cryptRooms_;                  // the shared Crypts run's rooms: the host's director's (read by crypts_coop), or the client's received
    crypt::BuiltSet cryptBuilt_;                  // client: which of them are built (CryptRoomsBuilt reports the prefix)
    std::map<uint8_t, uint32_t> cryptWaitLogAt_;  // host: when each waiting client's "waits" line was last logged
    crypt::ReadyTracker cryptReady_;              // host: what each client has built, and who may have a fighter yet (#3846)
    uint16_t cryptAckSent_ = 0;                   // client: the last prefix count sent
    crypt::RunBook runBook_;                      // host: how each player's shared run went (exit, down, items)
    crypt::CryptRunMsg cryptResults_;             // the results of the last shared run (every machine)
    uint32_t cryptResultsAt_ = 0;                 // when this machine started showing them (0: none showing)
    uint8_t kitItems_ = 0;                        // this machine's last kit's carried things, read while alive
    bool graveRun_ = false;                       // the gather is Grave Robbers: exit and death end a player's run, results and the lobby after
    bool coopRun_ = false;                        // the gather is Co-op Crypts (IsCoopCrypts): no clock, each player's own crypt character kept between runs
    std::map<uint8_t, std::vector<uint8_t>> entryKits_;   // host, Co-op Crypts: the crypt character each slot brought in, dealt at the run's start
    crypt::CharSaveOnce coopCharSaved_;           // Co-op Crypts: this machine's character is written once a run
    bool runHostLeft_ = false, runTimeUp_ = false;   // host: why the shared run ended
    uint32_t leaveDueAt_ = 0;                        // host: LeaveSession waits until then for the run's results to go (kHostLeaveGraceMs)
    bool hostEndedRun_ = false;                      // client: the host's results said it left the shared run (MigrateWhenHostGone)
    bool menuAfterResults_ = false;                  // client: the host is gone; the main menu once its results had their time
    bool togetherAlive_ = false;                  // Together: this machine's player was up at the last TogetherTick (kits are read from the living)
    bool tierHeldLogged_ = false;                 // CryptsTierTick: "held at" logged for this run
    uint8_t runTierCap_ = kCryptsTierCap;         // this run's cap: the lobby's Dungeon tier row (CryptsRunCap), read at OpenOwnCrypts
    struct KeyDoor { UObject* obj = nullptr; int32_t index = -1; DoorSpot spot; };
    std::vector<KeyDoor> keyDoors_;               // KeyMarkerTick: the gate doors seen this run while a key was held
    std::string keyHeld_, keyLine_;               // HeldCryptsKey's last answer ("": none); the key marker's chip text
    bool keyLineTold_ = false;                    // this run has had the notice that says what "Locked room not found yet" means
    std::vector<std::string> keyHandSeen_;        // classes seen in a hand this run (logged once each)
    uint32_t keyScanAt_ = 0, keyLockAt_ = 0, keyLineAt_ = 0, keyLogAt_ = 0;
    int keyLoggedDoors_ = -1, keyLoggedLocked_ = -1;
    uint32_t tierLowered_ = 0, tierRoomsAt_ = 0;   // how often a tier above the cap was brought down; when the rooms were last held
    HelloWatch helloWatch_;
    std::set<uint32_t> helloWaiting_;   // peers whose Hello is late but who are still lobby members (logged once)
    ReservationTable reservations_;
    PasswordGate passwordGate_;   // host: wrong tries per SteamID, kept across rejected peers
    std::optional<double> groundOffset_;
    bool foesStopped_ = false;
    int savedFoes_ = -1;
    uint32_t probeSince_ = 0;   // InputProbeTick: when the fight level loaded, 0 once logged
    uint32_t levelLoadedAt_ = 0;
    bool readyHeld_ = false;                         // client: Ready waits for a shared Crypts map's rooms (ReadyHoldTick)
    uint32_t pauseCursorAt_ = 0, pauseCursorFixes_ = 0;
    uint32_t inputFixAt_ = 0, nextHealth_ = 0, nextHello_ = 0, hellosSent_ = 0;
    uint32_t menuInputAt_ = 0;
    bool inputFixRepeat_ = false, pauseMenuWas_ = false, menuInputRepeat_ = false;
    RespawnInputFix respawnInput_;   // #3490: the repeated game-input restores after a respawn of my fighter
    uint32_t lastRespawnAt_ = 0, respawnWatchAt_ = 0, respawnWatchFixes_ = 0, respawnRestores_ = 0, respawnStateLogs_ = 0;
    SpectateCycler spectate_;
    uint8_t spectating_ = 0;
    bool spectateEngaged_ = false;                   // a death entered the spectator path, even before an actor handoff succeeds
    std::atomic<UObject*> spectateBody_{nullptr};   // the dead body of the player while spectating_ (the input hook's swallow, freecam::SwallowLook)
    UObject* spectateActor_ = nullptr;
    int32_t spectateIndex_ = -1;
    uint32_t spectateApplyAt_ = 0, spectateMovedAt_ = 0;
    bool spectateKeyDown_ = false;
    SpectateHandoff spectateHandoff_;                // roster target vs. the actor whose camera handoff succeeded
    uint8_t spectateWaitTarget_ = 0;                 // target currently waiting for a valid actor (log once per target)
    int spectateRestoreFailures_ = 0, spectateHandoffFailures_ = 0;
    freecam::SpectateCam camState_;     // follow / free, the orbit angle and distance (kept across targets, reset on respawn)
    freecam::Bounds freeBounds_;        // where the free camera may fly (ToggleFreeCam)
    std::string freeBoundsLevel_;       // the level the bounds were last logged for
    bool spectateFDown_ = false;
    std::atomic<bool> photoOn_{false};      // the game's photo mode or its gallery is open on my fighter (#2624; PhotoTick): the input hook, the HUD
    std::atomic<bool> photoFree_{false};    // ... and its free camera flies
    std::atomic<uint8_t> photoKey_{uint8_t(freecam::PhotoKey::NoMatch)};   // what the photo mode key does now (PhotoKeyAnswer), for the key's hook
    std::atomic<uint8_t> photoAsk_{0};      // the key did nothing on my fighter: the PhotoKey it met, plus 1 (PhotoTick says why)
    std::atomic<bool> photoCloseAsk_{false};   // the key reached my fighter while photo mode was open
    uint32_t photoClosedAt_ = 0, photoKeyAt_ = 0, photoCloseAt_ = 0;
    int photoCloseTries_ = 0;
    bool photoFreeWas_ = false, photoGuardWas_ = false;
    UObject* photoBody_ = nullptr;      // the fighter it opened on
    int32_t photoBodyIndex_ = -1;
    uint32_t spectateInputAt_ = 0;   // game input last re-asserted while spectating
    int spectateInputRestores_ = 0;
    double spectateLookX_ = 0, spectateLookY_ = 0;   // the look axes the input hook swallowed since the last frame (the controller read's fallback)
    OcclusionTracker tagSight_;                  // name tags: which heads the camera sees (hsm_occlusion.h)
    uint32_t tagTraces_ = 0, tagTraceSince_ = 0; bool tagTraceLogged_ = false;
    // agent bridge / auto-run
    std::array<Held, kAxisCount> held_{};
    bool quitRequested_ = false, automated_ = false;
    const char* quitWhy_ = "agent request";
    uint32_t startedAt_ = 0, quitAfterMs_ = 0, nextAuto_ = 0, lastModeTick_ = 0, lastEarlyPump_ = 0, lastPauseCheck_ = 0, noPawnSince_ = 0;
    std::string autoLevel_;
    std::vector<std::string> mirrorArgs_;           // -hsmmirror as a "mirror on ..." command; empty when not given
    bool mirrorDone_ = false;                       // the mirror came on in this level (turning it off keeps it off)
    uint32_t mirrorSince_ = 0, nextMirror_ = 0;
    // owner sync (both roles)
    game::OwnerStreams streams_;
    game::StandIns standIns_;
    game::Claims claims_;
    game::HitProbe hitProbe_;
    uint8_t probeCursor_ = 0;
    game::FxSync fx_;
    game::EquipSync equip_;
    game::GrabSync grabs_;
    game::ChestLids chests_;   // sync audit item 43
    game::FighterBoxes boxes_;   // #1679
    game::AbyssCoop abyss_;    // sync audit items 36, 37
    game::ObjectSync props_;
    game::Severs severs_;
    game::StandInGore gore_;
    struct OwnerLife { bool aliveSeen = false; uint32_t deadSince = 0; };
    std::map<uint8_t, OwnerLife> lives_;       // host: client fighters as their vitals tell it
    bool ownDeathReported_ = false;
    LifeBook lifeBook_;                                  // host: the Spawn.life of each entity's current body
    std::array<uint8_t, kMaxWillies + 1> clientLife_{};  // client: the life the host's last Spawn named, per entity
    uint32_t staleLife_ = 0;                             // claims and reports dropped for naming an old body
    uint32_t nextKeepAlive_ = 0, streamsDropped_ = 0, claimsRejected_ = 0;
    PoseDeltaLink poseLink_;               // rev 58: key frames held, acknowledgements, per-receiver deltas (protocol/hsm_pose_link.h)
    std::vector<uint8_t> poseKeyMsg_;      // rev 58: the received Pose with its key frame payload (rebuilt from a delta)
    double poseStatsLogMs_ = 0;
    PoseIdentityBook pendingPoseIds_;   // next lease, from the host only, never acknowledged early
    PoseIdentityBook poseIds_;   // rev 57: each fighter's last weapon identity from its pose stream (protocol/hsm_owner.h)
    sync::RemoteGate remoteGate_;                          // the owner's side of RemoteWrite revives
    uint64_t remoteApplied_ = 0, remoteDropped_ = 0;
    sync::TalkGate talkGate_;                              // the host's side of RemoteWrite talk
    uint64_t pressesApplied_ = 0, talksApplied_ = 0;
    uint16_t remoteSeq_ = 0;
    uint32_t spectateOverlaysAt_ = 0;   // the last HideDeathOverlays scan
    int gameScreenSkips_ = 0;   // "game input not restored: the weapon wheel is open" lines (the first 5 a game run)
    int spectateScreensLogged_ = 0;   // "widgets on screen" lines at a spectate start (the first 10 a game run)
    uint32_t timelinesBlocked_ = 0;             // a stand-in's own timeline callbacks blocked (BlockStandInTimeline), per health window
    static constexpr size_t kFrameSamples = 4096;   // 5 s of frames at up to ~800 fps; the rest of a window is not sampled
    std::vector<double> frameMs_, tickMs_;
    std::string stockLogLevel_;                             // ScanStockWillies' list of purged fighters, per level (#2141)
    int stockLogs_ = 0;
    FrameMsgs frameMsgs_;                                   // messages since the last Tick (NoteLongFrame, #1147)
    std::chrono::steady_clock::time_point longFrameWall_{};
    double lastTickMs_ = 0;
    uint32_t longFrameAt_ = 0;
    int longFrameLogs_ = 0;
    std::string longFrameLevel_;
    std::array<uint64_t, kPumpParts> pumpLookups_{};
    std::array<double, kPumpParts> pumpMs_{}, pumpMaxMs_{};   // Timed: per part, this window
    bool sampling_ = false;
    uint64_t vmNsAtWindow_ = 0;
    uint64_t peNsAtWindow_ = 0, peCallsAtWindow_ = 0, peAllAtWindow_ = 0;
    uint64_t lookupsAtWindow_ = 0, lookupMissesAtWindow_ = 0;
};

// Never deleted. Its destructor would run at process exit, after the game has unloaded steam_api64.dll, and the
// transports' Stop() would call into the unloaded DLL: a crash on every quit after a Steam session (public #6, #7).
SessionImpl* g_session = nullptr;
UClass* g_gameModeClass = nullptr;
}  // namespace

bool StartMod(const Config& cfg) {
    if (!Init(cfg.forceUnknownBuild)) return false;
    game::SetStandInGripLock(cfg.standInGripLock);
    game::SetStandInTwoHandPose(cfg.standInTwoHandPose);
    game::SetStandInTwoHandLock(cfg.standInTwoHandLock);
    game::SetStandInHeldSeat(cfg.standInHeldSeat);
    game::SetStandInSheatheKept(cfg.standInSheatheKept);
    game::SetStandInAnimFlags(cfg.standInAnimFlags);
    game::SetStandInMasterSeat(cfg.standInMasterSeat);
    game::SetStandInSwitchedSeat(cfg.standInSwitchedSeat);
    game::SetStandInShieldSeat(cfg.standInShieldSeat);
    game::SetStandInSeatPoints(cfg.standInSeatPoints);
    game::SetStandInTwoHandSettle(cfg.standInTwoHandSettle);
    game::SetStandInTwoHandWelded(cfg.standInTwoHandWelded);
    game::SetStandInAnimDump(cfg.standInAnimDump);
    game::SetStandInSheathNone(cfg.standInSheathNone);
    game::SetStandInScabbardFix(cfg.scabbardFix);
    game::SetStandInPartsOff(cfg.standInPartsOff);
    game::SetStandInArmLimits(cfg.standInArmLimits);
    game::SetFighterBoxFix(cfg.standInBoxFix);
    game::SetAllowBuildMismatch(cfg.allowBuildMismatch);
    game::modrules::Configure(cfg);
    game::SetDirectP2P(cfg.directP2P);
    game::SetLobbyRejoin(cfg.lobbyRejoin);
    report::Configure(cfg.reports, cfg.reportUrl);
    game::modpack::SetConfigured(cfg.modPack);
    discord::Start(cfg.discordPresence, cfg.discordAppId);   // a worker thread; PresenceTick hands it the activity
    update::Start(cfg.updateCheck, cfg.reportUrl);   // a worker thread; the menu page and UpdateNoticeTick show the result
    bans::Start(cfg.reportUrl);   // the server ban list: a worker thread; the cached list is used until it answers
    g_session = new SessionImpl(cfg);
    g_session->ConfigureBenches();
    if (!g_session->Start()) return false;
    if (int port = CmdArgInt(CommandLineUtf8(), "hsmbridge", 0, 1024, 65535)) agent::Start(uint16_t(port));
    // Pump the session from the GameMode's Blueprint tick (game thread, every frame, menus included).
    // Widgets keep ticking while the game is paused: let them pump the agent bridge too, and lift a match's pause.
    HookFunctionsMatching([](const std::string& n) { return n == "Tick"; }, [](UObject*, UFunction*, void*) {
        g_session->LiftPauseFromWidgetTick();
        g_session->LateStreamTick();   // rev 42: late_send, the first widget tick of the frame (after the physics step)
        g_session->PauseReportTick();
        g_session->PumpAgentEarly();
        return false;
    });
    HookFunctionsMatching([](const std::string& n) { return n == "ReceiveTick"; }, [](UObject* obj, UFunction* fn, void* params) {
        NoteGameThread();   // before anything that checks the thread
        if (g_session->IsTickBlocked(obj)) return true;   // a stand-in: never ticks
        static int seenClasses = 0;
        if (!g_gameModeClass && seenClasses < 12) {     // startup diagnostics: which Blueprints tick before the game mode
            static std::vector<UClass*> seen;
            UClass* c = ClassOf(obj);
            if (std::find(seen.begin(), seen.end(), c) == seen.end()) { seen.push_back(c); ++seenClasses; HSM_LOG("session: first tick of %s", ObjectName(reinterpret_cast<UObject*>(c)).c_str()); }
        }
        if (!g_gameModeClass) {
            UClass* c = ClassOf(obj);
            if (!SameNameAscii(ObjectName(reinterpret_cast<UObject*>(c)), kGameModeClass)) { g_session->PumpAgentEarly(); return false; }
            g_gameModeClass = c;
        }
        if (ClassOf(obj) != g_gameModeClass) { g_session->PumpAgentEarly(); return false; }
        float dt = 0.f;
        if (FProperty* p = FindProperty(fn, "DeltaSeconds")) std::memcpy(&dt, static_cast<uint8_t*>(params) + PropertyOffset(p), sizeof dt);
        if (!(dt > 0.f && dt < 1.f)) dt = 1.f / 60.f;
        g_session->ProfilerTick(true);
        NoteGameCarriedOn();
        const auto t0 = std::chrono::steady_clock::now();
        ue::prof::Scope scope("HSMMod session tick", ue::prof::Kind::kMod);
        g_session->Tick(obj, dt);
        const auto spent = std::chrono::steady_clock::now() - t0;
        DiscountHookTime(uint64_t(std::chrono::duration_cast<std::chrono::nanoseconds>(spent).count()));   // reported as the mod tick
        g_session->NoteTickCost(std::chrono::duration<double, std::milli>(spent).count());
        return false;
    });
    // A stand-in's own timelines tick with its TimelineComponents, not with the blocked ReceiveTick. These ones run the
    // Willie's own logic, which on a stand-in is the owner's to run and stream:
    //   Timeline_0/1 (Willie_BP.cpp:29762, 29814), the grip check: with the stand-in's tonus at zero, the hand's constraint
    //     force soon beats its strength and the hand lets go: Set Up Right/Left Hand Weapon with no weapon (a drop, left
    //     floating by the stand-in's gravity-off weapon), Release Grab, or Get Damage on the hand;
    //   Timeline (29750, Wake Up Rate; its end broadcasts Woke Up) and Timeline_10 (29871), waking up: Timeline_10 overwrites
    //     Consciousness and Initial Wake Up State.
    HookFunctionsMatching([](const std::string& n) {
        return n == "Timeline_0__UpdateFunc" || n == "Timeline_1__UpdateFunc" || n == "Timeline__UpdateFunc" ||
               n == "Timeline_10__UpdateFunc" || n == "Timeline_10__FinishedFunc";
    }, [](UObject* obj, UFunction*, void*) { return g_session->BlockStandInTimeline(obj); });
    HookFunctionsMatching([](const std::string& n) {
        return n.rfind("InpActEvt_SloMo_", 0) == 0 || n.rfind("InpActEvt_PhotoMode_", 0) == 0;
    }, [](UObject* obj, UFunction* fn, void*) {
        const bool slowMo = ObjectName(reinterpret_cast<UObject*>(fn)).rfind("InpActEvt_SloMo_", 0) == 0;
        return slowMo ? g_session->BlockTimeInput("slow motion") : g_session->PhotoModeKey(obj);
    });
    HookFunctionsMatching([](const std::string& n) { return n.rfind("InpActEvt_Pause_", 0) == 0; },
                          [](UObject*, UFunction*, void*) { return g_session->BlockPauseInput(); });   // Esc is the mod's panel
    HookFunctionsMatching([](const std::string& n) {   // Arena_Cutting_Map.cpp:54: the drop off the edge
        return n.rfind("BndEvt__Arena_Cutting_Map_TriggerVolume_0_", 0) == 0;
    }, [](UObject*, UFunction* fn, void* params) { return g_session->CuttingRingOut(fn, params); });
    game::cryptscoop::InstallRule();     // the host's shared Crypts: rooms kept, remote players spared (inert until armed)
    game::hands::g_weaponPropId = cfg.weaponPropId;
    game::hands::g_weaponRefusedSpawn = cfg.weaponRefusedSpawn;
    game::hands::g_weaponPickGuard = cfg.weaponPickGuard;   // [mod] weapon_pick_guard
    game::cryptscoop::SetHostSpawns(cfg.cryptsHostSpawns);   // the host fills each room for whichever player walks in
    game::cryptscoop::SetSpawnsLikeGame(cfg.cryptsSpawnsLikeGame);
    game::cryptslayout::InstallRule();   // shared Crypts maps: the dungeon off while a layout is armed
    game::cryptsloot::InstallRule();     // the shared Crypts' loot: the host reads its loot points' products, a client rolls none
    game::cryptsloot::SetLockedGates(cfg.cryptsLockedGates);   // [mod] crypts_locked_gates
    game::cryptslayout::SetNameForm(cfg.cryptsLayoutNames);
    if (!InstallProcessEventHook()) return false;
    HSM_LOG("session: started (%s)", RoleName(cfg.role));
    return true;
}

}  // namespace hsm
