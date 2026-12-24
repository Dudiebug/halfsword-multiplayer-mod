# Half Sword Multiplayer Mod (HSMMod)

Online multiplayer for Half Sword in one drop-in DLL. No game files are changed; delete the DLL to go back to vanilla.

[![Discord](https://img.shields.io/badge/Discord-join%20the%20community-5865F2?logo=discord&logoColor=white)](https://discord.gg/QZcSFnwxra)
[![Latest release](https://img.shields.io/github/v/release/Dudiebug/halfsword-multiplayer-mod?label=download)](../../releases/latest)

> Everyone needs the same Half Sword build and the same version of the mod. Check your Steam branch before
> [choosing a download](#which-version-do-i-need). Use `/bug` in the game to report an issue.

**Community:** find players, get help and talk about the mod on the [HSMMod Discord](https://discord.gg/QZcSFnwxra).

## Contents

- [Which version do I need?](#which-version-do-i-need)
- [Install](#install)
- [Features](#features)
- [Settings](#settings)
- [Known limitations](#known-limitations)
- [Bug reports and privacy](#bug-reports-and-privacy)
- [Update check](#update-check)
- [Build from source](#build-from-source-linux-no-msvc)
- [License](#license) and [credits](#credits)

## Which version do I need?

It depends on the Half Sword branch you play in Steam (right-click Half Sword, Properties, Betas):

- **Default branch** runs Half Sword 0.6.1.5 (Steam build 24185754). Choose a release for this branch, such as
  [v0.9.3](../../releases/tag/v0.9.3).
- **0.7 beta branch** runs Half Sword 0.7.0.x. Choose a release ending in `-hs07`. If none is available, use
  [v0.9.1](../../releases/tag/v0.9.1).

Each version only starts on its own branch of the game, and players on different branches cannot play together.

## Install

**Half Sword Builds** is a small launcher on the [release page for your branch](../../releases) with this
version of the mod inside it: `Half-Sword-Builds-Windows.exe` on Windows, `Linux-Half-Sword-Builds` on Linux and Steam
Deck (run `chmod +x Linux-Half-Sword-Builds` first). Run it, press U to install the mod, pick a class if you want one,
and it starts the game through Steam. On Linux it also sets the Proton override from step 3. It can set your other mods
aside for online play (press I; press it again to put them back) and pack your logs into a zip (press L; nothing is
sent anywhere). The steps below do the same by hand.

1. Download `dwmapi.dll` from the [release for your Steam branch](#which-version-do-i-need).
2. Copy it into `<Half Sword>/HalfswordUE5/Binaries/Win64/`.
3. **Linux / Steam Deck (Proton) only:** Proton loads its own built-in `dwmapi.dll` unless told otherwise. In Steam,
   right-click Half Sword → Properties → General → Launch Options and set:
   ```
   WINEDLLOVERRIDES="dwmapi=n,b" %command%
   ```
4. **UE4SS (optional).** HSMMod loads UE4SS itself, so UE4SS mods keep working next to it:
   1. Install UE4SS as usual (its `dwmapi.dll` goes next to the game exe, the rest in a `ue4ss` folder).
   2. Copy HSMMod's `dwmapi.dll` over UE4SS's `dwmapi.dll` (HSMMod becomes the proxy and loads `ue4ss/UE4SS.dll`).
   3. Updating UE4SS later overwrites HSMMod's `dwmapi.dll` again: copy ours back. The multiplayer page warns when the
      `dwmapi.dll` next to the exe is not HSMMod's.

   UE4SS mods are never synced or sent: each player installs their own. Bug reports carry the UE4SS version and the
   names of the enabled UE4SS mods. An older UE4SS 2.x install (proxy `xinput1_3.dll`) keeps working without any of
   this.
5. Start the game and click **MULTIPLAYER** on the main menu. `HSMMod.ini` is created next to the DLL on first run.

Every player needs the same mod version and the same game build: keep Half Sword up to date in Steam on the branch your
mod version is for ([Which version do I need?](#which-version-do-i-need)). On a game build the mod has not seen, it checks the game's code first: it starts when it finds everything it needs, and otherwise logs "staying vanilla" and does nothing. Players on different game builds cannot play together: the multiplayer page says to update Half Sword in Steam.

## Features

### Playing together

- **Mode voting** starts on the host's **Mode** tab. Choose **Vote on mode**, then pick a different mode.
  Everyone gets 30 seconds to vote. The host counts as one yes. More than half the lobby must agree.
  A change to the player list cancels the vote. Passing selects the mode, and the host starts the match.
- **Rules → Combat** has a **Bone fragility** slider. At 100% it uses the host's usual bone snapping rate.
  Lower values make fractures from hits less likely. **Vanilla grabbing** defaults to off. In Progression,
  turn **One life** on to have players who die spectate the rest of that fight. They rejoin after the Tavern.
- **Giants** is under **Rules → Teams** in Teams and Team Duel. Each team gets one Giant.
- **Ping** is shown in the player list. There is no automatic ping cutoff. Slow motion is disabled during matches.

- **Steam lobbies:** host for friends or in public, invite through the Steam overlay, join from the friends list.
  Traffic goes through Steam's relay network, so no port forwarding is needed.
- **Up to 20 players** with their own loadouts, carried over from each player's game, plus bots. A new lobby starts at
  8; the host raises the Player limit row (RULES, MATCH).
- **The lobby page:** the host sets the match on tabs, in this order: **MODE** (the mode cards), **MAP**, **RULES**,
  **MODS** (which mods players may run) and **CLASSES** (only in a lobby that uses classes). RULES has a sub-tab for
  each part of the mode: **MATCH**, **COMBAT**, **TEAMS**, **GEAR** and **WORLD** (the time of day, for one); a mode
  shows only the ones it has rules for. A rule with named choices (Gear, Win by, Time of day and so on) opens a list
  when you click it; a number steps with - and + or takes a typed value. Everyone sees the host's choices, and a click
  on something only the host changes says so.
  MODS has four rows. **Mods allowed** is Vanilla, Maps only, Bundle, Custom or Anything. **Classes** is Off, On or
  Unrestricted, and it works with any of those: On gives everyone a class held to the same power limit, and
  Unrestricted has no limit, so expect glitches and possibly crashes for everyone (picking it asks first).
  **Block HS Enhancer** and **Official builds only** are On or Off. A new lobby starts with Mods allowed Vanilla,
  Classes Off, and both of those On. Under WORLD, **Clear ground** removes dropped weapons and loose armour every 30
  seconds, 1, 2, 3, 5 or 10 minutes (2 minutes to start with), and **Time of day** is Morning, Midday, Evening or
  Night on a map with a day cycle (Midday to start with). START MATCH is always on screen: when it is dimmed, the
  reason sits under it, and a click shows the reason as a notice. Messages from the mod (a refused click, a Crypts
  reminder, a new host) appear as notices stacked at the top right of the screen.
- **Match modes**, scores, chat and spectating with a follow camera behind the fighter you watch. Duel and Last man
  standing are one mode card: it reads Duel with exactly two players and Last man standing with any other number.
  **Blossfechten** is a swords-only training fight with no armour. **Brawl** is Carnage with bare fists: everyone
  spawns naked with no weapons, and your own gear is untouched afterwards.
  **Crypts** gives everyone 2 to 60 minutes (10 by default) to gather a kit in a Crypts run of their own, starting as a
  new random character of the lobby's tier (your own save is untouched); then everyone fights in what they found, in
  the Abyss or on the host's map, as Last man standing, Carnage, Teams, Tournament or another mode.
- **Name tags** over other fighters, hidden behind walls, in team colours in team modes.
- **Hold G to give up** in FFA, team matches and Duel: you die and the last player who hit you in the past 60 s gets
  the kill.
- **Host migration:** if the host of a Steam lobby leaves, another player takes over the lobby and reopens the map,
  and everyone else follows (scores start over).

### Combat sync

- **Owner sync:** your own machine simulates your fighter, so your body has no added latency. Other players are
  physics stand-ins driven by a 60 Hz pose stream.
- **Hits through the game's own damage code:** the attacker claims a hit and the victim's machine replays it on its own
  fighter, so armour, wounds, bleeding, knockouts and deaths work as in single player.
- **Gore, grabs, dropped weapons and level props:** severed limbs, stuck blades, dislocations, grabbing and carrying
  another player (alive or down), loose weapons everyone sees in the same place, and the level's barrels, stools and
  other loose props.
- **Fair grabs:** a player held by another can pull free; from 0.7.3 a hold is about as strong as the game's own grab,
  not an iron grip.
- **Stripping downed players:** a downed player's armour and clothes come off as on a downed NPC: grab the piece and
  press grab again.
- **Loose objects (from 0.8.0-pre1):** anything that starts moving mid-match (a thrown helmet, armour knocked off, a
  bridge pulled down, a snapped plank) gets the same name on every machine, each of its parts moves the same
  everywhere, and a joint that breaks on one screen breaks on all of them.
- **Shattering (from 0.8.0-pre2):** planks, crates and other breakables break the same way on every screen.

### Voice chat

Off by default. The host turns it on under VOICE CHAT in SETTINGS on the multiplayer page:

- **Proximity:** you hear players near you, from the side they stand on, fading out by 30 m.
- **Everyone:** every living player hears every living one.

Each player sets up their microphone there or under MOD SETTINGS in the pause menu: push to talk (`V` by default;
click CHANGE to pick another key), open mic with a threshold, or muted; the recording device; voice volume; and HEAR
MYSELF with a level meter. A badly hurt, knocked-out or dead fighter goes quiet, and the dead talk only to each other. A `> ` before a name
tag shows who is talking. Steam must be running.

### Pause menu and moderation

- **The pause menu:** Esc in a session match opens the mod's own menu over the fight, headed MENU. It says the fight
  goes on behind it, so you can still be hit; Esc closes it. The buttons, top to bottom:
  - **RESUME** closes the menu.
  - **PLAYERS** has two tabs. PLAYERS lists everyone: mute a player or set their volume; the host can kick or ban,
    everyone else can start a vote kick and vote YES or NO. NETWORK shows your role, your ping to the host and the
    direct links.
  - **LOADOUT** is a trial that is hidden unless `loadout_trial=1` is set in `HSMMod.ini`; it opens the game's own
    inventory screen over the match.
  - **CHANGE LOADOUT** brings the kit you edited in the game's own menu into the match without leaving it. Own gear
    only, only when you are out of the fight, and one change every 5 seconds.
  - **GAME SETTINGS** opens the game's own settings screen.
  - **MOD SETTINGS** has HELP IMPROVE THE MOD, MENU LOOK and the voice settings.
  - **REPORT A BUG** closes the menu and opens the chat with `/bug ` typed.
  - **BACK TO LOBBY** from the host ends the match for everyone and brings the lobby page back, with nobody leaving the
    lobby. From a guest it takes only that guest back to the lobby, where it waits for the host's next match; the
    others play on. It is dimmed during a Crypts run, when there is no lobby (a direct connection), and for a guest in
    a Progression fight.
  - **LEAVE TO MAIN MENU** leaves the session and goes to the main menu.
  - **QUIT TO DESKTOP** leaves the session and closes the game.

  The three leaving buttons ask for a second click within 4 seconds, and the line under the menu counts down. A button
  that does not apply right now is dimmed, not hidden, and a click on it says why in a notice at the top right.
- **Chat commands for the host:** `/kick <name>`, `/ban <name> [30m|2h|7d|perm]`, `/players`, `/bans`, `/unban`.
- **Vote kick:** `/votekick <name>`, then `/yes` or `/no` (the host votes too). A passed vote keeps the player out for
  15 minutes. On a `role=server` host players can also start a vote ban (VOTE BAN or `/voteban <name>`): it needs two
  thirds of the votes and bans the player for 7 days.

### Experimental

- **Direct client-to-client movement (on by default):** players in a Steam lobby send their movement, blows and other
  fight events straight to each other instead of through the host. The host relays again by itself if a direct path
  fails.
- **Detours (on by default):** the host picks a faster path for each pair of players from their measured pings. When A
  to C through B is quicker than A to C directly, B passes A's movement on as well. Only A and C can make or check
  those packets.
- **Hosting without playing:** `role=server` runs matches and rotates maps with no fighter of its own; players spawn at
  the map's start points. It runs a normal copy of the game and opens a public Steam lobby that players find in the
  game's lobby browser.
- **Modded maps:** put a custom map's `.pak` file in `HalfSwordUE5\Content\Paks\~mods` (create the folder if needed)
  and restart the game. The host's map picker lists the map after the stock ones, marked as modded. Everyone who joins
  needs the same pak file in their own `~mods` folder: a player without it (or with a different version) is told which
  pak to install and goes back to the menu. HSMMod never sends or downloads pak files.

### Crashes

If the game crashes, the last lines of `HSMMod.log` name the fault, and a small crash dump, `HSMMod.crash.dmp`, is
written next to the log in the game's `Binaries\Win64` folder. Please attach both, plus the newest folder under
`%LOCALAPPDATA%\HalfSwordUE5\Saved\Crashes\`, to an issue, or share them on the
[Discord](https://discord.gg/QZcSFnwxra).

## Settings

Settings live in `HSMMod.ini`, next to the DLL, under `[net]` unless noted. The defaults are fine for most players.

| Setting | Default | What it does |
| --- | --- | --- |
| `ui_style` | `classic` | The look of the mod's menus and HUD: `classic` (dark panels), `game` (the game's own art and typefaces) or `dark` (that art shaded dark). MENU LOOK under SETTINGS, or under MOD SETTINGS in the pause menu, changes it; it applies from the next start. |
| `hud_opacity` | `1` | How solid the match HUD, the chat and the fighter card are, from `0.3` (faint) to `1` (solid). |
| `chat_key` | `enter` | The key that opens the chat: `enter`, `t`, `y` or `u`. |
| `name_tags` | `1` | `0`: no name tags over other fighters. |
| `votekick` | `1` | `0` (host): turn vote kicks and vote bans off. |
| `help_improve` | `0` | `1`: same as HELP IMPROVE THE MOD in SETTINGS (see below). |
| `help_improve_asked` | `0` | `1`: the one-time HELP IMPROVE THE MOD question was answered; it is not asked again. |
| `reports` | `on` | `off`: no bug reports, log uploads or crash reports at all. |
| `ue4ss` (`[mod]`) | `1` | `0`: do not load UE4SS. |
| `ue4ss_order` (`[mod]`) | `after` | `before`: load UE4SS before HSMMod's own hooks. |

## Known limitations

- **Brawl:** weapons on the level's own racks and floors can still be picked up.
- **Crypts:** each player loots a Crypts of their own; you cannot meet the others there.
- **Direct IP was removed in 0.8.0.** Play through Steam lobbies; an old `role=host` or `role=client` in `HSMMod.ini`
  is ignored.
- Loadouts with no fabric armour show no team colour.

## Bug reports and privacy

Found a bug? Open the chat and type `/bug <what went wrong>`, or use REPORT A BUG on the multiplayer page or on the
pause menu in a session fight (it opens the chat with `/bug ` typed). You see "Sending...", then the issue link once
it is filed, or a short reason if it was not. Other players in the session are asked whether to add their logs
(`/sendlog` or `/nolog`).

`/bug` sends your text, the mod and game version, the match setup and your OS version to the report server, which
opens a public issue in this repository with those details. The end of your `HSMMod.log` goes along but is stored
privately with the maintainers, never on the issue. Before it leaves your PC, Steam IDs and IP addresses (IPv4 and
IPv6) in the log are replaced with one-off hashes and your Windows user name is removed from file paths. **Player
names stay in the log.** You can file one report every 30 seconds.

Apart from the update check below, the mod makes no web request unless you type `/bug` or `/sendlog`, or turn on
**HELP IMPROVE THE MOD**. It is **off unless you turn it on.** The first time you click MULTIPLAYER, the mod asks you
once: YES turns it on, NO THANKS (or Esc) leaves it off, and it never asks again. You can change it any time with the
HELP IMPROVE THE MOD button under SETTINGS on the multiplayer page or under MOD SETTINGS in the pause menu.

With it on:
- your log (redacted the same way) goes to the report server by itself when someone in your lobby files a report (for a
  crash report, the report server passes the end of it on to Sentry, as below);
- if your game crashed, the next start sends a crash report to [Sentry](https://sentry.io), the crash tracking service
  the maintainers use. It holds the crash line (error code and code offset), the versions and match setup listed above,
  and the end of your log from that session (redacted the same way). It goes through the report server, so Sentry does
  not see your IP address, and none of it is public;
- your log also gets a short combat summary every few seconds (which weapon struck whom and what the mod did with each
  blow), so missed hits like the flail's can be tracked down. It stays in your log and is only sent as above.

With it off and your game crashed, the mod says so once in a notice and points you to the button. Nothing is sent.
`reports=off` turns all of it off.

## Update check

Each time the game starts, the mod makes one HTTPS request to `api.github.com` to read this repository's list of
releases, and tells you (in `HSMMod.log`, on the multiplayer page and once in the chat of your first fight) if a newer
release exists. The request carries only a `User-Agent: HSMMod/<version>` header, no IDs and no names, and nothing is
downloaded or installed. If you run a prerelease you are told about prereleases and full releases, otherwise only
about full releases.

The mod also reads HSMMod's global ban list from reports.dudiebug.net when the game starts. That request carries the
same `User-Agent` header and nothing else.

## Build from source (Linux, no MSVC)

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw/releases) (set `LLVM_MINGW` to its folder) and, for the
tests, a host `g++`/`clang++` with ASan/UBSan.

```bash
implementation/client/HSMMod/build.sh            # -> implementation/client/HSMMod/build/dwmapi.dll
implementation/shared/run_tests.sh               # game-independent logic under ASan/UBSan
implementation/shared/run_fuzz.sh 300000         # protocol decoder fuzzing
```

`implementation/client/HSMMod` is the DLL (engine hooks, gameplay, transport, UI);
`implementation/shared` is the game-independent, unit-tested logic it builds on.
See [implementation/client/HSMMod/README.md](implementation/client/HSMMod/README.md) for details.

## License

HSMMod is released under the [MIT License](LICENSE). Share builds and modified versions freely; keep the copyright and
license notice.

## Credits

### Contributors

- [Dudiebug](https://github.com/Dudiebug): author and maintainer.
- [CSLewin](https://github.com/CSLewin) (Craig Chouraki-Lewin): Steamworks 1.57 struct layouts, Steam networking and
  lobby fixes, and no combat outside the live match phase
  ([#1](https://github.com/Dudiebug/halfsword-multiplayer-mod/pull/1)).

### Third-party code

Parts of the sync design are ported from [Cyrex0/HalfSword-MP](https://github.com/Cyrex0/HalfSword-MP),
Copyright (c) 2026 Cyrex0 and the HalfSword-MP contributors, MIT. MinHook is vendored under its own license. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

Half Sword is a game by Half Sword Games. This is an unofficial fan mod, not affiliated with or endorsed by them.
