// The Name tags row (public #4852): the rule (match/hsm_nametag.h), the config field and the lobby row.
#include "match/hsm_lobby_scene.h"
#include "match/hsm_nametag.h"
#include <cstdio>
#include <string>

using namespace hsm;

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)

static LobbyLocal Lobby(bool host = true) {
    LobbyLocal l;
    l.phase = LobbyPhase::InLobby; l.host = host;
    l.config = SelectFormat(l.config, Format::Duel);
    l.mapPick = "/Game/Maps/Arenas/Map_Arena_Pit.Map_Arena_Pit";
    LobbyPlayer me; me.name = "Me"; me.me = true; me.host = host;
    l.players.push_back(me);
    if (!host) { LobbyPlayer h; h.name = "Host"; h.host = true; l.players.push_back(h); }
    return l;
}
static bool Listed(const LobbyScene& s, LobbyRow id) { for (const SettingRow& r : s.settings) if (r.id == id) return true; return false; }
static SettingRow Row(const LobbyScene& s, LobbyRow id) { for (const SettingRow& r : s.settings) if (r.id == id) return r; CHECK(false); return SettingRow{}; }

int main() {
    // The rule: the row On hides nothing; Off hides every tag but a teammate's in a team format.
    CHECK(!NameTagRuleHides(false, Format::Duel, kNoTeam, kNoTeam));
    CHECK(!NameTagRuleHides(false, Format::TeamDuel, 0, 1));
    CHECK(NameTagRuleHides(true, Format::Duel, kNoTeam, kNoTeam));
    CHECK(NameTagRuleHides(true, Format::TeamDuel, 0, 1));         // the other team
    CHECK(!NameTagRuleHides(true, Format::TeamDuel, 1, 1));        // a teammate
    CHECK(NameTagRuleHides(true, Format::TeamDuel, kNoTeam, kNoTeam));
    CHECK(NameTagRuleHides(true, Format::Duel, 0, 0));             // no teams in a duel, whatever the ids say

    // The config field and the row.
    CHECK(!MatchConfig{}.nameTagsOff);
    {
        MatchConfig c;
        c = StepSetting(c, LobbyRow::NameTags, 1);
        CHECK(c.nameTagsOff);
        c = StepSetting(c, LobbyRow::NameTags, -1);
        CHECK(!c.nameTagsOff);
        c = StepSetting(c, LobbyRow::NameTags, -1);
        CHECK(c.nameTagsOff);
        CHECK(Sanitize(c).nameTagsOff);
    }
    CHECK(SectionOf(LobbyRow::NameTags) == LobbySection::World);
    CHECK(size_t(LobbyRow::Props) + 1 == size_t(LobbyRow::NameTags) && size_t(LobbyRow::NameTags) < size_t(LobbyRow::Sync));
    CHECK(lobby_detail::RowKindOf(LobbyRow::NameTags) == RowKind::Toggle);
    {
        LobbyLocal l = Lobby();
        const LobbyScene s = BuildLobbyScene(l);
        CHECK(Listed(s, LobbyRow::NameTags) && Row(s, LobbyRow::NameTags).label == "Name tags" && Row(s, LobbyRow::NameTags).value == "On");
        CHECK(Row(s, LobbyRow::NameTags).enabled && Row(s, LobbyRow::NameTags).hint.empty());
        l.config.nameTagsOff = true;
        const LobbyScene o = BuildLobbyScene(l);
        CHECK(Row(o, LobbyRow::NameTags).value == "Off" && !Row(o, LobbyRow::NameTags).hint.empty());
    }
    {   // a client sees the host's choice but cannot change it
        LobbyLocal l = Lobby(false);
        l.config.nameTagsOff = true;
        const LobbyScene s = BuildLobbyScene(l);
        CHECK(Listed(s, LobbyRow::NameTags) && Row(s, LobbyRow::NameTags).value == "Off" && !Row(s, LobbyRow::NameTags).enabled);
    }
    {   // Progression keeps its own rows
        LobbyLocal l = Lobby();
        l.progression = true;
        CHECK(!Listed(BuildLobbyScene(l), LobbyRow::NameTags));
    }

    if (g_fail) { std::printf("%d failure(s)\n", g_fail); return 1; }
    std::printf("hsm_name_tags: ok\n");
    return 0;
}
