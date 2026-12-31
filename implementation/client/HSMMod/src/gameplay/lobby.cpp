#include "gameplay/lobby.h"
#include "gameplay/game_check.h"
#include "file_hash.h"
#include "gameplay/mod_pack.h"
#include "gameplay/mod_rules.h"
#include "hsm_protocol.h"
#include "log.h"
#include "match/hsm_build_card.h"
#include "match/hsm_mode_merge.h"
#include "session/hsm_build.h"
#include "session/hsm_game_build.h"
#include "net/global_bans.h"
#include "session/hsm_password.h"
#include "session/hsm_version_refusal.h"
#include "session/hsm_player_limit.h"
#include "session/hsm_player_names.h"
#include "steam/hsm_steam_result.h"
#include "ue/engine.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>

namespace hsm::game {
namespace {
#ifdef HSM_TESTBENCH
constexpr const char* kLobbyNamePrefix = "[TEST] ";
#else
constexpr const char* kLobbyNamePrefix = "";
#endif
// Parses a decimal int from Steam key/value data; anything else (empty, garbage, overflow) gives the fallback.
int IntOr(const std::string& s, int fallback) {
    if (s.empty() || s.size() > 6) return fallback;
    char* end = nullptr; long v = std::strtol(s.c_str(), &end, 10);
    return end && *end == 0 ? int(v) : fallback;
}
}  // namespace
#ifndef HSM_GIT_DESCRIBE
#define HSM_GIT_DESCRIBE ""
#endif
// The version, the commit build.sh saw and the SHA-256 of this DLL's own file (session/hsm_build.h). Worked out once: the
// first call reads the DLL (a few MB; mod.cpp makes it on the worker thread at startup, before any session).
std::string ModBuild() {
    static const std::string build = ModBuildString(kModVersion, HSM_GIT_DESCRIBE, OwnBinaryHash());
    return build;
}
namespace {
bool g_allowBuildMismatch = false;
}  // namespace
void SetAllowBuildMismatch(bool on) { g_allowBuildMismatch = on; }
bool g_directP2P = false;
void SetDirectP2P(bool on) { g_directP2P = on; }
bool g_lobbyRejoin = true;
void SetLobbyRejoin(bool on) { g_lobbyRejoin = on; }
bool AllowBuildMismatch() { return g_allowBuildMismatch; }

int SteamBuild() {
    static int known = 0;
    if (known) return known;
    known = steam::AppBuildId();
    if (known) {
        const SteamBuildCheck c = CheckSteamBuild(known);
        if (c == SteamBuildCheck::Verified) HSM_LOG("game: Half Sword Steam build %d (the build this HSMMod was checked on)", known);
        else
            HSM_LOG("game: Half Sword Steam build %d (%s than %d, the build this HSMMod was checked on%s)", known,
                    c == SteamBuildCheck::Older ? "older" : "newer", kVerifiedSteamBuild,
                    c == SteamBuildCheck::Older ? ": update the game in Steam" : "; the game check says what it changed");
    }
    return known;
}

std::string GameBuildNotice() {
    std::string notice = SteamBuildNotice(SteamBuild());
    if (const std::string changed = GameCheckNotice(SteamBuild()); !changed.empty()) notice += (notice.empty() ? "" : "\n") + changed;
    return notice;
}

namespace {
std::string BuildKeyHex() { char b[32]; std::snprintf(b, sizeof b, "%016llx", (unsigned long long)ue::BuildKey()); return b; }
std::string ProtocolStr() { return std::to_string(int(kProtocolRevision)); }
}  // namespace

// For the log: a friends lobby is never in the public list, so a report of "they could not find my lobby" needs this.
static const char* LobbyTypeKey(steam::LobbyType t) {
    switch (t) {
        case steam::LobbyType::Public: return "public";
        case steam::LobbyType::FriendsOnly: return "friends";
        case steam::LobbyType::Private: return "private";
        default: return "invisible";
    }
}

void Lobby::SetStatus(const std::string& s) {
    if (s == status_) return;
    status_ = s; HSM_LOG("lobby: %s", s.c_str());
}

static uint64_t BallotTime() {
    using namespace std::chrono;
    return uint64_t(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

// Separate reliable channel. A ticket is at least two bytes. A single 1 means
// the sender has received Steam's approval for our ticket.
static constexpr int kLicenseChannel = 259;

bool Lobby::LocalLicense() {
    if (steam::Licensed()) return true;
    Leave();
    SetStatus("Multiplayer requires Steam online and a valid Half Sword license. Launch Half Sword from Steam.");
    return false;
}

bool Lobby::Verified(steam::SteamId id) const {
    const auto it = licenses_.find(id);
    return it != licenses_.end() && it->second.Allowed();
}

void Lobby::ReleaseLicense(steam::SteamId id, steam::License& p) {
    if (p.released) return;
    p.released = true;
    if (p.begun) steam::EndLicense(id);
    if (p.handle) steam::CancelTicket(p.handle);
    p.begun = false;
    p.handle = 0;
    p.ticket.clear();
    steam::CloseSession(id);
}

void Lobby::SyncLicenses(steam::SteamId lobby) {
    const auto ids = steam::LobbyMembers(lobby);
    std::erase_if(licenses_, [&](auto& entry) {
        if (std::find(ids.begin(), ids.end(), entry.first) != ids.end()) return false;
        ReleaseLicense(entry.first, entry.second);
        return true;
    });
    for (auto id : ids) {
        if (!id || id == steam::MySteamId() || licenses_.contains(id)) continue;
        auto& p = licenses_[id];
        p.started = BallotTime();
        p.handle = steam::IssueTicket(p.ticket);
        if (!p.handle) p.failed = true;
    }
}

void Lobby::LicenseTick() {
    const auto now = BallotTime();
    if (now >= nextLicenseCheck_) {
        nextLicenseCheck_ = now + 1000;
        if (!LocalLicense()) return;
    }
    std::vector<steam::Message> messages;
    steam::Receive(kLicenseChannel, messages, 64);
    for (auto& m : messages) {
        auto it = licenses_.find(m.from);
        if (it == licenses_.end() || it->second.failed) continue;
        it->second.Receive(m.data, [&](const auto& ticket) { return steam::BeginLicense(m.from, ticket); });
    }
    bool changed = false;
    for (auto& [id, p] : licenses_) {
        if (p.failed && !p.released) {
            HSM_LOG("license: rejected %llu after %llu ms", (unsigned long long)id, (unsigned long long)(now - p.started));
            ReleaseLicense(id, p);
            changed = true;
        }
        if (p.Allowed() && !p.admitted) {
            p.admitted = true;
            changed = true;
            HSM_LOG("license: verified %llu", (unsigned long long)id);
        }
    }
    const auto owner = verifyingHost_ ? steam::LobbyOwner(joining_) : owner_;
    if (verifyingHost_) {
        if (owner && licenses_.contains(owner) && !licenses_.at(owner).failed) {
            if (!Verified(owner)) return;
            verifyingHost_ = false;
            const auto lobby = joining_;
            joining_ = 0;
            Enter(lobby);
            return;
        }
    } else if (owner == steam::MySteamId() || Verified(owner) || steam::LobbyOwner(lobby_) != owner) {
        if (changed) RefreshMembers();
        return;
    }
    Leave();
    SetStatus("Steam could not verify the host's Half Sword license. Try joining again.");
}

// Steam can initialise before sign-in. Keep the one-shot launch request until sign-in,
// a newer lobby action or the restart deadline. TakeRejoin also checks the file's own expiry.
void Lobby::CheckLaunchJoin(bool cancel) {
    if (launchChecked_) return;
    const auto now = BallotTime();
    if (!launchUntil_) launchUntil_ = now + kRejoinWindowS * 1000;
    if (!cancel && now <= launchUntil_) {
        if (state_ == State::Offline || now < nextLaunchCheck_) return;
        nextLaunchCheck_ = now + 1000;
        if (!steam::LoggedOn() || !steam::MySteamId()) return;
    }

    launchChecked_ = true;
    RejoinFile rejoin;
    const bool rejoinWanted = modrules::TakeRejoin(rejoin);   // discard it even on cancellation or a newer invite
    if (cancel || now > launchUntil_ || state_ != State::Idle) return;
    const std::string id = steam::LaunchConnectLobby();
    if (!id.empty()) Join(std::strtoull(id.c_str(), nullptr, 10));
    else if (rejoinWanted) {
        rejoinLobby_ = steam::SteamId(rejoin.lobby);
        HSM_LOG("lobby: back after the restart: joining lobby %llu again", (unsigned long long)rejoin.lobby);
        Join(rejoinLobby_, rejoin.password);
    }
}

void Lobby::Tick() {
    if (state_ == State::Offline) {
        if (!steam::Init()) {
            CheckLaunchJoin();   // expire the request even if Steam never starts
            SetStatus("Steam isn't running for the game: open Steam, then start Half Sword from your Steam library (not as administrator)");
            return;
        }
        if (g_directP2P) HSM_LOG("lobby: direct_p2p=1: %s", steam::AllowDirectP2P(true) ? "direct paths allowed with every lobby member (addresses shared)"
                                                                                  : "could not be set (no SetGlobalConfigValueInt32); the Steam default stays");
        steam::InitRelay();
        state_ = State::Idle;
        SetStatus("Not in a lobby");
    }
    steam::Tick();
    const auto now = BallotTime();
    for (auto& [id, p] : licenses_) p.Expire(now);
    steam::Event e;
    while (steam::Poll(e)) {
        switch (e.kind) {
            case steam::Event::TicketReady:
                for (auto& [id, p] : licenses_) {
                    if (!e.a || p.handle != e.a || p.failed || p.sent) continue;
                    p.sent = e.result == steam::kResultOK && steam::Send(id, kLicenseChannel, p.ticket.data(), uint32_t(p.ticket.size()), steam::kReliable);
                    p.ticket.clear();
                    if (!p.sent) p.failed = true;
                }
                break;
            case steam::Event::LicenseResult:
                if (auto it = licenses_.find(e.user); it != licenses_.end() && it->second.begun) {
                    auto& p = it->second;
                    p.Validate(e.result);
                    HSM_LOG("license: Steam validation for %llu response=%d", (unsigned long long)e.user, e.result);
                    const uint8_t ack = 1;
                    if (!p.failed && !steam::Send(e.user, kLicenseChannel, &ack, 1, steam::kReliable)) p.failed = true;
                }
                break;
            case steam::Event::LobbyCreated:
                if (!e.ok) { state_ = State::Idle; SetStatus("Could not create lobby: " + steam::ResultText(e.result)); break; }
                state_ = State::Idle;
                if (!LocalLicense() || steam::LobbyOwner(e.lobby) != steam::MySteamId()) { steam::LeaveLobby(e.lobby); break; }
                steam::SetLobbyData(e.lobby, "hsm_proto", ProtocolStr());
                steam::SetLobbyData(e.lobby, "hsm_build", BuildKeyHex());
                if (SteamBuild()) steam::SetLobbyData(e.lobby, "hsm_sbuild", std::to_string(SteamBuild()));   // pre51: the content build too
                steam::SetLobbyData(e.lobby, "hsm_ver", kModVersion);
                steam::SetLobbyData(e.lobby, "hsm_bh", BuildHashOf(ModBuild()));   // the browser marks a host on another build "needs <version>" (LobbyBuildReason)
                steam::SetLobbyData(e.lobby, "name", LobbyTitleNow());
                if (RegionKnown(region_)) steam::SetLobbyData(e.lobby, "hsm_region", RegionKey(region_));
                HSM_LOG("lobby: created as \"%s\" type=%s region=%s", LobbyTitleNow().c_str(), LobbyTypeKey(type_), RegionKey(region_));
                steam::SetLobbyData(e.lobby, "state", "menu");
                steam::SetLobbyData(e.lobby, "hsm_srv", server_ ? "1" : "0");
                steam::SetLobbyData(e.lobby, "hsm_max", std::to_string(maxPlayers_));
                steam::SetLobbyData(e.lobby, "hsm_lock", "0");
                // A new lobby starts with Clear ground every 2 min and Midday (match/hsm_match.h); the keys are written now because the
                // others come only with the first change of a setting. hsm_clr is the whole minutes an older build reads.
                steam::SetLobbyData(e.lobby, "hsm_clrs", std::to_string(kClearGroundDefaultS));
                steam::SetLobbyData(e.lobby, "hsm_clr", std::to_string(ClearGroundWireMin(kClearGroundDefaultS)));
                steam::SetLobbyData(e.lobby, "hsm_tod", std::to_string(int(TimeOfDay::Midday)));
                Enter(e.lobby);
                break;
            case steam::Event::LobbyEntered:
                if (verifyingHost_ && e.lobby == joining_) break;
                if (state_ == State::Creating) break;    // our own new lobby: entered before LobbyCreated sets its data
                if (state_ == State::InLobby && lobby_ == e.lobby) break;
                // An enter for a lobby we are no longer joining (a late answer after Leave or a second invite) would
                // otherwise drop us into it, or reset a join in progress. Fix from CSLewin's PR #1.
                if (state_ != State::Joining || e.lobby != joining_) {
                    if (e.ok) steam::LeaveLobby(e.lobby);
                    HSM_LOG("lobby: ignored stale enter lobby=%llu", (unsigned long long)e.lobby);
                    break;
                }
                joining_ = 0;
                if (!e.ok) { state_ = State::Idle; SetStatus("Could not join lobby (full or closed)"); break; }
                if (state_ != State::InLobby || lobby_ != e.lobby) {
                    LobbyListing l = Describe(e.lobby);
                    if (l.switchable && (!l.pack.any() || modpack::Check(l.pack).verdict == PackVerdict::Ok)) {   // the rule refuses mods a restart can turn off: ask
                        steam::LeaveLobby(e.lobby); state_ = State::Idle;
                        SetStatus("This lobby needs some of your mods off: restart?");
                        switchAsk_ = SwitchAsk{e.lobby, l.name, l.ruleText, l.plan, false, false, {}};
                        break;
                    }
                    if (!l.compatible) { steam::LeaveLobby(e.lobby); state_ = State::Idle; SetStatus(l.modsText.empty() ? "Cannot join: " + l.reason : l.modsText); break; }
                    if (l.pack.any()) {   // the host's modpack: this machine must have exactly it (nothing is downloaded)
                        const PackCheck pc = modpack::Check(l.pack);
                        modpack::LogJoinCheck(l.pack, pc);
                        if (pc.verdict != PackVerdict::Ok) { steam::LeaveLobby(e.lobby); state_ = State::Idle; SetStatus(PackJoinLine(l.pack, pc)); break; }
                    }
                    if (l.locked && passwordLobby_ != e.lobby) {   // an invite or a friend's Join Game: no password was typed yet
                        steam::LeaveLobby(e.lobby); state_ = State::Idle;
                        SetStatus("This lobby needs a password");
                        AskPassword(e.lobby);
                        break;
                    }
                    joining_ = e.lobby;
                    if (!LocalLicense()) break;
                    verifyingHost_ = true;
                    SyncLicenses(joining_);
                    SetStatus("Verifying the host's Half Sword license with Steam...");
                    AskBack(e.lobby, l.name, l.ruleText, l.back);   // mods off for another lobby that this one takes
                }
                break;
            case steam::Event::LobbyMembersChanged:
            case steam::Event::LobbyDataChanged:
                // Steam may already list the same account again by the time we
                // drain a leave and rejoin. Never carry its old approval over.
                if (e.kind == steam::Event::LobbyMembersChanged && (e.a & 30) &&
                    e.lobby == (verifyingHost_ ? joining_ : lobby_)) {
                    if (auto it = licenses_.find(e.user); it != licenses_.end()) {
                        ReleaseLicense(e.user, it->second);
                        licenses_.erase(it);
                    }
                }
                if (verifyingHost_ && e.lobby == joining_) SyncLicenses(joining_);
                if (e.lobby == lobby_ && InLobby()) {
                    SyncLicenses(lobby_);
                    RefreshMembers();
                    if (InLobby() && e.kind == steam::Event::LobbyDataChanged) RuleTick();
                }
                break;
            case steam::Event::JoinRequested:
                if (e.lobby && e.lobby != lobby_) { Leave(); Join(e.lobby); }
                break;
            case steam::Event::LobbyList: {
                listings_.clear();
                for (steam::SteamId id : e.lobbies) if (LobbyListing l = Describe(id); !l.banned) listings_.push_back(std::move(l));
                std::stable_sort(listings_.begin(), listings_.end(), [](const LobbyListing& a, const LobbyListing& b) { return a.compatible > b.compatible; });
                SetStatus(e.ok ? std::to_string(listings_.size()) + " public lobbies found" : "Could not list lobbies: " + steam::ResultText(e.result));
                break;
            }
            case steam::Event::SessionRequest: {   // a (re)opened session from a lobby member must be accepted again
                bool member = false;
                if (InLobby() || verifyingHost_) {
                    SyncLicenses(verifyingHost_ ? joining_ : lobby_);
                    member = licenses_.contains(e.user) && !licenses_.at(e.user).failed;
                }
                if (member) steam::AcceptSession(e.user);
                HSM_LOG("lobby: networking session request from %s %s", steam::PersonaName(e.user).c_str(), member ? "accepted" : "ignored (not in our lobby)");
                break;
            }
            case steam::Event::SessionFailed:
                HSM_LOG("lobby: networking session with %s failed (reason %u: %s)", steam::PersonaName(e.user).c_str(), e.a, e.text.c_str());
                break;
            case steam::Event::LobbyChat:
                if (e.lobby == lobby_ && InLobby() && (e.user == steam::MySteamId() || Verified(e.user)) && onChat) onChat(e.user, e.text);
                break;
        }
    }
    CheckLaunchJoin();   // a fresh JoinRequested callback takes priority
    if (InLobby() || verifyingHost_) LicenseTick();
    StrandTick();
    if (InLobby() && (vote_.view.result != ModeBallot::Result::None || !sentBallot_.empty())) TickModeVote();
}

// Public #4296: a host lost its internet for 20 s. Steam dropped it from the lobby and named another member the owner;
// the others carried on with that one. When the connection came back the old host's lobby showed nobody (Steam lists no
// members and no owner of a lobby we are not in), yet the mod still thought it hosted, and its lobby data writes failed
// every second until the player left by hand. Now: left out like that for kStrandConfirmMs with Steam signed in, leave
// and join the same lobby again, as a client of its owner now (the owner's reserved slot takes a client back).
void Lobby::StrandTick() {
    if (!g_lobbyRejoin || state_ != State::InLobby) return;
    if (server_ && owner_ == steam::MySteamId()) return;   // a role=server machine is no player: it never joins as one
    const uint64_t now = uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
    if (now - strandCheckAt_ < 1000) return;
    strandCheckAt_ = now;
    const std::vector<steam::SteamId> ids = steam::LobbyMembers(lobby_);
    const bool listed = std::find(ids.begin(), ids.end(), steam::MySteamId()) != ids.end();
    const steam::SteamId owner = steam::LobbyOwner(lobby_);
    const bool up = steam::LoggedOn();
    if (up != steamUp_) { steamUp_ = up; HSM_LOG("lobby: Steam %s", up ? "is signed in again" : "is not signed in (the connection to Steam dropped)"); }
    const StrandStep step = strand_.Tick(lobby_, listed, owner, up, uint32_t(now));
    if (step != StrandStep::Rejoin && step != StrandStep::GaveUp) return;
    const steam::SteamId lobby = lobby_;
    const std::string password = password_;   // Leave forgets it
    HSM_LOG("lobby: Steam left this machine out of lobby %llu (%zu member(s) listed, owner %s, we %s): %s",
            (unsigned long long)lobby, ids.size(), owner ? steam::PersonaName(owner).c_str() : "none", IsHost() ? "hosted it" : "were a client",
            step == StrandStep::Rejoin ? "leaving it and joining it again" : "left out again soon after joining it again: leaving it");
    Leave();
    if (step == StrandStep::Rejoin) Join(lobby, password);
    else SetStatus("Could not get back into the lobby");
    if (onStranded) onStranded(step == StrandStep::Rejoin);
}

LobbyListing Lobby::Describe(steam::SteamId lobby) const {
    LobbyListing l; l.id = lobby;
    l.name = steam::LobbyData(lobby, "name"); l.map = steam::LobbyData(lobby, "map"); l.mode = steam::LobbyData(lobby, "mode");
    l.scenario = ScenarioFromKey(steam::LobbyData(lobby, "hsm_scen"));   // peer-written: a value that is no scenario reads Standard
    l.region = LobbyRegion(steam::LobbyData(lobby, "hsm_region"));   // peer-written: only a region this build lists counts
    const std::vector<steam::SteamId> members = steam::LobbyMembers(lobby);
    const bool server = steam::LobbyData(lobby, "hsm_srv") == "1";
    l.players = int(members.size()) - (server && !members.empty() ? 1 : 0);
    l.maxPlayers = ParsePlayerLimit(steam::LobbyData(lobby, "hsm_max"));   // peer-written; an old lobby has none: 8
    std::string proto = steam::LobbyData(lobby, "hsm_proto"), build = steam::LobbyData(lobby, "hsm_build");
    l.banned = bans::Banned(steam::LobbyOwner(lobby));   // Steam names the owner once the lobby is joined, and often in the list
    if (proto.empty()) l.reason = "not a HalfSwordMP lobby";
    else if (l.banned) l.reason = "the host is banned from HalfSwordMP";
    else if (proto != ProtocolStr()) l.reason = VersionLobbyReason(steam::LobbyData(lobby, "hsm_ver"), kModVersion);   // who is behind (#3073)
    else if (build != BuildKeyHex()) l.reason = "different game version";
    else if (std::string bwhy = modrules::Enabled() ? LobbyBuildReason(steam::LobbyData(lobby, "hsm_ver"), steam::LobbyData(lobby, "hsm_bh"), kModVersion, ModBuild(), g_allowBuildMismatch) : std::string(); !bwhy.empty())
        l.reason = bwhy;   // the host's join gate (CheckJoinBuild) would refuse this DLL: say which release to install before anyone tries
    else if (std::string why = LobbySteamBuildReason(SteamBuild(), ParseSteamBuild(steam::LobbyData(lobby, "hsm_sbuild"))); !why.empty())
        l.reason = why;   // same exe, other content (session/hsm_game_build.h); peer-written: parsed strictly
    else if (LobbyIsFull(l.players, l.maxPlayers) && std::find(members.begin(), members.end(), steam::MySteamId()) == members.end())
        l.reason = "lobby full";   // a full lobby we are already in is not full to us
    l.locked = steam::LobbyData(lobby, "hsm_lock") == "1";
    l.pack = ReadLobbyPack(steam::LobbyData(lobby, "hsm_pack"), steam::LobbyData(lobby, "hsm_packv"), steam::LobbyData(lobby, "hsm_packh"));   // peer-written: validated
    if (!proto.empty()) {   // mod rules: the lobby's rule against this machine's own report (the host checks again after the join)
        const ModRule rule = DecodeLobbyRule({steam::LobbyData(lobby, kLobbyModRuleKey), steam::LobbyData(lobby, kLobbyBlockHseKey),
                                              steam::LobbyData(lobby, kLobbyModOfficialKey), steam::LobbyData(lobby, kLobbyModListKey),
                                              steam::LobbyData(lobby, kLobbyClassesKey)});   // peer-written: DecodeLobbyRule reads it strictly
        const LobbyModView v = ViewLobbyRule(rule, modrules::OwnAsGuest(), modrules::OwnOfficial());
        l.mods = v.tag;   // names "HS Enhancer ok" when the host allows it, so nobody joins one by accident
        l.ruleText = RuleSummary(rule);
        if (modrules::Enabled() && !v.reason.empty()) {   // mod_rules=0: no pre-check here, the host still decides
            l.modsText = v.text;
            const bool onlyMods = l.reason.empty();
            if (onlyMods) l.reason = v.reason;
            // What a restart with some mods off would fix (session/hsm_mod_switch.h). Not for the lobby this game restarted
            // for already, and not where an unofficial build is the trouble: no restart helps there.
            if (onlyMods && lobby != rejoinLobby_ && !(rule.officialOnly && modrules::OwnOfficial() == Official::No)) l.plan = PlanSwitch(rule, modrules::OwnAsGuest());
            l.switchable = onlyMods && l.plan.Switchable();
        }
        // Mods off for another lobby, and this one takes them all: a restart brings them back (session/hsm_mod_switch.h).
        if (modrules::Enabled() && l.reason.empty() && !(rule.officialOnly && modrules::OwnOfficial() == Official::No))
            if (const ModReport* full = modrules::OwnBeforeSwitch())
                l.back = PlanBack(rule, *full, modrules::Own(), modrules::HseLockedForLobby(), modrules::HseKeysHoldable());
    }
    l.compatible = l.reason.empty();
    return l;
}

void Lobby::Host(steam::LobbyType type, bool server) {
    CancelLaunchJoin();
    if (!server && onlineBlock) if (const std::string why = onlineBlock(hostClasses, modrules::HostRule(*this).blockHse, ClassPowerPoints(kClassPowerDefault)); !why.empty()) { SetStatus(why); return; }
    if (state_ != State::Idle || !LocalLicense()) return;
    password_.clear(); passwordLobby_ = 0; askLobby_ = 0; askNote_.clear();
    type_ = type; server_ = server; state_ = State::Creating; SetStatus("Creating lobby...");
    steam::CreateLobby(type, maxPlayers_ + (server ? 1 : 0));
}

ModRule Lobby::RoomRule(bool* named) const {
    const std::string rule = InLobby() ? steam::LobbyData(lobby_, kLobbyModRuleKey) : std::string();
    if (named) *named = !rule.empty();
    if (rule.empty()) return NoRule();
    return DecodeLobbyRule({rule, steam::LobbyData(lobby_, kLobbyBlockHseKey), steam::LobbyData(lobby_, kLobbyModOfficialKey),
                            steam::LobbyData(lobby_, kLobbyModListKey), steam::LobbyData(lobby_, kLobbyClassesKey)});   // peer-written: DecodeLobbyRule reads it strictly
}

bool Lobby::ServerLobby() const { return InLobby() && steam::LobbyData(lobby_, "hsm_srv") == "1"; }

int Lobby::PlayerCount() const { return int(members_.size()) - (ServerLobby() && !members_.empty() ? 1 : 0); }

bool Lobby::NameTagsOff() const { return InLobby() && !Progression() && steam::LobbyData(lobby_, "hsm_ntag") == "0"; }
bool Lobby::Locked() const { return InLobby() && steam::LobbyData(lobby_, "hsm_lock") == "1"; }

const std::string& Lobby::Password() const {
    static const std::string none;
    return passwordLobby_ && passwordLobby_ == lobby_ && InLobby() ? password_ : none;
}

void Lobby::SetPassword(const std::string& password) {
    if (!IsHost()) return;
    password_ = CleanPassword(password); passwordLobby_ = password_.empty() ? 0 : lobby_;
    steam::SetLobbyData(lobby_, "hsm_lock", password_.empty() ? "0" : "1");   // only whether, never the password
}

void Lobby::RememberPassword(const std::string& password) {
    if (!InLobby() || IsHost()) return;
    password_ = CleanPassword(password); passwordLobby_ = password_.empty() ? 0 : lobby_;
}

void Lobby::AskPassword(steam::SteamId lobby, const std::string& note) { CancelLaunchJoin(); askLobby_ = lobby; askNote_ = note; }

void Lobby::AskBack(steam::SteamId lobby, const std::string& name, const std::string& ruleText, const BackPlan& b) {
    if (!b.Any() || lobby == backDeclined_ || switchAsk_.lobby) return;
    HSM_LOG("lobby: this lobby takes the mods this game has off: offering a restart with %s", BackWords(b).c_str());
    SwitchAsk ask; ask.lobby = lobby; ask.name = name; ask.ruleText = ruleText; ask.rejoin = true; ask.back = true; ask.backPlan = b;
    switchAsk_ = ask;
}

bool Lobby::ConfirmSwitch() {
    const SwitchAsk ask = switchAsk_;
    switchAsk_ = SwitchAsk{};
    if (!ask.lobby) return false;
    const std::string words = ask.back ? BackWords(ask.backPlan) : SwitchWords(ask.plan);
    HSM_LOG("lobby: restarting with %s for %s (%s)", words.c_str(), ask.name.empty() ? "a lobby" : ask.name.c_str(), ask.ruleText.c_str());
    if (ask.back) {
        if (!modrules::ModsBackForNextGame(ask.backPlan.lockHse)) { SetStatus("Could not set up the restart (see HSMMod.log)"); return false; }
    } else if (!modrules::TurnOffForNextGame(ask.plan.modsTxt, ask.plan.exeDlls, ask.plan.paks, ask.plan.lockHse)) { SetStatus("Could not turn the mods off (see HSMMod.log)"); return false; }
    RejoinFile r;
    r.lobby = ask.lobby;
    r.until = uint64_t(std::time(nullptr)) + kRejoinWindowS;
    if (passwordLobby_ == ask.lobby) r.password = password_;   // typed for this lobby, or remembered from its host
    if (!modrules::WriteRejoin(r)) HSM_LOG("lobby: could not write the rejoin file: the lobby has to be joined by hand after the restart");
    if (!restartGame || !restartGame()) { SetStatus("Could not restart the game: start it again yourself, then join"); return false; }
    SetStatus("Restarting with " + words + "...");
    return true;
}

// The host changed this lobby's mod rule while we are in it (lobby data): everyone hears, and a member whose mods no longer
// fit is offered the restart, inside the host's grace (kModRuleGraceMs). The first rule named after Enter is the one we
// joined under, not a change.
void Lobby::RuleTick() {
    bool named = false;
    const ModRule rule = RoomRule(&named);
    if (!named) return;
    if (!lastRuleNamed_) { lastRuleNamed_ = true; lastRule_ = rule; return; }
    if (rule == lastRule_) return;
    lastRule_ = rule;
    HSM_LOG("lobby: the host changed the mod rules: %s", RuleSummary(rule).c_str());
    if (IsHost()) return;   // the host's own change: its chat line says so
    if (onRuleChanged) onRuleChanged("Host changed mods: " + RuleSummary(rule));
    if (!modrules::Enabled() || switchAsk_.lobby) return;
    if (lobby_ != rejoinLobby_) {
        const SwitchPlan plan = PlanSwitch(rule, modrules::OwnAsGuest());
        if (plan.Switchable()) { switchAsk_ = SwitchAsk{lobby_, steam::LobbyData(lobby_, "name"), RuleSummary(rule), plan, true, false, {}}; return; }
    }
    // Looser now: the mods this game has off for another lobby may all fit (Describe's back, for a rule change).
    if (rule.officialOnly && modrules::OwnOfficial() == Official::No) return;
    if (const ModReport* full = modrules::OwnBeforeSwitch())
        AskBack(lobby_, steam::LobbyData(lobby_, "name"), RuleSummary(rule), PlanBack(rule, *full, modrules::Own(), modrules::HseLockedForLobby(), modrules::HseKeysHoldable()));
}

int Lobby::MaxPlayers() const { return InLobby() ? ParsePlayerLimit(steam::LobbyData(lobby_, "hsm_max")) : maxPlayers_; }

void Lobby::SetMaxPlayers(int n) {
    if (!IsHost()) return;
    maxPlayers_ = ClampPlayerLimit(n, PlayerCount());
    steam::SetLobbyMemberLimit(lobby_, maxPlayers_ + (ServerLobby() ? 1 : 0));   // an old steam_api64 lacks it: the host's Hello check still holds
    steam::SetLobbyData(lobby_, "hsm_max", std::to_string(maxPlayers_));
}

void Lobby::Join(steam::SteamId lobby, const std::string& password) {
    CancelLaunchJoin();
    if (state_ != State::Idle || !lobby || !LocalLicense()) return;
    if (onlineBlock) {
        const ModRule r = DecodeLobbyRule({steam::LobbyData(lobby, kLobbyModRuleKey), steam::LobbyData(lobby, kLobbyBlockHseKey), "", "",
                                           steam::LobbyData(lobby, kLobbyClassesKey)});   // peer-written: read strictly
        // A lobby that blocks HS Enhancer: once in, Describe offers the restart that locks it (LobbyEntered). Refused
        // here only where none comes: the lobby this game restarted for already, or no pre-check (mod_rules=0).
        const bool lockLater = modrules::Enabled() && lobby != rejoinLobby_;
        const double power = ClassPowerPoints(IntOr(steam::LobbyData(lobby, "hsm_cpow"), kClassPowerDefault));   // the host's class power limit
        if (const std::string why = onlineBlock(r.classes, r.blockHse && !lockLater, power); !why.empty()) { SetStatus(why); return; }
    }
    password_ = CleanPassword(password); passwordLobby_ = password_.empty() ? 0 : lobby;
    askLobby_ = 0; askNote_.clear();
    joining_ = lobby; state_ = State::Joining; SetStatus("Joining lobby...");
    steam::JoinLobby(lobby);
}

void Lobby::Enter(steam::SteamId lobby) {
    vote_ = {}; sentBallot_.clear(); nextVotePoll_ = clearVoteAt_ = answerSerial_ = 0;
    lobby_ = lobby; state_ = State::InLobby; owner_ = steam::LobbyOwner(lobby);
    if (!owner_ || (!IsHost() && !Verified(owner_))) { Leave(); SetStatus("Could not verify the lobby owner"); return; }
    steam::SetMemberData(lobby_, "hsm_ver", kModVersion);
    steam::SetMemberData(lobby_, "hsm_mod", ModBuild());   // the lobby names every other player on another build
    steam::SetMemberData(lobby_, "hsm_nick", nickname_);   // "": no nickname, the Steam name shows
    if (onEnterCard) onEnterCard();
    if (myCard) steam::SetMemberData(lobby_, "hsm_card", myCard());
    if (myRuleSheet) steam::SetMemberData(lobby_, "hsm_sheet", myRuleSheet());
    officialSent_.clear();
    SetOfficial(modrules::OwnOfficial());   // mod rules: the update check's verdict on this DLL (LobbyTick updates it)
    lastRule_ = RoomRule(&lastRuleNamed_);   // the rule we joined under; RuleTick tells of changes from here
    steam::SetRichPresence("connect", "+connect_lobby " + std::to_string(lobby_));
    steam::SetRichPresence("status", IsHost() ? "Hosting a Half Sword fight" : "In a Half Sword lobby");
    members_.clear();
    SyncLicenses(lobby_);
    RefreshMembers();
    if (!InLobby()) return;
    SetStatus(IsHost() ? "Hosting - invite friends, then start any fight" : "Waiting for host to start a fight...");
    if (onEntered) onEntered();
}

void Lobby::Leave() {
    CancelLaunchJoin();
    vote_ = {}; sentBallot_.clear();
    if (state_ != State::InLobby && state_ != State::Joining) return;
    verifyingHost_ = false;
    for (auto& [id, p] : licenses_) ReleaseLicense(id, p);
    licenses_.clear();
    steam::LeaveLobby(state_ == State::Joining ? joining_ : lobby_);
    for (const LobbyMember& m : members_) if (m.id != steam::MySteamId() && onMemberLeft) onMemberLeft(m.id);
    members_.clear(); lobby_ = owner_ = joining_ = 0; state_ = State::Idle;
    password_.clear(); passwordLobby_ = 0;
    lastRuleNamed_ = false;
    if (switchAsk_.rejoin) switchAsk_ = SwitchAsk{};   // the question was about this lobby
    steam::SetRichPresence("connect", ""); steam::SetRichPresence("status", "");
    steam::SetRichPresence("steam_player_group", ""); steam::SetRichPresence("steam_player_group_size", "");   // the friends list stops grouping us (#4162)
    SetStatus("Left lobby");
    if (onLeft) onLeft();
}

void Lobby::Invite() { if (InLobby()) steam::InviteOverlay(lobby_); }
bool Lobby::SendChat(const std::string& text) { return InLobby() && !text.empty() && steam::SendLobbyChat(lobby_, text); }
void Lobby::SetType(steam::LobbyType type) { if (IsHost() && steam::SetLobbyType(lobby_, type)) type_ = type; }
uint8_t Lobby::ClassPower() const {
    return SnapClassPower(IntOr(steam::LobbyData(lobby_, "hsm_cpow"), kClassPowerDefault));
}
uint16_t Lobby::DamagePct() const {
    return SanitizeDamagePct(IntOr(steam::LobbyData(lobby_, "hsm_dmg"), kDamageStock));
}
uint8_t Lobby::BoneFragilityPct() const {
    return uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_bone"), 100), 0, int(kBoneFragilityMaxPct)));
}
uint8_t Lobby::DeadWeightPct() const {
    return uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_dwt"), kWeightDefaultPct), 0, int(kWeightMaxPct)));
}
MatchConfig Lobby::config() const {
    MatchConfig c;
    if (!InLobby()) return c;
    c.format = Format(IntOr(steam::LobbyData(lobby_, "hsm_fmt"), 0));
    c.teams = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_teams"), 2), 0, 255));   // none: two; hsm_fmt=2, the old "3 teams", is Teams with 3 (Sanitize)
    // the limit's key is the format's own (LimitKeyFor): hsm_trnr rounds per fight (Tournament), hsm_pbwin wins to take the match (Pit Bridge Duels)
    c.scoreLimit = uint16_t(std::clamp(LimitFromKey(c.format, IntOr(steam::LobbyData(lobby_, LimitKeyFor(c.format)), LimitToKey(c.format, DefaultScoreLimit(c.format)))), 0, 1000));
    c.timeLimitS = uint16_t(IntOr(steam::LobbyData(lobby_, "hsm_time"), 0));
    c.respawnDelayS = uint16_t(IntOr(steam::LobbyData(lobby_, "hsm_resp"), 5));
    c.friendlyFire = steam::LobbyData(lobby_, "hsm_ff") == "1";
    c.gear = Gear(IntOr(steam::LobbyData(lobby_, "hsm_gear"), 0));
    c.tier = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_tier"), 2), 0, 7));
    {
        // hsm_wpm is the ticked weapon types; an older host wrote hsm_wpn, one of five filters (WeaponMaskFromKeys). None: Any.
        const std::string wpm = steam::LobbyData(lobby_, "hsm_wpm");
        c.weapons = WeaponMaskFromKeys(!wpm.empty(), IntOr(wpm, 0), IntOr(steam::LobbyData(lobby_, "hsm_wpn"), 0));
    }
    c.teamKit = TeamKit(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_kit"), int(TeamKit::Full)), 0, int(kTeamKitCount) - 1));   // none: Full kit
    c.crossbows = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_xbow"), 0), 0, int(kCrossbowModeCount) - 1));   // none: Off
    c.fuseS = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_fuse"), kFuseDefaultS), int(kFuseMinS), int(kFuseMaxS)));   // none: 30 s (Tag)
    c.taggerSpeedPct = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_tspd"), kTaggerSpeedDefault), 0, 255));
    c.headStartS = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_head"), 0), 0, 255));   // none: off (Sanitize snaps it to a stop)   // none: 110% (Sanitize snaps it to a stop)
    c.shuffle = TeamShuffle(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_shuf"), 0), 0, 255));   // none: Off (Sanitize)
    c.timeOfDay = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_tod"), int(TimeOfDay::Midday)), 0, 255));   // none, and an older host's Map's own (0): Midday (Sanitize)
    c.winBy = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_winby"), 0), 0, 2));                     // none: Death
    c.propsOff = steam::LobbyData(lobby_, "hsm_props") == "0";                                              // none: On
    c.nameTagsOff = steam::LobbyData(lobby_, "hsm_ntag") == "0";                                           // none: On (an older host has no row)
    c.classPower = ClassPower();
    c.stripOff = steam::LobbyData(lobby_, "hsm_strip") == "0";                                              // none: On
    c.giants = steam::LobbyData(lobby_, "hsm_giant") == "1";                                                // none: Off
    c.biteOff = steam::LobbyData(lobby_, "hsm_bite") == "0";                                                // none: On (an older host has no row)
    c.scaleFightsOff = steam::LobbyData(lobby_, "hsm_pscl") == "0";                                         // none: On (Scale fights)
    c.progressionOneLife = steam::LobbyData(lobby_, "hsm_life") == "1";
    c.vanillaGrabbing = steam::LobbyData(lobby_, "hsm_vgrab") == "1";
    c.boneFragilityPct = BoneFragilityPct();
    c.ownBodies = steam::LobbyData(lobby_, "hsm_body") == "1";                                             // none: Same for all
    c.keepKit = steam::LobbyData(lobby_, "hsm_keep") == "1";                                               // none: New each fight
    c.scenario = ScenarioFromKey(steam::LobbyData(lobby_, "hsm_scen"));                              // none: Standard
    c.damagePct = DamagePct();
    c.deadWeightPct = DeadWeightPct();
    c.weaponWeightPct = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_wwt"), kWeightDefaultPct), 0, int(kWeightMaxPct)));   // none: 50%
    c.waveBreakS = uint16_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_wbrk"), 0), 0, 600));      // 0: the format's own
    {   // hsm_clrs is the seconds (the 30 s step); an older host wrote only hsm_clr, whole minutes (ClearGroundFromKeys). Neither: never.
        const std::string secs = steam::LobbyData(lobby_, "hsm_clrs");
        c.clearGroundS = ClearGroundFromKeys(!secs.empty(), IntOr(secs, 0), IntOr(steam::LobbyData(lobby_, "hsm_clr"), 0));
    }
    c.hostPhysics = steam::LobbyData(lobby_, "hsm_sync") == "host";                                  // none: per player
    c.gatherS = uint16_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_gather"), 600), int(kGatherMinS), int(kGatherMaxS)));   // none: 10 min (Crypts)
    c.cryptsTier = uint8_t(std::clamp(IntOr(steam::LobbyData(lobby_, "hsm_ctier"), kCryptsTierCap), 0, int(kCryptsTierTop)));   // none: Peasant (Crypts)
    c.cryptsTogether = steam::LobbyData(lobby_, "hsm_ctog") == "1";                                        // none: Apart (Crypts)
    c.graveRobbers = steam::LobbyData(lobby_, "hsm_grave") == "1";                                         // none: Crypt Royale (Crypts)
    c.coopCrypts = steam::LobbyData(lobby_, "hsm_ccoop") == "1";                                           // none: not Co-op Crypts (an older host)
    return Sanitize(LobbyConfigOf(c));   // an older host's Duel, Pit bridge duels, Fenced ring and Carnage scenarios read as the modes that are left; Free camera is always on
}

void Lobby::SetConfig(const MatchConfig& in) {
    if (!IsHost()) return;
    MatchConfig c = Sanitize(in);
    steam::SetLobbyData(lobby_, "hsm_fmt", std::to_string(int(c.format)));
    steam::SetLobbyData(lobby_, "hsm_teams", std::to_string(c.teams));
    steam::SetLobbyData(lobby_, LimitKeyFor(c.format), std::to_string(LimitToKey(c.format, c.scoreLimit)));
    steam::SetLobbyData(lobby_, "hsm_time", std::to_string(c.timeLimitS));
    steam::SetLobbyData(lobby_, "hsm_resp", std::to_string(c.respawnDelayS));
    steam::SetLobbyData(lobby_, "hsm_ff", c.friendlyFire ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_gear", std::to_string(int(c.gear)));
    steam::SetLobbyData(lobby_, "hsm_tier", std::to_string(int(c.tier)));
    steam::SetLobbyData(lobby_, "hsm_wpm", std::to_string(int(c.weapons)));
    steam::SetLobbyData(lobby_, "hsm_kit", std::to_string(int(c.teamKit)));
    steam::SetLobbyData(lobby_, "hsm_xbow", std::to_string(c.crossbows));
    steam::SetLobbyData(lobby_, "hsm_fuse", std::to_string(c.fuseS));
    steam::SetLobbyData(lobby_, "hsm_tspd", std::to_string(c.taggerSpeedPct));
    steam::SetLobbyData(lobby_, "hsm_head", std::to_string(c.headStartS));
    steam::SetLobbyData(lobby_, "hsm_shuf", std::to_string(int(c.shuffle)));
    steam::SetLobbyData(lobby_, "hsm_cpow", std::to_string(c.classPower));
    steam::SetLobbyData(lobby_, "hsm_strip", c.stripOff ? "0" : "1");
    steam::SetLobbyData(lobby_, "hsm_bite", c.biteOff ? "0" : "1");
    steam::SetLobbyData(lobby_, "hsm_pscl", c.scaleFightsOff ? "0" : "1");
    steam::SetLobbyData(lobby_, "hsm_life", c.progressionOneLife ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_vgrab", c.vanillaGrabbing ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_bone", std::to_string(c.boneFragilityPct));
    steam::SetLobbyData(lobby_, "hsm_giant", c.giants ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_keep", c.keepKit ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_body", c.ownBodies ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_scen", std::to_string(c.scenario));
    steam::SetLobbyData(lobby_, "hsm_tod", std::to_string(c.timeOfDay));
    steam::SetLobbyData(lobby_, "hsm_winby", std::to_string(c.winBy));
    steam::SetLobbyData(lobby_, "hsm_props", c.propsOff ? "0" : "1");
    steam::SetLobbyData(lobby_, "hsm_ntag", c.nameTagsOff ? "0" : "1");
    steam::SetLobbyData(lobby_, "hsm_dmg", std::to_string(c.damagePct));
    steam::SetLobbyData(lobby_, "hsm_dwt", std::to_string(c.deadWeightPct));
    steam::SetLobbyData(lobby_, "hsm_wwt", std::to_string(c.weaponWeightPct));
    steam::SetLobbyData(lobby_, "hsm_wbrk", std::to_string(c.waveBreakS));
    steam::SetLobbyData(lobby_, "hsm_clrs", std::to_string(c.clearGroundS));
    steam::SetLobbyData(lobby_, "hsm_clr", std::to_string(ClearGroundWireMin(c.clearGroundS)));   // the whole minutes an older build reads
    steam::SetLobbyData(lobby_, "hsm_fcam", "1");   // Free camera is always on (no row): an older build still reads the key
    steam::SetLobbyData(lobby_, "hsm_sync", c.hostPhysics ? "host" : "owner");
    steam::SetLobbyData(lobby_, "hsm_gather", std::to_string(c.gatherS));
    steam::SetLobbyData(lobby_, "hsm_ctier", std::to_string(c.cryptsTier));
    steam::SetLobbyData(lobby_, "hsm_ctog", c.cryptsTogether ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_grave", c.graveRobbers ? "1" : "0");
    steam::SetLobbyData(lobby_, "hsm_ccoop", c.coopCrypts ? "1" : "0");   // an older build reads hsm_grave alone: Grave Robbers
}
std::string Lobby::MapPick() const { return InLobby() ? steam::LobbyData(lobby_, "hsm_map") : std::string(); }
void Lobby::SetMapPick(const std::string& path) { if (IsHost()) steam::SetLobbyData(lobby_, "hsm_map", path); }
std::string Lobby::FightPick() const { return InLobby() ? steam::LobbyData(lobby_, "hsm_fmap") : std::string(); }
void Lobby::SetFightPick(const std::string& path) { if (IsHost()) steam::SetLobbyData(lobby_, "hsm_fmap", path); }
LobbyPack Lobby::Pack() const {
    return InLobby() ? ReadLobbyPack(steam::LobbyData(lobby_, "hsm_pack"), steam::LobbyData(lobby_, "hsm_packv"), steam::LobbyData(lobby_, "hsm_packh")) : LobbyPack{};
}
void Lobby::SetPack(const LobbyPack& p) {
    if (!IsHost() || (!p.any() && !Pack().any())) return;   // nothing announced, nothing to clear
    steam::SetLobbyData(lobby_, "hsm_pack", p.name);
    steam::SetLobbyData(lobby_, "hsm_packv", p.version);
    steam::SetLobbyData(lobby_, "hsm_packh", p.hash);
}
void Lobby::SetModRule(const ModRule& rule) {
    if (!IsHost()) return;
    const LobbyModData d = EncodeLobbyRule(rule);
    bool changed = false;
    const auto put = [&](const char* key, const std::string& v) {
        if (steam::LobbyData(lobby_, key) == v) return;
        steam::SetLobbyData(lobby_, key, v);
        changed = true;
    };
    put(kLobbyModRuleKey, d.rule); put(kLobbyBlockHseKey, d.hse); put(kLobbyModOfficialKey, d.official); put(kLobbyModListKey, d.list);
    put(kLobbyClassesKey, d.classes);
    if (changed) HSM_LOG("lobby: mod rule announced: %s", RuleSummary(rule).c_str());
}

void Lobby::SetOfficial(Official o) {
    if (!InLobby()) return;
    const char* name = OfficialName(o);
    if (officialSent_ == name) return;
    steam::SetMemberData(lobby_, kMemberOfficialKey, name);
    officialSent_ = name;
}

bool Lobby::Progression() const { return InLobby() && steam::LobbyData(lobby_, "hsm_prog") == "1"; }
void Lobby::SetProgression(bool on) { if (IsHost()) steam::SetLobbyData(lobby_, "hsm_prog", on ? "1" : "0"); }

void Lobby::SetTeamPick(int team) { if (InLobby()) steam::SetMemberData(lobby_, "hsm_team", std::to_string(team)); }

void Lobby::SetOverride(steam::SteamId member, int team) {
    if (IsHost()) steam::SetLobbyData(lobby_, "hsm_ovr_" + std::to_string(member), std::to_string(team));
}

void Lobby::ClearOverrides() { for (const LobbyMember& m : members_) SetOverride(m.id, -1); }

// SHUFFLE NOW: deal everyone in the room to a team at random, balanced, and show it as the host's moves. They hold for the next
// START MATCH (StartMatch honours the host's moves) and a later shuffle clears them. Nobody's own pick counts.
void Lobby::ShuffleTeamsNow() {
    const MatchConfig c = config();
    if (!IsHost() || !PicksTeams(c.format)) return;
    std::vector<TeamRequest> req;
    std::vector<steam::SteamId> who;
    for (const LobbyMember& m : members_) {
        if (who.size() >= 255 || (m.host && ServerLobby())) continue;   // a dedicated server's owner plays no team
        TeamRequest r; r.slot = uint8_t(who.size());
        req.push_back(r); who.push_back(m.id);
    }
    const auto deal = ShuffleTeams(req, c.format, c.teams, uint32_t(std::chrono::steady_clock::now().time_since_epoch().count()));
    for (size_t i = 0; i < who.size(); ++i) SetOverride(who[i], deal.at(uint8_t(i)));
    HSM_LOG("lobby: shuffled %zu players into %d teams", who.size(), TeamCount(c.format, c.teams));
}

bool Lobby::BlockHse() const { return InLobby() ? RoomRule().blockHse : modrules::Chosen().blockHse; }
ClassesMode Lobby::ClassesModeHere() const {
    return InLobby() ? LobbyClassesMode(steam::LobbyData(lobby_, kLobbyModRuleKey), steam::LobbyData(lobby_, kLobbyClassesKey)) : ClassesMode::Off;   // peer-written: read strictly
}
bool Lobby::InUnrestrictedLobby() const { return ClassesModeHere() == ClassesMode::Unrestricted; }
bool Lobby::InClassesLobby() const { return ClassesOn(ClassesModeHere()); }

void Lobby::RepublishMyCard() {
    if (!InLobby() || !myCard) return;
    const std::string card = myCard();
    if (steam::MemberData(lobby_, steam::MySteamId(), "hsm_card") != card) steam::SetMemberData(lobby_, "hsm_card", card);
    if (myRuleSheet) {
        const std::string sheet = myRuleSheet();
        if (steam::MemberData(lobby_, steam::MySteamId(), "hsm_sheet") != sheet) steam::SetMemberData(lobby_, "hsm_sheet", sheet);
    }
}

void Lobby::SetReady(bool ready) { if (InLobby()) steam::SetMemberData(lobby_, "ready", ready ? "1" : "0"); }

// Use the same cards as the panel so unavailable modes cannot win a stale ballot.
std::vector<ModeCard> Lobby::CurrentModes() const {
    LobbyLocal l;
    l.phase = LobbyPhase::InLobby; l.host = IsHost();
    l.config = config(); l.progression = Progression();
    l.playerCount = PlayerCount(); l.maxPlayers = MaxPlayers();
    return BuildLobbyScene(l).modes;
}

void Lobby::PickMode(const ModeCard& mode) {
    if (!IsHost() || !mode.enabled || !mode.shown) return;
    CancelModeVote();
    if (mode.progression) { SetProgression(true); return; }
    if (Progression()) SetProgression(false);
    const MatchConfig c = config();
    const MatchConfig next = SelectMode(c, mode.format, mode.brawl, mode.crypts, mode.blossfechten, mode.graveRobbers, mode.coopCrypts);
    if (next.format != c.format || next.gear != c.gear || next.scenario != c.scenario ||
        next.graveRobbers != c.graveRobbers || next.coopCrypts != c.coopCrypts) {
        SetConfig(next);
        ClearOverrides();
    }
}


bool Lobby::ProposeMode(size_t card) {
    if (!IsHost() || ServerLobby() || steam::LobbyData(lobby_, "state") != "menu") return false;
    std::vector<steam::SteamId> ids;
    for (const auto& m : members_) ids.push_back(m.id);
    if (!vote_.Start(owner_, card, {ids.begin(), ids.end()}, BallotTime(), CurrentModes())) return false;
    clearVoteAt_ = nextVotePoll_ = 0;
    sentBallot_ = vote_.view.Encode();
    if (!steam::SetLobbyData(lobby_, "hsm_modevote", sentBallot_)) {
        vote_ = {}; sentBallot_.clear();
        return false;
    }
    HSM_LOG("lobby: vote for mode %zu started with %u players", card, vote_.view.total);
    return true;
}

void Lobby::AnswerModeVote(uint64_t serial, bool yes) {
    const auto& v = vote_.view;
    if (!InLobby() || IsHost() || !v.open() || v.owner != owner_ || serial != v.serial) return;
    steam::SetMemberData(lobby_, "hsm_answer", v.Answer(yes));
    answerSerial_ = serial; answerYes_ = yes;
}

void Lobby::CancelModeVote() {
    if (IsHost() && vote_.view.open()) {
        vote_.view.result = ModeBallot::Result::Cancelled;
        nextVotePoll_ = 0;
    }
}

void Lobby::TickModeVote() {
    using Result = ModeBallot::Result;
    const uint64_t now = BallotTime();
    if (now < nextVotePoll_) return;
    nextVotePoll_ = now + 250;
    if (!IsHost()) {
        const auto current = ModeBallot::Read(steam::LobbyData(lobby_, "hsm_modevote"), owner_);
        if (current.serial != vote_.view.serial) answerSerial_ = 0;
        vote_.view = current;
        return;
    }
    auto& v = vote_.view;
    if (v.open()) {
        if (steam::LobbyOwner(lobby_) != v.owner || steam::LobbyData(lobby_, "state") != "menu") CancelModeVote();
        else {
            std::vector<std::pair<uint64_t, std::string>> answers;
            for (const auto& m : members_)
                answers.emplace_back(m.id, steam::MemberData(lobby_, m.id, "hsm_answer"));
            if (vote_.Tick(now, answers) == Result::Passed) {
                const auto modes = CurrentModes();
                if (ModeVote::Available(v.card, modes)) PickMode(modes[v.card]);
                else v.result = Result::Cancelled;
            }
        }
    }
    if (!v.open() && v.result != Result::None) {
        if (!clearVoteAt_) {
            HSM_LOG("lobby: mode %zu vote ended (%d), %u yes, %u no of %u", v.card, int(v.result), v.yes, v.no, v.total);
            clearVoteAt_ = now + 6000;
        }
        if (now >= clearVoteAt_) { vote_ = {}; clearVoteAt_ = 0; }
    }
    const std::string text = v.result == Result::None ? "" : v.Encode();
    if (text != sentBallot_ && steam::SetLobbyData(lobby_, "hsm_modevote", text)) sentBallot_ = text;
}

void Lobby::SetPublicState(const std::string& state, const std::string& map, const std::string& mode) {
    if (!IsHost()) return;
    if (state != "menu") CancelModeVote();
    steam::SetLobbyData(lobby_, "state", state); steam::SetLobbyData(lobby_, "map", map); steam::SetLobbyData(lobby_, "mode", mode);
}

void Lobby::RefreshList() {
    if (state_ == State::Offline) return;
    SetStatus("Searching lobbies...");
    steam::RequestLobbyList("hsm_proto", ProtocolStr(), listDistance_ == LobbyDistance::Default ? -1 : int(listDistance_));   // Default: Steam's own
}

std::string Lobby::LobbyTitleNow() const {
    return kLobbyNamePrefix + LobbyTitle(lobbyName_, OwnName(nickname_, steam::PersonaName(steam::MySteamId())));
}
void Lobby::SetName(const std::string& lobbyName) {
    lobbyName_ = UsableLobbyName(lobbyName);
    if (!IsHost()) return;
    steam::SetLobbyData(lobby_, "name", LobbyTitleNow());
    HSM_LOG("lobby: name is now \"%s\"", LobbyTitleNow().c_str());
}
void Lobby::SetRegion(Region region) {
    if (region == region_) return;
    region_ = region;
    if (!IsHost()) return;
    steam::SetLobbyData(lobby_, "hsm_region", RegionKnown(region_) ? RegionKey(region_) : "");
    HSM_LOG("lobby: region is now %s", RegionKey(region_));
}
void Lobby::SetListDistance(LobbyDistance d) { listDistance_ = d; }
void Lobby::SetNickname(const std::string& nickname) {
    nickname_ = UsableNickname(nickname);
    if (!InLobby()) return;
    steam::SetMemberData(lobby_, "hsm_nick", nickname_);
    if (IsHost()) steam::SetLobbyData(lobby_, "name", LobbyTitleNow());   // "<you>'s fight" follows the name others see
    RefreshMembers();
}
void Lobby::SetHideNames(bool on) {
    if (on == hideNames_) return;
    hideNames_ = on;
    HSM_LOG("lobby: hide_names=%d", on ? 1 : 0);
    if (!InLobby()) return;
    if (onEnterCard) onEnterCard();                 // the cards already queued carry the old names
    for (LobbyMember& m : members_) m.card.clear();   // so every card counts as new in the refresh and is queued again
    RefreshMembers();
}

void Lobby::RefreshMembers() {
    steam::SteamId owner = steam::LobbyOwner(lobby_);
    if (owner && owner != steam::MySteamId() && !Verified(owner)) {
        Leave();
        SetStatus("Steam could not verify the new host's Half Sword license.");
        return;
    }
    if (owner && owner != owner_) {           // host left and Steam promoted someone
        const steam::SteamId old = owner_;
        owner_ = owner;
        vote_ = {}; answerSerial_ = nextVotePoll_ = clearVoteAt_ = 0;
        sentBallot_.clear();
        if (IsHost()) steam::SetLobbyData(lobby_, "hsm_modevote", "");
        if (!onOwnerChanged || !onOwnerChanged(old, owner)) {
            SetStatus("Host left the lobby");
            Leave();
            return;
        }
        SetStatus(owner == steam::MySteamId() ? "The host left. You are the new host." : "The host left. " + (steam::PersonaName(owner).empty() ? std::string("Another player") : steam::PersonaName(owner)) + " is the new host.");
    }
    if (!IsHost()) {
        // Steam sends a lobby-data event to every member, including when a vote begins or ends.
        nextVotePoll_ = 0;
        TickModeVote();
    }
    std::vector<steam::SteamId> ids = steam::LobbyMembers(lobby_);
    std::erase_if(ids, [this](auto id) { return id != steam::MySteamId() && !Verified(id); });
    const bool synced = !members_.empty();   // the first refresh after Enter lists whoever was here: not "joined" lines
    for (const LobbyMember& m : members_) {
        if (std::find(ids.begin(), ids.end(), m.id) != ids.end() || m.id == steam::MySteamId()) continue;
        if (onMemberLeft) onMemberLeft(m.id);
        if (onPresence) onPresence(m.name, false);
    }
    std::vector<LobbyMember> next;
    const bool serverLobby = ServerLobby();
    int nextSlot = 1;   // slots as a match numbers them: the host's fighter is 0, the others follow (a role=server lobby has no slot 0)
    for (steam::SteamId id : ids) {
        if (!id) continue;
        LobbyMember m; m.id = id; m.steamName = steam::PersonaName(id); m.host = id == owner_;
        // Shown name: their nickname (peer-written, cleaned again here) or their Steam name; HIDE PLAYER NAMES makes everyone but us
        // (and a server, which is no player) "Player N".
        const std::string nick = id == steam::MySteamId() ? nickname_ : CleanPeerName(steam::MemberData(lobby_, id, "hsm_nick"));
        const bool isServer = serverLobby && m.host;
        const int slot = isServer ? -1 : m.host ? 0 : nextSlot++;
        m.name = DisplayName(hideNames_ && !isServer, id == steam::MySteamId(), slot, nick.empty() ? SanitizeChat(m.steamName) : nick);
        m.steamName = SanitizeChat(m.steamName);   // no emoji or control characters; a Steam name is not cut at 32 bytes here
        m.ready = steam::MemberData(lobby_, id, "ready") == "1";
        m.build = steam::MemberData(lobby_, id, "hsm_mod").substr(0, kMaxModBuild);   // peer-written
        m.card = steam::MemberData(lobby_, id, "hsm_card").substr(0, kMaxCardValue);   // peer-written; decoded by hsm_build_card.h
        auto was = std::find_if(members_.begin(), members_.end(), [&](const LobbyMember& o) { return o.id == id; });
        if (!m.card.empty() && onBuildCard && (was == members_.end() || was->card != m.card || was->name != m.name)) onBuildCard(m.name, m.card);
        if (id != steam::MySteamId() && !nick.empty() && nick != m.steamName && (was == members_.end() || was->name != m.name))
            HSM_LOG("lobby: %s is %s on Steam%s", nick.c_str(), m.steamName.c_str(), (hideNames_ ? " (shown as " + m.name + ")" : std::string()).c_str());
        auto team = [](int t) { return t >= -1 && t <= 3 ? t : -1; };   // peer-written; later narrowed to int8_t
        m.team = team(IntOr(steam::MemberData(lobby_, id, "hsm_team"), -1));
        m.hostOverride = team(IntOr(steam::LobbyData(lobby_, "hsm_ovr_" + std::to_string(id)), -1));
        bool known = std::any_of(members_.begin(), members_.end(), [&](const LobbyMember& o) { return o.id == id; });
        if (!known && id && id != steam::MySteamId()) {
            if (onMemberJoined) onMemberJoined(id);
            if (synced && onPresence) onPresence(m.name, true);
        }
        next.push_back(m);
    }
    members_ = std::move(next);
}

}  // namespace hsm::game
