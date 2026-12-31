// What the UI needs from the running session.
#pragma once
#include "gameplay/lobby.h"
#include "match/hsm_class.h"
#include "match/hsm_online_rules.h"
#include "match/hsm_lobby_mods.h"
#include "match/hsm_mp_scene.h"
#include "session/hsm_region.h"
#include <cstdint>
#include <string>
#include <vector>

namespace hsm {

// A player the host has the Hello of: the key is the Steam ID the lobby member list uses, the build is what the Hello said
// (empty: an older HSMMod, which sent none). The START button needs it to tell "older build" from "Hello not arrived yet".
struct JoinedBuild {
    uint64_t key = 0;
    std::string build;
};

class Session {
public:
    virtual ~Session() = default;
    virtual game::Lobby& lobby() = 0;
    virtual bool steamMode() const = 0;
    virtual void StartOnMap(const std::string& path) = 0;   // host: open a fight level; the lobby follows
    virtual void StartProgression() = 0;                    // host: the stock Progression hub, Free Mode off
    virtual std::string SubmitReport(const std::string& text) = 0;   // a bug report (same checks as /bug); the line to show
    virtual std::string ReportStatus() const = 0;                    // the last report's outcome line, as told to the player
    virtual uint32_t ReportStatusSeq() const = 0;                    // changes with every new outcome (0: none yet)
    virtual void LobbyChatLine(const std::string& line) = 0;         // typed in the lobby chat box: /bug, /sendlog and /nolog work as in the match chat, else it goes to every member
    virtual std::string TakeNotice() = 0;                            // why the host turned us away (kicked, banned, full...), once; empty: nothing new
    virtual bool TakeLobbyPage() = 0;                                // back in the main menu from a match with the lobby kept (BACK TO LOBBY): the lobby page is to open, once
    virtual std::string CryptsStatus() = 0;                          // Crypts (#3199): this machine's gather line, as the pill reads it; empty: no gather
    virtual std::string ClassName() const = 0;                       // the class picked in the menu (match/hsm_class.h)
    virtual void SetClassName(const std::string& name, bool picked = true) = 0;          // also written back to HSMMod.ini
    virtual hsm::ClassSheet ClassValue() const = 0;                       // what the picked class is
    virtual void SetCustomClass(const hsm::ClassSheet& sheet) = 0;        // changes the picked slot; also written back
    virtual std::string ClassLabel(const std::string& name) const = 0;    // a class as it reads on screen: the player's name for a slot, if it has one
    virtual std::string ClassOwnName() const = 0;                         // the name given to the picked slot; empty: none
    virtual std::string NameClass(const std::string& name) = 0;           // names the picked slot (empty clears it); why not, or empty when done
    virtual bool ClassSlotUsed(const std::string& name) const = 0;        // one of the player's own classes, with something saved in it
    virtual bool NewClass() = 0;                                          // fills the first free slot and picks it; false: none free
    virtual void DeleteClass() = 0;                                       // empties the picked slot and goes back to the plain fighter
    virtual bool ClassesUnrestricted() const = 0;                         // the class limits here: this lobby's, or the ones this machine's lobbies will have
    virtual bool CanSetUnrestricted() const = 0;                          // not a guest: the host decides
    virtual double ClassPowerLimit() const = 0;                           // the class budget here: this lobby's Class power, else the usual +15
    virtual void SetClassesUnrestricted(bool on) = 0;                     // this machine's lobbies, the one it's hosting included
    virtual bool AllowHse() const = 0;                                    // HS Enhancer is allowed: in this lobby, or this machine's lobbies
    virtual bool ClassesOff() const = 0;                                  // HS Enhancer is on and allowed here, so this player has no class
    virtual void SetAllowHse(bool on) = 0;                                // this machine's lobbies, the one it's hosting included
    virtual bool HasWolverine() const = 0;                                // Half Wolverine is on
    virtual std::string ClassNote() const = 0;                       // what it is, and what it still needs
    virtual bool HelpImprove() const = 0;                            // help_improve in HSMMod.ini: also send the log when someone in the lobby files a report
    virtual void SetHelpImprove(bool on) = 0;                        // also written back to HSMMod.ini (and marks the question answered)
    virtual bool HelpImproveAsked() const = 0;                       // the one-time question on the first MULTIPLAYER click was answered
    // Names and region (HSMMod.ini nickname, hide_names, lobby_name, region; session/hsm_player_names.h, session/hsm_region.h).
    // A setter cleans what it gets, writes the INI and tells the lobby. The string setters answer "" when the text was taken, else
    // the line to show (a name with a slur in it is refused).
    virtual std::string Nickname() const = 0;                        // what the other players see instead of the Steam name ("": the Steam name)
    virtual std::string SetNickname(const std::string& typed) = 0;
    virtual bool HideNames() const = 0;                              // HIDE PLAYER NAMES: every other player shows as "Player N" on this screen
    virtual void SetHideNames(bool on) = 0;
    virtual int CareerSlot() const = 0;                              // the multiplayer career slot the next Progression plays on (progression_slot, 1..3)
    virtual void SetCareerSlot(int slot) = 0;                        // also written back to HSMMod.ini
    virtual bool NameTagsOn() const = 0;                              // name_tags in HSMMod.ini: the tags over other fighters' heads on this screen
    virtual void SetNameTags(bool on) = 0;                           // also written back to HSMMod.ini
    virtual bool JoinSound() const = 0;                              // JOIN SOUND: a sound when a player joins this lobby (join_sound)
    virtual void SetJoinSound(bool on) = 0;
    virtual std::string LobbyName() const = 0;                       // the name of the lobby this player hosts ("": "<name>'s fight")
    virtual std::string SetLobbyName(const std::string& typed) = 0;  // host (also kept for the next lobby)
    virtual Region RegionPick() const = 0;                           // the picker: Auto or a region
    virtual void SetRegionPick(Region r) = 0;
    virtual Region RegionGuessed() const = 0;                        // what Auto found out (Auto: nothing yet, or unclear)
    virtual bool RestartGame(bool modOff) = 0;                       // starts a new copy of the game (mod off for that launch only), then quits this one

    // The multiplayer menus (the page's voice block, the in-match Esc menu). Voice settings are written to HSMMod.ini.
    virtual bool InSession() const = 0;                              // joined (a client welcomed) or hosting
    virtual MpVoice VoiceView() = 0;                                 // also keeps the microphone recording for the meter a moment
    virtual void SetVoiceReach(voice::Reach reach) = 0;              // this player's own voice chat (Off / Proximity / Everyone); a role=server host only relays
    virtual void SetVoicePrefs(const MpVoice& v) = 0;                // mic mode, threshold, key, volume, device
    virtual void SetVoiceMonitor(bool on) = 0;                       // HEAR MYSELF
    virtual std::vector<MpPlayer> Players() = 0;                     // the session's players, this machine's view
    // The lobby's MODS tab: the session's mod list (the host builds it from every admitted report, a member has the host's
    // SessionMods), names and slots, and on the host who it is still checking. The rule fields are the menu's to fill.
    virtual LobbyModsLocal ModsView() = 0;
    virtual std::vector<JoinedBuild> JoinedBuilds() const = 0;       // host: every player whose Hello has come (a client has none to give)
    virtual void SetPlayerListen(uint8_t slot, bool muted, int volumePct) = 0;   // this player's own mute and volume for one speaker
    virtual void SetLobbyPassword(const std::string& password) = 0;  // host: lock the lobby with it, or open it again with ""; nobody is kicked
    virtual void KickPlayer(uint8_t slot, bool ban) = 0;             // host
    virtual void VoteKickPlayer(uint8_t slot) = 0;                   // starts a vote (the host counts it)
    virtual void VoteBanPlayer(uint8_t slot) = 0;                    // starts a voteban (role=server sessions: 7 days)
    virtual void CastVote(bool yes) = 0;
    virtual MpLoadout LoadoutView() = 0;                             // the Esc menu's CHANGE LOADOUT button: shown, available, why not
    virtual std::string ChangeLoadout() = 0;                         // a click: re-reads this player's passport and asks for the new kit; the answer is a notice, its line is returned for the log
    virtual MpVote Vote() = 0;                                       // the vote running now, if any
    virtual std::vector<std::string> NetworkLines() = 0;             // read-only network facts for the menu
    virtual void LeaveSession() = 0;                                 // out of the session (and the lobby), back to the main menu
};

}  // namespace hsm
