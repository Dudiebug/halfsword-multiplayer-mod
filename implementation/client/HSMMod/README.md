# HSMMod: HalfSwordMP drop-in mod

One DLL, no game files changed. It installs as `dwmapi.dll` next to the game exe (a DLL the game loads at
startup, the same load point UE4SS uses), forwards every dwmapi export to the real system DLL, and (when enabled in
`HSMMod.ini`) adds host-authoritative online play for up to 20 fighters (8 unless the host raises the lobby's Players row), each in
their own loadout. Delete the DLL to
return to vanilla. (Earlier builds used `xinput1_4.dll`, which the game only loads on its first controller poll, so
the mod never started on PCs without a gamepad; delete any old copy.)

Supported build: Half Sword 0.6.1.5, Steam build 24185754 (`tools/game_build_24185754.json`, exe key `0x8EFA122909712000`,
CL-2705). The 0.7.0.x beta has its own mod line on `channel/0.7` (docs/CHANNEL_0_7.md). On an exe it has not seen, the mod
checks the game's code first, and logs "staying vanilla" and does nothing only if something it needs is missing
(`ue/engine.cpp`). On a newer build it checks the game names it uses, and the multiplayer page says if the update changed
any (`gameplay/game_check.cpp`). On an older Steam build the multiplayer page says to update the game in Steam, and
lobbies show which side is behind (Steam's build id, `session/hsm_game_build.h`).

## Build and checks (Linux, no MSVC)

```bash
./build.sh                                  # needs llvm-mingw in ~/.local/opt (see ../../../../re/README.md)
../../shared/run_tests.sh                   # all game-independent logic under ASan/UBSan
.venv/bin/python tools/mutate_shared.py     # from the repo root: the tests must kill known bugs
```

Output: `build/dwmapi.dll` and `build/dwmapi.map`. `tools/check.sh all` from the repo root runs every offline check
(see `AGENTS.md`).

## New in 0.8.0-pre23

Protocol revision 37: 0.8.0-pre23 connects only to pre23. In-game test steps: docs/HUMAN_TESTING.md (private repo).

### Wave 1

- **Teams of 2 to 4:** the lobby's Teams row (lobby key `hsm_teams`) sets the count; MatchInfo carries it. With
  `role=server`, `server_format=teams` uses `server_teams=2..4`, and `server_format=teams2|teams3|teams4` sets the count
  directly. `server_format=lms` is Last man standing.
- **Duel is for 2 players, Last man standing for 2 or more.** A Duel lobby switches to Last man standing when a 3rd
  player joins; a 3rd player in a running Duel is benched until the rematch, which runs as Last man standing.
- **Weapons row** (lobby key `hsm_wpn`: 0 Any, 1 1H swords, 2 2H swords, 3 Polearms, 4 Axes & maces): the game's own
  weapon filter for random-by-tier and identical gear. The log lists the filter fields and the byte it writes.
- **Player limit 2 to 8** (lobby key `hsm_max`, also the Steam lobby's member limit) and **lobby password** (lobby key
  `hsm_lock`: only whether the lobby is locked, never the password; the host hands it to players it lets in with
  LobbySecret).
- **`/clear [all|weapons|armor|rocks]`** for the host and admins; **emoji** in chat (`:shortcode:`, `/emoji`, Ctrl+V);
  Progression fights return to the Tavern after 3 s.

### Wave 2

- **Roles and three team-round modes.** Team Duel (2 to 4 teams, Duel's rounds between teams), Riot (one Knight in the best
  kit on one side against everyone else as Rioters of tier 1 to 4) and Juggernaut (a few tall, heavy Juggernauts against
  Skirmishers, short and light, with a bigger equipment budget). The Knight and the Juggernauts move on at every rematch.
  Riot and Juggernaut need 3 players or more and deal the gear by role.
- **Chaos** (2 players or more): Last Man Standing's rounds, and every round each fighter is dealt a random rank of gear
  (Peasant to Knight), one weapon type, a height and a weight, and the round its own player damage (50 to 200%), Dead
  weight and Weapon weight. The FIGHT banner says what you were dealt and a line under the round pill what the round
  runs at. Each fighter's stats are dealt too (#2151): run and walk, strength, grip, kick and knockback at 75 to 125%
  of the game's own and the jump at 80 to 120%, told in the chat area each round; a picked class does not apply in
  Chaos. The lobby has no Gear, Tier, Weapons, Damage or weight rows for it. Server word: `chaos`.
- **One crossbow** (#778; 2 players or more): Last Man Standing's rounds between unarmed peasants. One fighter, drawn
  anew each round, starts with a crossbow; whoever holds it has a quiver that never runs out (each machine fills its
  own fighter's quiver back up to 8 under 2 bolts). The crossbow drops with its holder for the next player. The lobby
  has no Gear, Tier, Weapons or Crossbows row for it. Server word: `onecrossbow`.
- **Roulette** (#836; 2 players or more): unarmed peasants pass one crossbow round, six chambers and one of them
  live; the odds rise with every blank until it fires, then it is spun again. The holder presses X to pull the
  trigger on themself (a blank is a point) or C on the fighter they face (a blank hands the crossbow over). The live
  chamber on yourself puts you out for the round; on someone else it loads a real bolt to shoot. The last one
  standing scores too, and the first to the Points to win row takes the match. Server word: `roulette`.
- **Hide and Seek** (#1082; 3 players or more; Slums or a custom map): rounds of seekers against hiders, dealt anew
  each round (one seeker, two with six players or more). The hiders, unarmed peasants without name tags, get the
  Hide time (15 to 60 s) while the seekers stand still with a dark screen; then the seekers hunt with two-handed
  swords for the Seek time (2 to 10 minutes). Every hider down: the seekers standing take the round. Time up: the
  hiders standing do. Server word: `hideseek`.
- **Bodies row** (#1410, lobby key `hsm_body`; with own loadouts only): Same for all builds every player for the Gear
  tier, as every match did before; Own leaves each player the build of their own character for that match.
- **Gear row: Host's loadout** (#777, lobby key `hsm_gear` 4): everyone fights in the loadout the host built. It is
  handed out at the match's start and at a rematch and kept at every respawn in between; the tier is the strength only.
- **Team colours row** (lobby key `hsm_kit`: 0 Off, 1 Tabard, 2 Full kit): what takes the team colour on each machine's own
  copies of the fighters; blades stay steel. Every team format has it (Teams, Team Duel, Riot, Juggernaut).
- **Spectator camera:** a dead player orbits the fighter watched with the mouse, zooms with the wheel, and presses F for a free
  camera (W A S D, Space, Ctrl, Shift). Always on since 0.9.0: the Free camera row is gone, the lobby key `hsm_fcam` and
  the match info byte are written as on, and an older host's off is ignored.
- **Photo mode in a match** (#2624): as the game ships it, photo mode pauses the world, which stalls a session. In a
  session match the mod switches that pause off on your fighter's photo mode (and its gallery's) and lets the key
  through while your fighter lives and a match runs. The fight goes on around you:
  your fighter's own input is held, the mod's HUD and name tags are hidden and its hotkeys are quiet until photo mode
  closes. It closes by its own key and buttons, and when you die or the match ends.
- **CHANGE LOADOUT** in the pause menu: edit your kit in the game's menu, then bring it into the match out of the fight.
  Own gear only (not in Riot or Juggernaut); one change per 5 s.
- **Crossbows row** (lobby key `hsm_xbow`: Off, 1, 2, Half, All; experimental): random players spawn with a crossbow,
  redrawn every round. The Knight and the Juggernauts never get one.


### Waves 3 and 4

- **Forest** (the Ambush arena, `/Game/Maps/Arenas/Map_Arena_Ambush_Test`) is an arena like the others, offered to every
  arena format. Capture the flag was removed (protocol rev 43): a lobby that still says Format 10 plays Teams.
- **Tag** (11; `hsm_fuse` fuse seconds), **Infection** (12), **Crossbow TDM** (13), **Tournament** (14; `hsm_trnr` rounds
  per fight) and **Pit Bridge Duels** (15, the Pit only; `hsm_pbwin` wins to take the match; no lobby card since 0.9.0, a
  lobby of an older host that still runs it is shown as Carnage). Tournament and Pit Bridge Duels bench everyone not
  fighting.
- **Progression:** a next-fight vote in the Tavern (ProgressionVote 66; `/fight`, `/fight <n>`; `progression_vote=0`
  turns the automatic vote off) and everyone in their own career kit.
- **Scenario** (`hsm_scen`): no row since 0.9.0. Brawling is the Brawl card and Blossfechten (4) is a mode card of its own
  (Last man standing's rounds, swords only, no armour; Alley, Cellar, East Tower, Lords Hall, Pit, Slums and Yard). The Fenced
  ring (1) and Carnage (2, bots join) are gone; a lobby of an older host that still has one reads Standard.
- **UPDATE NOW:** downloads `dwmapi.dll` and `dwmapi.dll.sha256` of the newer public release, checks SHA-256, size and the PE
  exports, and swaps the DLL (the old one is kept as `dwmapi.dll.old` until the next start).
- **Modpack:** `~mods/<pack>/HSMPack.ini` (tools/make_pack_manifest.py, docs/MODPACK.md); lobby keys `hsm_pack`,
  `hsm_packv`, `hsm_packh`; `[mod] pack=<name>|off`. A player without the host's pack is told what to install.
- With `role=server`, `server_format` also takes `teamduel`, `riot`, `juggernaut`, `tag`, `infection`,
  `crossbowtdm`, `tournament`, `chaos`, `onecrossbow`, `roulette` and `hideseek`.


## New in 0.7.0 (pre-release)

- **Name tags** above other fighters, team colours in team formats; they fade out behind walls (a visibility trace from the camera, 10 times a second per fighter) and `name_tags=0` under `[net]` hides them.
- **Classes on fighters**: in a Classes lobby, a second name tag line gives each fighter's class, Strength, Weight and Bones (`class_tags=0` under `[net]` hides it), and, while the lobby holds everyone to the tier's build, their muscles show their class's Strength on every screen (`class_look=0` leaves the game's own look).
- **Same strength for everyone** (from 0.8.0-pre20; `force_strength=0` under `[net]` turns it off, the host's setting rules the match): every player is built like a fighter of the lobby's tier (Brawl: always tier 5), whatever their own character, so nobody is heavier or has a stronger grip than another and a grab works the same both ways. The lobby's Tier row sets it, with your own gear too. Survival and Zombies have a Gear row (own loadouts, random by tier, everyone identical), kept for the whole run. `force_strength=0`: everyone keeps their own build.
- **Scabbard fix** (on by default after 0.8.0-pre18; `scabbard_fix=0` under `[net]` turns it off): belt weapons that hang in
  a scabbard (most swords and maces) stay at the other player's hip on host physics and owner sync alike, and a belt weapon
  that ends up far from its socket is put back. `scabbard_fix=0` gives the 0.8.0-pre18 behaviour.
- **No more invisible wall behind other players** (`standin_box_fix=0` under `[net]` turns it off): your arms and body no
  longer stop in mid-air behind another player.
- **Arm reach of other players** (`standin_arm_limits` under `[net]`, 25 by default, 0-60 degrees): how far another player's arm
  joints open past the game's own limits on your screen, so an overhead or behind-the-back guard is shown where it is. 0: the
  game's own limits.
- **Hidden body parts test** (`standin_parts_off=1` under `[net]`, off by default): turns off collision on hidden parts of
  the other players' bodies in your game. It is a test switch: use it when asked to help track down blows that stop in
  mid-air, then set it back to `0`.
- **Armour holds against stuck blades** (from 0.8.0-pre30; `stuck_armor_gate=0` under `[net]` turns it off): a blade
  that lodges in you on the attacker's screen does no stuck damage in your game when your own armour stopped that blow.
  The attacker sees you a little late, so a blade could lodge there through armour that held in your game. Your setting
  applies to blows on you.
- **Grab drag** (on by default after 0.8.0-pre16; `grab_drag=0` under `[net]` turns it off): a grab on any part of
  another player drags them the way a grab on a down body's foot does; the held part follows the hand without the
  rest of the body pulling it apart.
- **Two-handed weapon playback** (`standin_two_hand_pose=1` under `[net]`, default): aligns the other player's
  two-handed weapon and arm targets when both arms can follow the received pose, including ordinary character
  heights. It reinitializes the existing grip joints once when taking over a grip, then updates their reference
  frames while preserving configured limits and drives. `0` restores earlier playback for comparison. Each machine's
  setting affects the fighters it receives. This candidate needs in-game testing, especially grip changes and drops;
  see `docs/HUMAN_TESTING.md`, issue #1596. Detailed `twohand:` measurements are recorded only with Help improve
  enabled; they measure local playback error against the received target, not network delay.
  While this playback holds a weapon, both hands lock onto it (`standin_two_hand_lock=1`, default), so they stay
  on the shaft; `0` lets the off hand slide and turn on the shaft as before, for comparison.
- **Structures stream softly** (from 0.8.0-pre18; `sync_structures` under `[net]`): things built of several parts joined
  together, such as the Pit's bridge or the Cellar's chains, are simulated by the host and sent to the others as one
  snapshot, 20 times a second while any part moves. The other players' games never teleport a part: they steer it toward
  the host's with velocity, so the joints hold and the bridge swings the same on every screen. Only when a copy is far
  off (more than 1.5 m, or stuck far off for 2 s) are all its parts placed at once, at most every 5 s. Nobody takes over
  a structure when they touch it (their own game pushes their copy, and their fighter pushes the host's), the map reset
  leaves it as it is, and when a part breaks off it breaks for everyone and then moves as any loose piece.
  `sync_structures=soft` (default), `local` (nothing is sent: every game simulates its own copy) or `full` (as
  0.8.0-pre17: sent and teleported like loose pieces). An old `sync_structures=0` reads as `soft` and `1` as `full`.
  A barrel or crate that breaks on your screen alone follows the host piece by piece; `structure_follow_broken=0` under
  `[net]` leaves it to your own physics instead. A break that lands just after your copy was put back in place now reaches
  everyone a second later; `structure_share_held_breaks=0` under `[net]` keeps it on your screen. While the host copy of a
  late-found barrel, plank or board moves, your copy is placed from the host states as a rock is, not only steered;
  `structure_follow_moving=0` under `[net]` goes back to steering. A level prop is matched to the host's
  list by where it lay early in the fight, so a roll before the match does not cost it its place; `prop_census_snapshot=0` under `[net]`
  matches it where it is at the first match, as 0.8.0-pre34. A soft structure that is at rest on the host is placed once to its rest
  pose on your screen and then held still; `structure_rest_lock=0` under `[net]` turns that off. Hanging bridges are placed at rest and
  follow the host while moving too, all their parts at once; `structure_bridges_follow=0` under `[net]` steers them as 0.8.0-pre35. A
  barrel plank that came off on another screen comes off on yours by the barrel's own code, so its collision, sound and Health match;
  `structure_game_break=0` under `[net]` only takes it off, as 0.8.0-pre35. A hit in the first seconds after a prop loads now reaches
  everyone as well.
- **Lock-on under host sync** (on by default after 0.8.0-pre18; `host_lock_on=0` under `[net]` turns it off, per machine): a client
  in a Host-sync match gets the camera lock back: guarding with the camera lock on turns your camera towards the fighter
  in front of you, and your fighter faces it on every screen. Short key taps (back, run, jump) are no longer lost
  when the network drops a packet.
- **Lighter host (after 0.8.0-pre18; host physics, host only):** `drive_lean=0` under `[net]` goes back to playing the
  other players' input the old way (default 1: a held guard is not fed again every frame, an unchanged aim is not set
  again). (0.9.1-beta2: `host_input_delay` and `input_delay` were removed; both are ignored and nobody's input is delayed.) `host_input_delay` under `[net]` (HSMMod.ini only, not in the lobby) delays the host's own buttons and
  movement by what the other players' input loses on the way (half the round trip plus half a send interval, the
  median over the players, re-measured every 5 s, at most 10 ms more or less each time) so the fight is even:
  `auto` (default), `0` (off, as before) or a number of milliseconds (0 to 200). Turning and aiming are never delayed,
  so the camera answers at once. Nothing changes under owner sync.
- **Mesh (experimental, on by default from 0.7.0-pre6; `mesh=0` under `[net]` turns it off):** in a Steam lobby the
  players also send their movement straight to each other, which should cut the delay between two clients. It is used
  where the host and the client both have it on. The host stops relaying movement a client already receives directly and relays it again within a few
  seconds if the direct path breaks. From 0.7.0-pre5 hits, cuts, stuck blades, blood and wounds, drawn weapons, grabs
  and prop movement also go straight to the players they concern, with a copy to the host, which still checks, scores
  and relays everything; whichever copy arrives first is used and the second is dropped. `mesh=0` is exactly the old behaviour. With the mesh on, detours (`detour=0` turns them off) let the
  host route a pair of players through a third when that is faster, from their measured pings.
- **Hold G to give up** in FFA, team matches and Duel, downed or not: your fighter dies, and the last player who hit
  you within 60 s gets the kill (in a Duel, the round too); with none, nobody scores. The hold shows as a bar in the
  middle of the screen. Holding G with nothing to give up shows why.
- **Brawl** (a mode card next to the formats): Carnage with bare fists. Every fighter spawns and respawns with no
  armour and no weapons (tier 0), in the host's lobby, whatever loadout they brought; the Gear and Tier rows are hidden
  and nobody's saved loadout is touched. Scoring, limits and respawns are Carnage's. Weapons the level has lying
  around can still be picked up.
- **Kick, ban and votekick:** the host types `/kick <name>` or `/ban <name> [30m|2h|7d|perm]` in the chat
  (`/players`, `/bans`, `/unban`); players can `/votekick <name>`, and on a `role=server` host also `/voteban <name>`
  (7 days). See *Kick, ban and votekick*.
- **Respawns retry** up to 5 times and log each attempt; a Duel always starts with both fighters alive.
- **Leavers:** a fighter who quits mid-fight counts as dead; in a Duel the one left standing takes the rounds.
  A rejoin within the reservation keeps its team; a reused FFA slot starts at 0.
- **Spectating** follows only living fighters with a follow camera behind and above their head (Left/Right switch);
  the pause menu shows the cursor so RESUME works without Alt+Tab, and Esc no longer stacks a second pause menu.
- **Map picker** offers only the arenas (the Abyss only for Zombies); **PROGRESSION (CO-OP)** card takes everyone to
  the Tavern hub; the lobby columns scroll.
- **Bug reports from the game:** `/bug <what went wrong>` in the match or lobby chat (`/report` works too), **REPORT A
  BUG** on the multiplayer page, or **REPORT A BUG** on the pause menu in a session fight (it opens the chat with `/bug `
  typed). The report goes to the report server at reports.dudiebug.net, which opens a public GitHub issue with your
  text; your redacted log stays private. You first see "Sending...", then exactly one answer: the issue link once it is
  filed, "not sent" when the server could not be reached, "not filed" with the reason when it refused, or "may have
  been filed" when the answer was lost after the report went out (look at the issues before sending it again).
- **Lobby chat** on the multiplayer page, under the players: the last 8 lines, a text box and SEND (Enter sends too).
  Lines go to everyone in the lobby as Steam lobby chat, so they work before a match starts, with the sender's name in
  their team colour; "<name> joined/left" lines show too. The chat keeps the 120-byte cap and the one-line-a-second
  rate limit of the match chat, and the lines are still in the match chat after the travel. `/bug`, `/sendlog` and
  `/nolog` work in the box as in the match chat.
- **HELP IMPROVE THE MOD** toggle under SETTINGS on the multiplayer page and under MOD SETTINGS in the pause menu
  (`help_improve=1` under `[net]`, default off); see *In-game bug reports*.
- **Flails:** the stand-in's chain no longer drags on the floor and is moved along with teleports.
- **Saves:** a stale or empty backup never overwrites a newer save (it is renamed `HSMMP_stale_*`); leftover backups
  are checked at every game start, even with `role=off`.
- **Safety:** clients only follow travels to known maps; size caps on network input; `-hsm*` flags are ignored on a
  Steam join launch (`+connect_lobby`).
- **Crash notes:** a fault writes `crash: fault ... at <module>+<offset>` to `HSMMod.log` before the game closes, with
  the return address and code addresses on the stack, and a small minidump `HSMMod.crash.dmp` next to the log (the
  previous one becomes `HSMMod.crash.prev.dmp`; one per game run, written with the system `dbghelp.dll`). Send both with
  the newest folder under `%LOCALAPPDATA%\HalfSwordUE5\Saved\Crashes\`. A call on a pointer that is no longer a game
  object is refused instead of crashing: `engine: call of <function> refused` and a stack line in the log.
- **`role=server` (experimental):** the host runs matches without a fighter of its own and cycles maps by itself.
  Keys under `[net]`: `server_format` (ffa, teams, survival, zombies, duel), `server_maps` (comma list or `all`),
  `server_score_limit`, `server_time_limit_s`, `server_countdown_s` (30), `server_min_players` (2).
  The server opens a public Steam lobby by itself (named after `name=`) and keeps it open;
  players find it in the game's lobby browser and Steam relays the traffic. It needs Steam running and signed in on
  that machine, with an account that owns the game.
  This is a hosted copy of the retail game, not a dedicated server. With no host fighter to spawn around, players
  spawn at the map's PlayerStart, else a navmesh point, else the floor found by a trace, and the map origin only as
  the last resort.
- Protocol revision 22: 0.7.0-pre5 connects only to pre5 (8-player lobbies changed every fighter and bot number;
  rev 22 also adds the Voice message).

### New in 0.7.0-pre5

- **8-player lobbies**, with up to 10 bots on top. A `role=server` host has no fighter and does not take a place:
  it seats 8 players too (its Steam lobby lists the server and the 8 players as `8/8`).
- **Host migration:** when a Steam lobby's host leaves, Steam makes another player the lobby owner. That player
  becomes the host of the same lobby and opens the current map again with the lobby's settings (scores start over);
  everyone else connects to them and follows. If Steam names nobody within 30 s, or the new host does not answer within
  20 s, players go back to the menu as before. `host_migration=0` under `[net]` turns it off.
- **Per-player pings in the log:** in a Steam lobby every client pings the host and every other client every 2 s
  (`peer_ping=1`, the default; the mesh can stay off). Each client logs its own row and the host logs everyone's, in
  the health lines every 5 s, e.g. `client: ping: slot2 -> host 48 ms (steam 45); slot1 61 ms (steam 58) loss 12%`.
  The figure is the median of the last 8 pings; `steam` is Steam's own estimate for the same link.
- **Mesh v2** (with `mesh=1`): see the mesh entry above.
- **Proximity voice chat**, off by default: `voice=1` under `[net]` turns it on. It needs it on the host and on every
  player who wants to talk or listen. It uses Steam voice (your default microphone; Steam must be running) and sends while you speak above a level: no key to hold. You hear other players at full volume
  within 5 m, fading out by 30 m, from the side they stand on. A fighter whose consciousness drops below 30% of full,
  or who is knocked out or dead, is cut off. The dead and waiting players hear the living from their camera, and talk
  only to each other, at full volume. A `> ` before a name tag shows who is talking. Keys under `[net]`:
  `voice=0` (the default) turns it off (the host's `voice=0` turns it off for the whole session); `voice_mode=ptt` sends only while
  `voice_key` is held (default `v`; a letter, a digit, `f1`..`f12`, `mouse4` or `mouse5`); `voice_level_db=-40` is the
  open-microphone level (`-60` picks up quiet speech, `-30` only a firm voice); `voice_near_m=5`, `voice_far_m=30`;
  `voice_cutoff=30` (percent of full consciousness); `voice_volume=100` (0..200). Voice always goes through the host,
  also with `mesh=1`; a `role=server` host relays it and records and plays nothing.

### Fixed in 0.7.0-pre4

- **Players dropped from Steam lobbies:** the host no longer drops a client 15 s after it joins, nor one that is
  still loading a map (up to 60 s) or spectating; "only bots spawn" came from this. Fixed on the host, so it helps
  pre3 clients too.
- **Crash on quit** after a Steam session (the game closing with an error on exit).
- **Mid-fight engine crashes** on a worker thread: the game's vertex-paint tasks read a fighter's mesh while armour came
  off or went on. Armour changes the mod replays now wait (up to 1.5 s) until that fighter's paint tasks are done.
- **Black screen while spectating after a death:** the camera fade is cleared and the game's vignettes (which follow
  your dead fighter's consciousness) are hidden while you spectate, and come back when you respawn.
- **Automatic crash reports** only for real crashes, once each (a fault the game survived is no longer reported).
- The **MULTIPLAYER** button's label shrinks to fit its ribbon.

## Steam lobbies (default, Phase 1)

- `role=steam` (the default in a fresh `HSMMod.ini`) adds a **MULTIPLAYER** button under Free Mode on the main menu.
- The Multiplayer panel offers: Host lobby (friends or public), Invite friends (Steam overlay), Find public lobbies,
  and Leave. Friends can also join from the Steam friends list (rich presence) or an invite, which launches with
  `+connect_lobby`.
- Joined players wait on their own main menu. When the host starts any fight or enters the Tavern hub, every lobby
  member's game follows automatically, with the host's mode settings copied. Clients cannot start fights on their own
  while joined, but can always return to the menu. A player who joins while the host is already in a level is sent
  straight there.
- Traffic goes through Steam's relay network, so no port forwarding is needed. Lobbies and joins are checked for mod
  protocol and game build, and incompatible lobbies show the reason.

## Up to 20 fighters with their own loadouts (Phase 2)

- **Loadouts**: each player's own fighter is exported from their game (Free Mode: `Free Mode Player Character 1`;
  Progression: `Player Character`) into an `SG_GameProgress_C` SaveGame serialized in memory. The engine deep-copies
  armor and weapon maps and reloads classes by path on the other side. Blobs of up to 256 KiB are chunked and
  CRC-checked; the host gives every slot a fresh blob id and relays it to all players.
- **Host**: slot 0 is the host's stock fighter. Each client gets a Willie spawned like the stock spawner does it
  (deferred spawn, passport copied before `FinishSpawningActor`, the same height scaling), possessed by a plain
  `AIController` with no brain. The client's movement, arm and action input drive it through Willie's own
  `InpAxisEvt_*` / `InpActEvt_*` events, and the client's camera aim through `SetControlRotation`. Spawn spots
  spread out from the host over the level's `BP_SpawnerPoint_Willies` (farthest-point sampling, ring offsets when
  points run out). A fighter spawns once the client reports Ready in the level (20 s timeout) and its loadout has
  arrived (5 s grace, then the stock player-2 loadout).
- **Clients** fight as their own stock player 0, which mirrors the host's pose for it. Every other fighter appears as
  a brainless puppet wearing that player's loadout, driven by host snapshots.
- The game's stock local "player 2" is no longer used.

| Area | Behaviour |
|---|---|
| Load / vanilla safety | XInput proxy; `role=off` or an unknown build = pure passthrough |
| Engine access | Runtime reflection by name; startup self-test (`Add_IntInt` layout, object index round trip, a ProcessEvent call) or it disables itself |
| Transport | Steam relay (ISteamNetworkingMessages): reliable channel (hello/welcome/travel/spawn/blobs/events), unreliable channel (input 60 Hz, snapshots 30 Hz); every packet decoded and validated before the game thread sees it |
| Host | Up to 20 fighters; snapshots 23 body bones + vitals per fighter to every client; announces spawns, despawns and deaths |
| Client | Captures its input and blocks it locally (camera look/turn still local); velocity-tracks its fighter and puppets to host poses; copies vitals; plays deaths on host events |
| Damage authority | Clients block all `...ComponentHitSignature` delegates while joined, so Chaos contacts never run damage locally |

## Install (every player)

1. Copy `build/dwmapi.dll` to `Half Sword/HalfswordUE5/Binaries/Win64/`.
2. Proton/Linux only: set Steam launch options to `WINEDLLOVERRIDES="dwmapi=n,b" %command%`. Paste only that line; if the quotes
   came out curly, use the form without them: `WINEDLLOVERRIDES=dwmapi=n,b %command%` (#869). Launch through Steam:
   starting Proton by hand outside Steam's runtime falls back to software rendering or crashes the D3D12 renderer.
3. Start the game once to create `HSMMod.ini` (same folder; default `role=steam`). Direct IP (`role=host`, `role=client`, `host=`, `port=`) was removed in 0.8.0: an old
   value is logged once as ignored and Steam is used. Players join through Steam lobbies.
4. Logs go to `HSMMod.log` in the same folder.
   **UE4SS:** nothing to install. `dwmapi.dll` carries a UE4SS build (`third_party/ue4ss`) and unpacks it to `ue4ss/` next
   to the exe, keeping any file already in that folder. Any other `UE4SS.dll` in `ue4ss/` (older, newer
   or your own) is replaced with the bundled 4.0.0, with no question; your mods and settings there stay. An old-layout `UE4SS.dll` or
   a 2.x `xinput1_3.dll` gets `.off` on its name, and mods in an old `Mods` folder beside the exe don't move. The
   console and cheat manager mods are off in the unpacked `mods.txt`. The log says `ue4ss: bundled build installed`
   or `replaced another build`. HSMMod
   chain-loads UE4SS from its worker thread (`ue4ss_load.cpp`, never DllMain): `ue4ss/UE4SS.dll` (UE4SS 3.x layout),
   else `UE4SS.dll` next to the exe. Updating UE4SS later overwrites HSMMod's proxy, so copy ours back (the
   multiplayer page warns when the `dwmapi.dll` next to the exe is not ours). `[mod]` in `HSMMod.ini`: `ue4ss=1`
   (default; 0 skips it) and `ue4ss_order=after` (default: after HSMMod's ProcessEvent hook is installed; `before`
   loads UE4SS first). `hook_relay=jmp` (default) builds the jump behind each of HSMMod's hooks as `mov rax; jmp rax`,
   which UE4SS follows correctly when it hooks the same function later; `hook_relay=legacy` brings back MinHook's stock
   `jmp [rip]` (`shared/session/hsm_relay.h`, public #3172). The log says `ue4ss: loaded <path> (<version>)`, `ue4ss: none`, `ue4ss: off (ue4ss=0)` or the
   failure with its Windows error. A UE4SS 2.x install (proxy `xinput1_3.dll`) loads itself and is only noted in the
   log. UE4SS mods are never synced; every player installs their own. Bug reports and crash reports carry the UE4SS
   version and the names (only) of the enabled UE4SS mods (`Mods/mods.txt`, folders with `enabled.txt`). The load
   order is unproven until the in-game spike.
   With `ue4ss_order=after`, `ue4ss_wait=1` (default) holds UE4SS back until the game has made its first ProcessEvent
   call (at most 60 s; `shared/session/hsm_ue4ss_wait.h`, public #4221): UE4SS's stock BPModLoaderMod otherwise looks
   up an engine default object that start-up has not made yet and crashes at the splash screen. The log says
   `ue4ss: the game made its first ProcessEvent call after N ms; loading UE4SS`; `ue4ss_wait=0` loads it at once.
5. Every player needs the same HSMMod build. The lobby names anyone on another build ("Bob on 0.6.5 - update") and the
   host cannot start a match until it matches; `allow_build_mismatch=1` in `HSMMod.ini` overrides this for testing.
   From 0.8.0-pre26 the build ends with the first 12 hex digits of the SHA-256 of the mod's own `dwmapi.dll`
   (`0.8.0-pre26 (3dc8f7c) #1a2b3c4d5e6f`, logged at startup as `build: ...`), so only identical DLLs match: everyone
   on the same release matches, a DLL built yourself does not. Two people building the same commit get different
   hashes too; use `allow_build_mismatch=1` on the host when testing such builds together.

## Matches, teams and bots (Phase 3)

- **Lobby settings** (Multiplayer panel, host edits, everyone sees them): mode (Carnage, 2 teams, 3 teams,
  Players vs bots), score limit, optional time limit, friendly fire (off by default). Each player picks a team
  ("My team"); the host clicks a player's row to move them, and "Auto-balance teams" clears the host's moves.
  Players without a pick go to the smallest team when the match starts.
- **Match flow** (host-run, in any fight level except the Tavern hub, with 2+ players or Players vs bots):
  5 s countdown, then one point per kill for the killer's team (or the player in Carnage). A teamkill or
  suicide costs a point; deaths with nobody to blame cost nothing. The first to the score limit wins; with a time
  limit the leader wins when time runs out, and a tie goes to sudden death. A 10 s results screen is followed by an
  in-place rematch (everyone respawns, no level reload).
- **Duel** is fought in rounds: the last one standing takes the round, and the first to the score limit wins. After
  the respawn delay everyone comes back together, and the weapons dropped in earlier rounds are cleared. Hold **G**
  for 1.5 s during a round to give it up: you are out of that round (one on one, it goes to the other), no kill is credited, and the kill
  feed says "gave up". G is also the game's talk key: while it is held the game's own give-up already shows on your
  fighter (it slows down and cowers), and letting go before 1.5 s cancels both.
- **Kill credit** comes from weapon hit events: the last weapon holder to hit a fighter within 60 s gets the kill.
  With friendly fire off, weapon hits between teammates are dropped before the game computes damage.
- **Respawns** after the respawn delay at the team's side of the map: the level's Willie spawn points are split
  into one contiguous arc per team, and each respawn picks the point farthest from living enemies.
- **Team colours**: armor fabric is tinted red / blue / green / gold on every machine; Carnage keeps
  everyone's own colours.
- **Players vs bots**: the host's stock foes become synced bots, and each cleared wave brings one more bot of a
  higher rank (up to 10 at a time) from the game's own random-character generator. Bots never score; the bots win
  when every player is down at the same time.
- **Progression**: fights are co-op against the event's opponents (synced as bots). When they are all down, or every
  player is, the host returns everyone to the Tavern hub.
- **Multiplayer career** (`progression_save=1` under `[net]`, the default; `session/hsm_mp_career.h`): a session's
  Progression plays on a career of its own, `HSMMP_Progression.sav` next to `GameProgress.sav`, one per machine. The
  first time starts a new character (character creation in the Tavern, no tutorial); after that it is read in when the
  session enters Progression, and written in the Tavern after each fight, when the session leaves Progression and when
  it ends (the one before the last write is kept as `HSMMP_Progression.prev.sav`). The single-player save is never
  changed: the game's own Load Game and Save Game borrow its slot for a moment, and the player's save goes straight
  back. The log says `career: ...` at every step. `progression_save=0`: the session plays on the single-player career in
  memory and keeps nothing.
  Three career slots (`progression_slot=1|2|3` under `[net]`, the SETTINGS page's PROGRESSION SAVE SLOT): slot 1 is
  `HSMMP_Progression.sav` as before, slots 2 and 3 are `HSMMP_Progression_slot2.sav` and `_slot3.sav`, each with its own
  `.prev.sav`. The pick counts the next time Progression starts; a career in memory is written back to the slot it came from.
- **A co-op fight's end on every career** (`progression_fight_end=1` under `[net]`, the default; ProgressionResult 69,
  `session/hsm_career.h`): the host tells every player how the fight went, and each machine does what the stock end
  screens would have to its own career. The game's own capture runs (each limb heals 10, between 25 and 100; a clean win
  keeps the gear held and worn); a win pays every player the whole purse and half of it as reputation; a Tourney won
  ranks every player up; the time moves one step on the host's clock (a travel carries its Day Time and Day Count). The
  next fight starts with those injuries; the Innkeeper heals them. A death is a hard loss: no Hell, no new character.
  `progression_fight_end=0`: only the host's purse is paid.
- **A co-op fight as the stock game plays it**: a fight is won once every opponent is out (dead, given up or downed); a
  hired mercenary fights on the players' side and need not fall, and Carnage's NPCs fight each other too (each adopted
  fighter keeps its stock side). After the win the fight waits for any player to hold G, at most 2 min, and blows still
  count (`progression_claim_g`). A multi-round contest plays its rounds in the same arena, the purse paid after the last,
  a time step every third round, a Tourney's champion before its final (`progression_rounds`). A Brawl starts everyone in
  pants, Blossfechten in its training gear. The host starts where the stock spawner put the player, the others round it
  clear of every fighter and spawner. Both options under `[net]`, the host's, default 1; `0` is the old behaviour.
- **One world for everyone**: stock fighters that are not part of the match are removed on every machine, and the
  stock death/win screens are blocked during a session match (no slow motion, no input lock, and no Progression
  career reset on death).
- **Pause menu**: in a session match, Esc opens the mod's own pause menu (MENU) and the fight does not pause. A paused
  game stopped your fighter on every other screen, and a host's pause sent the clients back to the main menu after 7 s.
  Its buttons are RESUME, PLAYERS (the PLAYERS and NETWORK tabs), LOADOUT (the trial, only with `loadout_trial=1`),
  CHANGE LOADOUT, GAME SETTINGS, MOD SETTINGS (HELP IMPROVE THE MOD, MENU LOOK, voice), REPORT A BUG, BACK TO LOBBY (the
  host's ends the match for everyone; a guest's takes only that guest back to the lobby; dimmed during a Crypts run,
  with no lobby, and for a guest in a Progression fight), LEAVE TO MAIN MENU and QUIT TO DESKTOP. The three leaving
  buttons ask for a second click within 4 s. A dimmed button says why when clicked. The old `mod_pause` key is gone
  (it logs "config: mod_pause is gone; the mod's pause menu is always used" once).
- **Dropped weapons and armour are cleared** in an owner-sync match, so a long fight does not pile them up: in Duel at
  each new round, in Carnage and teams at each rematch (and, with the lobby's Clear ground row, every 30 s to 10 min
  in a match, Every 2 min to start with), and in Survival and Zombies a minute after each piece was dropped (standing
  next to it does not keep it). Level props (barrels, stools) and armour the level already had stay.
- **Survival loot**: about 2 s after a bot falls it lets go of its weapons and sheds two of its armour pieces for the
  players to pick up; its body goes 45 s later with what it still wore. The break between waves is a minute of
  looting; hold **G** to vote to skip it, and the next wave starts once every player has voted. Zombies keep their
  stock disintegration and a 10 s break.
- **HUD** inside the game's own `UI_HUD`: score line and clock, respawn countdown, kill feed, and a scoreboard while
  Tab is held.

## Kick, ban and votekick

Chat commands, run by the session host (the console of a `role=server` host takes the same words without the `/`, in
`HSMMod.cmd` next to the log):

- `/players`: the slots and names. `/kick <who>`: out now; they can join again straight away.
- `/ban <who> [30m|2h|7d|perm]`: out and kept out (default permanent); written to `HSMMod.bans`. `/unban <who>`,
  `/bans`. `<who>` is `#slot`, a name or a unique start of one.
- `/votekick <who>` (`/vk`), `/yes`, `/no`, in every hosted session (VOTE KICK on the pause menu's PLAYERS tab and the
  vote bar's YES and NO send the same). A passed vote (more than half of the players besides the target) keeps the
  player out for 15 minutes.
- `role=server` only: `/voteban <who>` (`/vb`, or VOTE BAN on the PLAYERS tab). It passes with two thirds of the players
  besides the target (rounded up) and bans the player for 7 days (in `HSMMod.bans`; `/unban` lifts it early).
- `server_admins=` (Steam IDs) may kick and ban from the chat; `votekick=0` (or `server_votekick=0`) turns votes off.

A kicked or banned player goes back to the main menu, and the multiplayer page opens with the reason in red.

## The lobby page, notices and the menu look

The host sets the match on tabs, in this order: **MODE**, **MAP**, **RULES**, **MODS** and **CLASSES** (only in a lobby
that uses classes). RULES has a sub-tab for each part of the mode (**MATCH**, **COMBAT**, **TEAMS**, **GEAR**,
**WORLD**), and a mode shows only the sub-tabs it has rules for. Duel and Last man standing are one mode card (Duel
with exactly two players, Last man standing with any other number; `match/hsm_mode_merge.h`). A rule with named choices
opens a dropdown list; a number steps with - and + or takes a typed value. START MATCH stays on screen: when it is
dimmed, the reason sits under it and a click shows the same reason as a notice. Notices (a refused click, a Crypts
reminder, a new host) stack at the top right of the screen and fade on their own. The text comes from
`match/hsm_notice_text.h`; the look rules (type scale, the dimmed look of a disabled control) are in `docs/UI_STYLE.md`.

A new lobby starts from these defaults: MODS has Mods allowed Vanilla, **Classes** Off (Off, On or Unrestricted, a
dropdown that works with every Mods allowed value; the CLASSES tab and YOUR CLASS show only while it is On or
Unrestricted), Block HS Enhancer On and Official builds only On. In RULES (WORLD), **Clear ground** is Every 2 min (Every 30 s,
1, 2, 3, 5 or 10 min; there is no Off) and **Time of day** is Midday (Morning, Midday, Evening, Night; "Map's own" is
gone, and an older host's reads as Midday). Clear ground travels in seconds as the lobby key `hsm_clrs`; the old
whole-minute `hsm_clr` still goes out (30 s to 2 min as 2, 3 min as 3, 5 and 10 min as 5) and an older host's Off reads
as Never. The Classes row travels as `hsm_mcls` (0, 1, 2); `hsm_mrule` stays the Mods allowed digit, and an older
build's 5 and 6 read as Anything with Classes On and Unrestricted. Neither changes the wire protocol.

Three keys in `HSMMod.ini` set how it looks and where the chat opens:

| Key | Default | What it does |
|---|---|---|
| `ui_style` | `classic` | `classic` (dark panels, the default), `game` (the game's own art and typefaces) or `dark` (that art shaded dark). MENU LOOK under SETTINGS or MOD SETTINGS writes it; it applies from the next start (`ui_style_moved=1` marks the one-time move of the default from `game` to `classic`). |
| `hud_opacity` | `1` | How solid the match HUD, the chat and the fighter card are, `0.3` to `1`. |
| `chat_key` | `enter` | The key that opens the chat: `enter`, `t`, `y` or `u`. |

`mod_pause` is gone: the mod's own pause menu is always used in a session match, and a leftover `mod_pause=` line logs
"config: mod_pause is gone; the mod's pause menu is always used" once.

## Lobby mod rules

The host of a lobby chooses which mods its players may run, in `HSMMod.ini` under `[mod]` or on the MODS tab in game.
Only the game folder counts: paks under `Content/Paks`, UE4SS mods that are on and proxy DLLs beside the exe are a
player's mods. Nothing outside the game folder is looked at, and no list judges a mod: the host's mode decides.

- `mod_rule=vanilla` (default): no mods. UE4SS alone is fine; its mods and its stock console mods aren't. `maps`: map
  paks (a pak with a map that replaces no stock file and has nothing under `/Game/Mods`) and proxy DLLs. `bundle`:
  exactly the files of the lobby's modpack (`pack=`). `custom`: the list in `mod_allow=`, or, when it is empty, whatever
  the host runs ("Same as host"). `anything`: every mod. An `HSMMod.ini` that already has a `mod_rule=` line keeps it.
  The older words `mod_rule=classes` and `mod_rule=unrestricted` still mean `anything` with that Classes setting.
- `mod_classes=off` (default) | `on` | `unrestricted` is the Classes row, with any `mod_rule`: `on` gives each player a
  class held to the class power limit, `unrestricted` has no limit (expect glitches). The launcher's Unrestricted
  warning reads `mod_rule` alone, so it sees `unrestricted` only with `mod_rule=anything` (written as
  `mod_rule=unrestricted`).
- `block_hse=1` (default) refuses anyone running HS Enhancer unlocked, in every mode; `0` lets them in. A joiner never
  has to remove it: its keys are held there (below). A host who runs it itself always allows it, and the lobby list says so. (Older builds wrote `mod_cheats=block|allow`; it is still read.)
- `mod_official=1` (default) takes official HSMMod releases only (checked against the release's `dwmapi.dll` by the
  update check); `0` takes any build. A self-built HSMMod cannot turn it on. An `HSMMod.ini` that already says
  `mod_official=0` keeps it.
- `mod_allow=A.pak, B*1a2b3c4d, +Needed.pak`: the custom list. `*` pins the first 8 hex digits of the file's SHA-256,
  `+` makes a mod required.

A player whose mods a lobby refuses isn't told to delete anything: the browser row reads `Restart: N mods off`, Join
asks once (RESTART AND JOIN), and the mod turns those mods off (`Name : 0` in `mods.txt`, `.off` on paks and DLLs),
restarts the game and joins the lobby again. Everything comes back when the game closes. HS Enhancer isn't turned off
or uninstalled: every game starts with its features off in `%APPDATA%\Half Sword Enhancer\config.ini` (its keys kept),
and where a lobby refuses it, HSMMod holds its keys back (it sits in HSE's place in the game window), so no restart is
needed. With a feature still on at the join, the restart locks it whole for one game (`Restart: HS Enhancer locked`):
`config.ini` is copied to `HSMMod-hse-own.ini` first and comes back when the game closes. What a restart can't fix (a mod the lobby requires, more than 96 mods) keeps
the plain refusal. A rule change
mid-lobby runs the same flow: everyone sees `Host changed mods: ...`, and a player who no longer fits gets RESTART AND
REJOIN or LEAVE LOBBY inside the host's 60 s grace. Details: `docs/PLAN_MOD_RULES.md`.

These four keys can be edited while the game runs: save `HSMMod.ini` and the lobby takes the new rule within 2 s.
The host can also change the first three on the lobby's MODS tab; the tab writes them back to `HSMMod.ini`.

What players see:

- The lobby list marks a lobby whose rule refuses your mods, with the reason ("Blocks HSEnhancer", "Vanilla only",
  "Remove Foo.pak +2", which means two more mods have to go as well). A rule other than the default shows next to the map ("mods: Vanilla").
- Every player needs the same HSMMod file as the host. Someone on another build is refused at the join with both
  build hashes, unless the host sets `allow_build_mismatch=1`.
- After joining, your HSMMod sends the host the names and hashes of your mods (paks under `Content/Paks`, enabled
  UE4SS mods, proxy DLLs next to the game, a detected HS Enhancer, locked or not). Nothing else is read. Proxy DLLs such as ReShade's
  `dxgi.dll` are listed but never refused by a rule. You get your fighter once the host has checked the list; until
  then you can chat, but chat commands and votes wait. If your mods do not fit, you go back to the menu and the
  multiplayer page says what to remove or install.
- If the host changes the rule during a session, everyone sees the new rule in the chat. A player who no longer fits
  has 60 seconds to fix it before the host removes them. A removal is not a kick or a ban, so they can join again
  once they fit.
- Players on the same HSMMod build as the host also answer a check of HSMMod's own code every few minutes. A player
  who fails it three times is removed. `mod_challenge=0` on the host turns this off.
- The lobby's MODS tab shows the rule in force and every mod anyone in the session runs: its kind, what HSMMod
  knows about it (cheat, gameplay, cosmetic, map), who runs it, and why the rule refuses it. Everyone in the lobby
  sees the list (file names and hashes only). The host also sees who it is still checking.
- `mod_rules=0` turns all of it off on that machine: no rule for your lobbies, no build check, no lobby-list marks.

## In-game bug reports

Type `/bug <what went wrong>` (or `/report ...`) in the chat, or use REPORT A BUG on the multiplayer page. The first
session fight of each game run shows this hint in the chat. The mod sends the text, a few facts (mod and game
build, protocol, host/client, sync mode, level, match mode and phase, player count, Windows or
Wine version) and the end of `HSMMod.log` and `HSMMod.prev.log` (at most 3 MB each) over HTTPS to the report relay
(`report_url` in `HSMMod.ini`, default `https://reports.dudiebug.net`).
The relay opens a public GitHub issue with the text and the facts only (label `in-game-report`) and keeps the logs
in a private repository. Before sending, Steam IDs and IP addresses in the logs become salted hashes (`steam:1a2b3c4d`,
`ip:5e6f7a8b`, IPv6 `ip6:...`; the salt is new for every report, so reports cannot be matched up) and the profile folder name in
paths becomes `<user>`. Player names stay in the logs.

When a session player files a report, every other player sees "<name> filed a bug report. Type /sendlog to add
your log, or /nolog." `/sendlog` within 2 minutes adds that player's own log to the same report; nothing is sent
otherwise. One report per player every 30 seconds (the relay allows 20 an hour and 60 a day per address; when it
refuses, its own reason is shown); the host relays one share per player per minute.

The only web requests are `/bug` and `/sendlog` (below) and the update check (next section); WinHTTP is loaded from
System32 only then. `reports=off` in `HSMMod.ini` turns the report commands off.

## Update check

At startup the mod makes one HTTPS request to `api.github.com` (the public releases list of
`Dudiebug/halfsword-multiplayer-mod`) with the header `User-Agent: HSMMod/<version>`; nothing else is sent, no IDs and
no names. The log says `update: HSMMod <new> is available (this is <cur>): <link>`, `update: up to date (<cur>)` or
`update: check failed (<reason>)`. When a newer release exists, the multiplayer page shows "HSMMod 0.7.0-pre3 is out
(you have 0.7.0-pre2). Get it from GitHub: Dudiebug/halfsword-multiplayer-mod", and the chat repeats it once a few
seconds into the first fight level. Nothing is downloaded or installed. A prerelease build is offered prereleases and
full releases; a full release only full releases (`session/hsm_version.h`). `update_check=0` under `[net]` in
`HSMMod.ini` turns it off. `build.sh` passes the nearest `v*` git tag so a prerelease build knows its number
(`kModVersion` is "0.7.0" for every 0.7.0 prerelease): tag the commit before building a release.

## Global ban list

At startup the mod also makes one HTTPS request to `<report_url>/v1/bans` (reports.dudiebug.net by default) with only
the `User-Agent: HSMMod/<version>` header. The answer is a list of SHA-256 hashes of banned Steam IDs
(`session/hsm_global_bans.h`), kept in `HSMMod.globalbans` beside the game exe for a start without an answer. The mod
checks that list as well as the one built into the DLL: a listed account can't host or join, hosts refuse it, and its
lobbies are hidden. The log says `bans: N on the server list`, or why it fell back to the cached one. The owner adds
an account on the relay (`hsm-ban add <SteamID64>`), with no release.

**Help improve the mod.** `help_improve=1` under `[net]` (default `0`, off) is the switch behind the **HELP IMPROVE THE
MOD: ON/OFF** button under SETTINGS on the multiplayer page and under MOD SETTINGS in the pause menu; the button
writes the key back to `HSMMod.ini`, and nothing else in the file changes. The first MULTIPLAYER click asks once (YES
turns it on, NO THANKS or Esc leaves it off; `help_improve_asked=1` records the answer). It is never turned on without
that answer.
When on, your HSMMod log (same redaction as above: Steam IDs, IPs and your Windows user name removed; player names
stay) is sent to
the bug report server whenever someone in your lobby files a report, without waiting for you to type `/sendlog`. And if
your last session crashed (`crash: fault` in `HSMMod.prev.log`), the next start files a crash report by itself: the
report server passes the crash line, the match facts and the end of that session's log to Sentry, the private crash
tracker the maintainers use, and nothing goes on a public issue. When that report is filed in the menu, it is shared with
the next session you join within 30 minutes, so the players there who also turned it on add their logs (their logs
still hold the crashed session if they kept playing). Off, nothing is sent unless you type the command; after a crash
the chat says once where the button is. When on, the session health lines also carry a hit audit (`hit audit (help
improve):` per striking weapon class and component: contacts, sent, gated, limited, coalesced, no-claim, blocked; and
claims replayed on you by striking component with their damage), kept in the log only.

## Command-line options and the agent bridge (testing)

All optional; several instances can share one install.

| Flag | Effect |
|---|---|
| `-hsmrole=steam\|server\|off`, `-hsmname=NAME` | override `HSMMod.ini` |
| `-hsmtag=NAME` | per-instance files: `HSMMod-NAME.log`, `HSMTest-NAME.json` |
| `-hsmauto=/Game/Maps/...` | a host/solo instance opens that Free Mode level by itself |
| `-hsmquit=SECONDS` | quit cleanly after that long |
| `-hsmtest=all` | run the in-game probes (below) |
| `-hsmbridge=PORT` | agent bridge on `127.0.0.1:PORT` (never off-machine) |
| `-hsmmirror=DELAY,JITTER,LOSS[,OFFSET]` | offline: the mirror test bench (a stand-in of your own fighter fed through a simulated link, see `mirror.h`) comes on in every fight level, e.g. `-hsmmirror=80,10,1` |

The bridge takes one command per line and answers with one JSON line (`tools/hsmctl.py PORT CMD...`):
`state`, `widgets`, `threads`, `stack [thread-id]`, `window`, `key NAME [tap|down|up]`, `click X Y`,
`axis NAME VALUE MS`, `action NAME down|up|tap`, `open LEVEL`, `pause on|off`, `exec CONSOLE-COMMAND`, `shot`, `quit`,
`prof start [SECONDS] [TIMELINE_MIN_US]|stop|status` (the Blueprint profiler, below).
`stack` suspends a thread for a moment and returns its unwound `module+offset` frames; resolve them with the Ghidra
project in `re/`. If the game falls behind loading or rendering, a player pawn is spawned by the mod itself.

## Blueprint profiler

Shows where the game thread's time goes: every Blueprint function the game runs, every ProcessEvent call (ticks,
input, hit and overlap delegates, timelines), and HSMMod's own hooks and subsystems. It works in any role except
`role=off`, solo or online.

1. In game, press **Ctrl+Shift+P**. A beep (and, in a match, a chat line) confirms the start.
2. Play the part that is slow. The capture stops by itself after 30 s or when the level changes, or press
   Ctrl+Shift+P again.
3. Next to the game exe (`Binaries/Win64`) there are now two files:
   - `HSMProfile-<date>-<time>.txt`: frame times (avg, p50, p95, p99, max), the top functions by **self** time (the
     function's own Blueprint nodes and the native engine calls it makes directly) and by **inclusive** time (with
     everything it called), per frame, with call counts and the longest single call, and the 10 slowest frames.
   - `HSMProfile-<date>-<time>.json`: a timeline of every call of 20 µs or more and every frame. Open it in
     <https://ui.perfetto.dev> (or `chrome://tracing`, or speedscope) and jump to a slow frame from the text report.

Kinds in the report: `event` = called through ProcessEvent, `bp` = a Blueprint function body run by the script VM
(also when another Blueprint called it), `hook` = HSMMod's hooks on that function, `mod` = an HSMMod subsystem
(`HSMMod session tick`, `HSMMod pump: ...`). Native engine work that no Blueprint asked for (physics simulation,
animation, rendering) happens outside these calls: compare the frame time with the top inclusive rows to see how
much that is.

Costs: nothing measurable when no capture runs. While recording, every Blueprint call costs about two timestamps
and a table lookup on the game thread; the report prints the measured cost per call and the estimated total, which
is included in the times shown, so frames run somewhat slower while recording. Stopping writes the files on the
game thread (a short hitch; the timeline is capped at 1 million calls). The agent bridge's `prof start 120 50`
records for 120 s (at most 300) with a 50 µs timeline threshold (`0` keeps every call).

## Recorder (testing)

`record=1` under `[mod]` in `HSMMod.ini` records every fight level to `HSMRec-<date>-<time>.hsmrec` next to
`HSMMod.log`: every fighter's physics bodies, held weapons and grip at 60 Hz, vitals at 15 Hz, every physics object of
the level (furniture, dropped weapons, loose armour) while it moves, your own input (axes, buttons, camera) at 60 Hz, and
events (grabs, pick-ups, drops, grip changes, falls, damage, severs, hits, deaths, breaks, button presses). Off by default;
nothing is uploaded. Files are about 40 MB a minute with 6 fighters. Read them with `tools/hsmrec.py` (`summary`,
`events`, `csv`). Format and limits: `docs/PLAN_RECORDER.md`.

## In-game test harness

Give each run a fresh alphanumeric tag. For example, use `-hsmtest=all -hsmtag=host001` after checking that
`HSMTest-host001.json` does not exist next to the game exe. You can replace `all` with a comma list of probe names.
Load any Free Mode level. In about six seconds the harness spawns a test fighter and puppet, checks them and
removes them. Keep the new report and the matching log. If the game stalls or writes no report, leave the run
pending. Never reuse a previous result, even for the same DLL.

From the matching game branch, check that report against the exact DLL. The harness uses the digest cached
at startup. A missing or different digest fails the check. For older reports, omit `--dll` to check only the probes
and game build.

```bash
.venv/bin/python tools/check_hsmtest.py "<game>/HalfswordUE5/Binaries/Win64/HSMTest-host001.json" --dll /path/to/candidate/dwmapi.dll
```

| Probe | Checks |
|---|---|
| `selftest` | Reflection layout and ProcessEvent |
| `passport_export` | Your passport serializes through `SG_GameProgress_C` |
| `passport_roundtrip` | Load-from-memory then save-to-memory reproduces the exact bytes |
| `passport_reject_garbage` | Bytes that are not a SaveGame are refused |
| `spawn_points` | The level has Willie spawn points (0 is expected outside arenas) |
| `spawn_fighter` | A mod-spawned fighter gets a plain `AIController` and `Player=true` |
| `spawn_puppet` | A puppet spawns with no controller |
| `puppet_drive` | Snapshot driving moves a puppet 150 cm toward a target |
| `tint_armor` | Team colour reaches the test fighter's armor (fails on a bare loadout) |
| `spawn_bot` | The random generator yields a bot with the stock NPC brain |
| `weapon_owner` | Weapons you hold resolve back to your fighter (kill credit) |

## Known gaps (next milestones)

- The sections above describe the original host-simulates-everyone sync, which was removed in 0.8.0. Owner sync is
  the only mode: each machine simulates its own fighter, the others are stand-ins driven by a 60 Hz pose stream, hits
  are claimed by the attacker and replayed by the victim's machine through the game's own damage code, and gore,
  grabs, dropped weapons and level props are synced. `sync_mode` in `HSMMod.ini` and `-hsmsync` are ignored (the log
  says so once). It needs the script VM hook: without it multiplayer refuses to start a session.
- Loadouts with no fabric armor show no team colour (adding a tabard is not done yet).
- Progression co-op: a fight's end does not yet add the opponent who beat you to your nemeses or give a Lord's Tourney its
  Baron armour, and a contest's next round reloads the arena, so what lies on the ground does not carry over.
- Direct IP (ENet) was removed in 0.8.0; servers and players use Steam lobbies.
- Next: a spectator host (`role=server`): the retail game plus this mod hosting with no fighter of its own and
  automatic match start/rotation. It is a hosted retail instance, not a dedicated server build.
