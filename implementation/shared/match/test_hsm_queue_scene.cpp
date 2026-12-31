// Tournament and Pit Bridge Duels on screen (Pit bridge duels have no lobby card since 0.9.0; a lobby of an older host can still run
// them): the mode cards, availability, the rows and their keys, the maps, the HUD line under
// the strip, the pill, the bench panel and the scoreboard (eliminated players dimmed).
#include "match/hsm_hud_scene.h"
#include "match/hsm_lobby_scene.h"
#include <cstdio>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;
using V = std::vector<uint8_t>;

static LobbyPlayer Player(const char* name, bool host, bool me) { LobbyPlayer p; p.name = name; p.host = host; p.me = me; return p; }
static LobbyLocal InLobby(Format f, int players = 4) {
    LobbyLocal l;
    l.phase = LobbyPhase::InLobby; l.host = true; l.version = "0.2.0"; l.myName = "Ann";
    l.config.format = f; l.config.scoreLimit = DefaultScoreLimit(f);
    l.players = {Player("Ann", true, true)};
    for (int i = 1; i < players; ++i) l.players.push_back(Player("P", false, false));
    return l;
}
static std::vector<LobbyRow> Ids(const LobbyScene& s) { std::vector<LobbyRow> v; for (const SettingRow& r : s.settings) v.push_back(r.id); return v; }
static const SettingRow* RowOf(const LobbyScene& s, LobbyRow id) { for (const SettingRow& r : s.settings) if (r.id == id) return &r; return nullptr; }

static void TestCards() {
    LobbyScene s = BuildLobbyScene(InLobby(Format::Tournament));
    CHECK(s.modes.size() == kModeCardCount);
    const ModeCard* t = nullptr;
    int pitCards = 0;
    for (const ModeCard& m : s.modes) { if (m.format == Format::Tournament && !m.brawl) t = &m; if (m.format == Format::PitBridgeDuel) ++pitCards; }
    CHECK(t && pitCards == 0);                                                  // the Pit bridge card is gone
    CHECK(t->name == "TOURNAMENT" && t->selected && t->enabled && t->group == ModeGroup::Versus && !t->description.empty());
    CHECK(std::string(FormatBlurb(Format::Tournament)) != FormatBlurb(Format::FreeForAll) && std::string(FormatBlurb(Format::PitBridgeDuel)) == FormatBlurb(Format::FreeForAll));   // an older host's Pit reads as Carnage
    // the card sits in the versus part, before the co-op ones
    size_t at = 0, bots = 0;
    for (size_t i = 0; i < kModeOrderCount; ++i) { if (kModeOrder[i].format == Format::Tournament) at = i; if (kModeOrder[i].format == Format::PlayersVsBots) bots = i; }
    CHECK(at > 0 && at < bots && ModeGroupAt(at) == ModeGroup::Versus);
    { bool in = false, pit = false; for (const ModeSlot& k : kModeOrder) { in = in || k.format == Format::Tournament; pit = pit || k.format == Format::PitBridgeDuel; } CHECK(in && !pit); }
    CHECK(FormatName(Format::Tournament) == "Tournament" && FormatName(Format::PitBridgeDuel) == "Pit bridge duels");
    CHECK(ModeName(Format::Tournament, Gear::Own) == "Tournament" && ModeName(uint8_t(Format::PitBridgeDuel), 0) == "Pit bridge duels");
}

static void TestAvailability() {
    CHECK(!ModeAvailable(Format::Tournament, 2).ok && std::string(ModeAvailable(Format::Tournament, 2).hint) == "Needs 3 or more players");
    CHECK(ModeAvailable(Format::Tournament, 3).ok && ModeAvailable(Format::Tournament, 8).ok);
    CHECK(ModeAvailable(Format::PitBridgeDuel, 1).ok && ModeAvailable(Format::PitBridgeDuel, 2).ok && ModeAvailable(Format::PitBridgeDuel, 8).ok);   // no card to grey out
    LobbyScene two = BuildLobbyScene(InLobby(Format::Tournament, 2));
    for (const ModeCard& m : two.modes) if (m.format == Format::Tournament && !m.brawl) CHECK(!m.enabled && std::string(m.hint) == "Needs 3 or more players");
    CHECK(!two.start && two.waiting == "Needs 3 or more players.");
    LobbyScene pit2 = BuildLobbyScene(InLobby(Format::PitBridgeDuel, 2));
    CHECK(pit2.start);
    LobbyScene pit1 = BuildLobbyScene(InLobby(Format::PitBridgeDuel, 1));
    CHECK(pit1.start && pit1.modes.size() == kModeCardCount);              // an older host's Pit config still builds a page
}

static void TestRows() {
    using R = LobbyRow;
    const LobbyScene t = BuildLobbyScene(InLobby(Format::Tournament));
    // no limit (one round a fight) and no time limit (a bracket has no clock); the rest as every round format
    CHECK((Ids(t) == std::vector<LobbyRow>{R::Players, R::WinBy, R::Respawn, R::Damage, R::BoneFragility, R::DeadWeight, R::WeaponWeight, R::VanillaGrabbing, R::Bite, R::Gear, R::Bodies, R::Crossbows,
                                          R::Strip, R::TimeOfDay, R::Props, R::NameTags, R::Sync}));
    CHECK(RowOf(t, R::Limit) == nullptr);
    bool oneRound = false;
    for (const ModeCard& m : t.modes) if (m.format == Format::Tournament) oneRound = m.description == "A one-on-one bracket.";
    CHECK(oneRound);
    const LobbyScene p = BuildLobbyScene(InLobby(Format::PitBridgeDuel));
    CHECK((Ids(p) == std::vector<LobbyRow>{R::Players, R::Limit, R::Time, R::WinBy, R::Respawn, R::Damage, R::BoneFragility, R::DeadWeight, R::WeaponWeight, R::VanillaGrabbing, R::Bite, R::Gear, R::Bodies, R::Crossbows,
                                          R::Strip, R::TimeOfDay, R::Props, R::NameTags, R::Sync}));
    const SettingRow* win = RowOf(p, R::Limit);
    CHECK(win && win->label == "Score limit" && win->value == "5 rounds");                            // no wins unit of its own any more
    // random gear adds the Weapons row, as everywhere
    LobbyLocal g = InLobby(Format::Tournament); g.config.gear = Gear::RandomTier;
    CHECK(RowOf(BuildLobbyScene(g), R::Weapons) != nullptr);
    // the steppers: a Tournament limit only steps to 1 (one round a fight); an older host's Pit steps like the other round formats
    MatchConfig c; c.format = Format::Tournament; c.scoreLimit = 2;
    c = StepSetting(c, R::Limit, 1); CHECK(c.scoreLimit == 1 && LimitToKey(c.format, c.scoreLimit) == 1);
    c = StepSetting(c, R::Limit, -1); CHECK(c.scoreLimit == 1);
    CHECK(LimitToKey(Format::Tournament, 2) == 3 && LimitFromKey(Format::Tournament, 3) == 2);   // an old lobby key still reads
    MatchConfig w; w.format = Format::PitBridgeDuel; w.scoreLimit = 5;
    w = StepSetting(w, R::Limit, 1); CHECK(w.scoreLimit == 7);
    w = StepSetting(w, R::Limit, 1); CHECK(w.scoreLimit == 10);
    w = StepSetting(w, R::Limit, -1); CHECK(w.scoreLimit == 7);
    // picking a card starts at its own default
    MatchConfig d; d.format = Format::FreeForAll; d.scoreLimit = 20;
    CHECK(SelectMode(d, Format::Tournament, false).scoreLimit == 1 && SelectMode(d, Format::PitBridgeDuel, false).scoreLimit == 5);
}

static void TestMaps() {
    const MapInfo* pit = FindMap(kPitMapPath);
    CHECK(pit != nullptr && MapAllowsFormat(*pit, Format::PitBridgeDuel) && MapAllowsFormat(*pit, Format::Tournament));
    for (const MapInfo& m : kMaps) {
        CHECK(MapAllowsFormat(m, Format::PitBridgeDuel) == (&m == pit));
        CHECK(MapAllowsFormat(m, Format::Tournament) == m.arena);
    }
    CHECK(EffectiveMap(Format::PitBridgeDuel, "/Game/Maps/Arenas/Map_Arena_Alley") == size_t(pit - kMaps));   // any other pick falls to the Pit
    CHECK(EffectiveMap(Format::PitBridgeDuel, "") == size_t(pit - kMaps));
    LobbyScene s = BuildLobbyScene(InLobby(Format::PitBridgeDuel));
    int allowed = 0;
    for (const MapCard& m : s.maps) { if (kMaps[m.index].crypts) { CHECK(m.allowed); continue; }   // the Crypts map is picked from any mode (it enters Crypts mode)
        allowed += m.allowed ? 1 : 0; CHECK(m.allowed == (m.name == "Pit")); if (!m.allowed) CHECK(m.reason == "Not for this mode"); }
    CHECK(allowed == 1);
    LobbyLocal mod = InLobby(Format::Tournament);                          // a modded map is not an arena of the stock bracket either way
    LobbyModMap mm; mm.path = "/Game/Mods/X"; mm.display = "X"; mod.modMaps = {mm};
    for (const MapCard& m : BuildLobbyScene(mod).maps) if (m.modded) CHECK(m.allowed);   // custom maps are every format's (Zombies and Blossfechten aside)
    LobbyLocal zombies = InLobby(Format::Zombies);
    zombies.modMaps = {mm};
    const LobbyScene z = BuildLobbyScene(zombies);
    bool foundCustom = false, foundStock = false;
    for (const MapCard& m : z.maps) {
        if (!m.modded) { if (m.allowed && !kMaps[m.index].crypts) foundStock = true; continue; }
        foundCustom = true;
        CHECK(m.path == mm.path && !m.allowed && !m.enabled && !m.selected && m.reason == "Zombies needs a stock map");
    }
    CHECK(foundCustom && foundStock);
    LobbyScene t = BuildLobbyScene(InLobby(Format::Tournament));
    for (const MapCard& m : t.maps) if (!m.allowed) CHECK(m.reason == "Tournament needs an arena");
    CHECK(BrowserModes().size() == 21 && BrowserModes()[17] == "Crypt Royale" && BrowserModes()[18] == "Grave Robbers" && BrowserModes()[10] == "Tournament" && BrowserModes()[11] == "Blossfechten" && BrowserModes()[12] == "Chaos" && BrowserModes()[13] == "One crossbow" && BrowserModes()[14] == "Roulette" && BrowserModes()[15] == "Hide and seek" && BrowserModes()[16] == "Brawl");
    LobbyFound tf; tf.mode = "Tournament"; tf.players = 4; tf.maxPlayers = 8;
    LobbyFound pf; pf.mode = "Pit bridge duels"; pf.players = 4; pf.maxPlayers = 8;           // an older host: read as Carnage, no stop of its own
    CHECK(ModeMatches(tf, BrowserModes()[10]) && !ModeMatches(tf, BrowserModes()[1]) && ModeMatches(pf, BrowserModes()[1]) && BrowserModeShown(pf) == "Carnage");
    for (const std::string& n : BrowserModes()) CHECK(n != "Pit bridge duels");
}

// ---------------------------------------------------------------- the HUD

static MatchInfo Tourney(int players, int playedGames, uint8_t me = 1) {
    MatchInfo m;
    m.format = uint8_t(Format::Tournament); m.scoreLimit = 2; m.phase = uint8_t(MatchPhase::Live); m.round = 1; m.respawnDelayS = 5;
    Bracket b;
    V p; for (int i = 1; i <= players; ++i) p.push_back(uint8_t(i));
    b.Start(p, 4);
    Bracket::Game g;
    for (int i = 0; i < playedGames && b.Current(g); ++i) b.Report(g.a);
    m.queueOrder = b.seeds(); m.bracketWinners = b.GameWinners();
    const char* names[] = {"", "Ann", "Bo", "Cy", "Di", "Ed", "Flo", "Gus", "Hal"};
    for (int i = 1; i <= players; ++i) m.fighters.push_back({uint8_t(i), kNoTeam, 0, 0, names[i], 10, true});
    (void)me;
    return m;
}

static void TestBracketLine() {
    MatchInfo m = Tourney(8, 0);
    Bracket b; b.Restore(m.queueOrder, m.bracketWinners);
    Bracket::Game g, next;
    CHECK(b.Current(g) && b.NextGame(next));
    const char* names[] = {"", "Ann", "Bo", "Cy", "Di", "Ed", "Flo", "Gus", "Hal"};
    std::string want = std::string("Quarter-final 1/4: ") + names[g.a] + " vs " + names[g.b] + " - first to 2   Next: " + names[next.a] + " vs " + names[next.b];
    CHECK(QueueLine(m) == want);
    m.fightWinsA = 1;
    CHECK(QueueLine(m).find(" - first to 2 (1-0)   Next: ") != std::string::npos);
    CHECK(QueueStage(m) == "Quarter-final 1/4");
    // #1429: a place of the next game whose player left reads "open place"
    MatchInfo o = m;
    std::erase_if(o.fighters, [&](const FighterEntry& f) { return f.entity == next.b; });
    CHECK(QueueLine(o).find(std::string("Next: ") + names[next.a] + " vs open place") != std::string::npos);
    CHECK(PlaceName(o, next.a) == names[next.a] && PlaceName(o, next.b) == "open place" && PlaceName(m, next.b) == names[next.b]);
    // later: the final alone has no number and no next
    MatchInfo f = Tourney(4, 2);
    CHECK(QueueStage(f) == "Final" && QueueFinal(f));
    CHECK(QueueLine(f).rfind("Final: ", 0) == 0 && QueueLine(f).find("Next:") == std::string::npos);
    // a decided bracket says nothing; so does a match not running
    MatchInfo d = Tourney(2, 1);
    CHECK(QueueLine(d).empty() && QueueStage(d).empty() && !QueueFinal(d));
    MatchInfo idle = Tourney(4, 0); idle.phase = uint8_t(MatchPhase::Idle);
    CHECK(QueueLine(idle).empty());
    idle.phase = uint8_t(MatchPhase::Results);
    CHECK(QueueLine(idle).empty());
    // no bracket on the wire yet
    MatchInfo none = Tourney(4, 0); none.queueOrder.clear(); none.bracketWinners.clear();
    CHECK(QueueLine(none).empty());
}

static void TestPitLine() {
    MatchInfo m;
    m.format = uint8_t(Format::PitBridgeDuel); m.scoreLimit = 5; m.phase = uint8_t(MatchPhase::Live); m.round = 4;
    m.queueOrder = {2, 1, 3, 4}; m.streak = 3;
    m.fighters = {{1, kNoTeam, 0, 0, "Ann"}, {2, kNoTeam, 0, 0, "Bo"}, {3, kNoTeam, 0, 0, "Cy"}, {4, kNoTeam, 0, 0, "Di"}};
    CHECK(QueueLine(m) == "Bo: 3 in a row   Bo vs Ann   Up next: Cy");
    CHECK(QueueStage(m) == "Fight 4");
    m.streak = 0;
    CHECK(QueueLine(m) == "Bo vs Ann   Up next: Cy");
    m.queueOrder = {2, 1};
    CHECK(QueueLine(m) == "Bo vs Ann");
    m.queueOrder = {2};
    CHECK(QueueLine(m).empty());
}

static void TestRoles() {
    MatchInfo m = Tourney(4, 0);
    uint8_t a, b;
    CHECK(QueuePair(m, a, b) && a != b);
    int fighting = 0, waiting = 0, out = 0;
    for (uint8_t e = 1; e <= 4; ++e) {
        const QueueRole r = RoleInQueue(m, e);
        fighting += r == QueueRole::Fighting; waiting += r == QueueRole::Waiting; out += r == QueueRole::Out;
        CHECK((r == QueueRole::Fighting) == (e == a || e == b));
    }
    CHECK(fighting == 2 && waiting == 2 && out == 0);
    CHECK(RoleInQueue(m, 9) == QueueRole::Out);                          // a late joiner: not in this bracket
    MatchInfo after = Tourney(4, 1);                                     // one game played: its loser is out
    Bracket br; br.Restore(after.queueOrder, after.bracketWinners);
    int outs = 0;
    for (uint8_t e = 1; e <= 4; ++e) outs += RoleInQueue(after, e) == QueueRole::Out ? 1 : 0;
    CHECK(outs == 1);
    MatchInfo duel; duel.format = uint8_t(Format::Duel);
    CHECK(RoleInQueue(duel, 1) == QueueRole::None);
    MatchInfo pit; pit.format = uint8_t(Format::PitBridgeDuel); pit.queueOrder = {5, 6, 7};
    CHECK(RoleInQueue(pit, 5) == QueueRole::Fighting && RoleInQueue(pit, 6) == QueueRole::Fighting && RoleInQueue(pit, 7) == QueueRole::Waiting);
    CHECK(RoleInQueue(pit, 1) == QueueRole::Waiting);                    // a joiner the queue has not listed yet waits too
}

static LocalHud Me(uint8_t e) { LocalHud l; l.me = e; l.infoAtMs = 1000; return l; }

static void TestScene() {
    MatchInfo m = Tourney(4, 0);
    HudScene s = BuildHudScene(m, Me(1), 1000);
    CHECK(s.info.visible && s.info.text == QueueLine(m));
    CHECK(s.pill.text.rfind("SEMI-FINAL ", 0) == 0);
    // the final lights the pill
    HudScene fin = BuildHudScene(Tourney(4, 2), Me(1), 1000);
    CHECK(fin.pill.text == "FINAL" && fin.pill.color.r == style::kWarn.r && fin.pill.color.g == style::kWarn.g);
    // every other format has no line
    MatchInfo duel; duel.format = uint8_t(Format::Duel); duel.phase = uint8_t(MatchPhase::Live); duel.scoreLimit = 3; duel.round = 2;
    duel.fighters = {{1, kNoTeam, 0, 0, "a", 0, true}, {2, kNoTeam, 0, 0, "b", 0, true}};
    CHECK(!BuildHudScene(duel, Me(1), 1000).info.visible);
    // the pit
    MatchInfo pit;
    pit.format = uint8_t(Format::PitBridgeDuel); pit.scoreLimit = 5; pit.phase = uint8_t(MatchPhase::Live); pit.round = 4; pit.queueOrder = {2, 1, 3}; pit.streak = 2;
    pit.fighters = {{1, kNoTeam, 0, 0, "Ann", 0, true}, {2, kNoTeam, 0, 0, "Bo", 0, true}, {3, kNoTeam, 0, 0, "Cy", 0, false}};
    HudScene ps = BuildHudScene(pit, Me(1), 1000);
    CHECK(ps.info.visible && ps.info.text == "Bo: 2 in a row   Bo vs Ann   Up next: Cy" && ps.pill.text == "FIGHT 4");
    // results show no line
    pit.phase = uint8_t(MatchPhase::Results); pit.winner = 2; pit.timeLeftMs = 5000;
    CHECK(!BuildHudScene(pit, Me(1), 1000).info.visible);
}

static void TestBenchPanel() {
    // on the bench in the Pit: no body, so no "dead" flag needed
    MatchInfo pit;
    pit.format = uint8_t(Format::PitBridgeDuel); pit.scoreLimit = 5; pit.phase = uint8_t(MatchPhase::Live); pit.round = 2; pit.queueOrder = {2, 1, 3, 4, 5};
    pit.fighters = {{1, kNoTeam, 0, 0, "A", 0, true}, {2, kNoTeam, 0, 0, "B", 0, true}, {3, kNoTeam, 0, 0, "C", 0, false}, {4, kNoTeam, 0, 0, "D", 0, false}, {5, kNoTeam, 0, 0, "E", 0, false}};
    HudScene next = BuildHudScene(pit, Me(3), 1000);
    CHECK(next.dead.visible && next.dead.title == "ON THE BENCH" && next.dead.detail == "you fight next");
    HudScene later = BuildHudScene(pit, Me(4), 1000);
    CHECK(later.dead.visible && later.dead.detail == "#2 in line");
    CHECK(!BuildHudScene(pit, Me(1), 1000).dead.visible);                // fighting and alive: no panel
    // the bracket: knocked out
    MatchInfo t = Tourney(4, 1);
    uint8_t loser = 0;
    for (uint8_t e = 1; e <= 4; ++e) if (RoleInQueue(t, e) == QueueRole::Out) loser = e;
    CHECK(loser != 0);
    HudScene out = BuildHudScene(t, Me(loser), 1000);
    CHECK(out.dead.visible && out.dead.title == "OUT OF THE BRACKET");
    uint8_t waiting = 0;
    for (uint8_t e = 1; e <= 4; ++e) if (RoleInQueue(t, e) == QueueRole::Waiting) waiting = e;
    if (waiting) CHECK(BuildHudScene(t, Me(waiting), 1000).dead.title == "ON THE BENCH");
    // a countdown or results show no panel
    t.phase = uint8_t(MatchPhase::Countdown);
    CHECK(!BuildHudScene(t, Me(loser), 1000).dead.visible);
}

static void TestBoard() {
    MatchInfo t = Tourney(4, 1);
    t.scoreLimit = 2;
    for (FighterEntry& f : t.fighters) f.alive = false;                    // benched fighters are not "alive" in the match
    LocalHud l = Me(1); l.tab = true;
    HudScene s = BuildHudScene(t, l, 1000);
    CHECK(s.board.visible && s.board.title.find("TOURNAMENT") != std::string::npos && s.board.title.find("ONE ROUND A FIGHT") != std::string::npos && s.board.title.find("BEST OF") == std::string::npos);
    int out = 0, waiting = 0, plain = 0;
    for (const BoardRow& r : s.board.rows) {
        if (r.tag == "OUT") { ++out; CHECK(r.dead && r.ink.r == style::kIron.r); }
        else if (r.tag == "WAIT") { ++waiting; CHECK(!r.dead && r.ink.r == style::kBone.r); }
        else ++plain;
    }
    CHECK(out == 1 && out + waiting + plain == 4);                         // one beaten, never the waiting winners dimmed
    CHECK(waiting >= 1);
    // the Pit: waiting is not dead
    MatchInfo pit;
    pit.format = uint8_t(Format::PitBridgeDuel); pit.scoreLimit = 5; pit.phase = uint8_t(MatchPhase::Live); pit.queueOrder = {1, 2, 3};
    pit.fighters = {{1, kNoTeam, 0, 0, "A", 0, true}, {2, kNoTeam, 0, 0, "B", 0, true}, {3, kNoTeam, 0, 0, "C", 0, false}};
    HudScene ps = BuildHudScene(pit, l, 1000);
    CHECK(ps.board.visible && ps.board.title.find("FIRST TO 5") != std::string::npos);
    for (const BoardRow& r : ps.board.rows) CHECK(!r.dead);
}

int main() {
    TestCards();
    TestAvailability();
    TestRows();
    TestMaps();
    TestBracketLine();
    TestPitLine();
    TestRoles();
    TestScene();
    TestBenchPanel();
    TestBoard();
    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::puts("ok");
    return 0;
}
