// Unit tests for hsm_global_bans.h. Run via implementation/shared/run_tests.sh test_hsm_global_bans.
#include "session/hsm_global_bans.h"
#include <cstdio>
#include <string>
#include <vector>

static int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
using namespace hsm;

int main() {
    // The hash, as Python's hashlib gives it for b"hsm-ban:76561198012345678".
    CHECK(GlobalBanHash(76561198012345678ull) == "bd47c022cd376e586bc9a3f5e7890ef07eaa97d29f95f562b04a8d71b37f96d2");
    static constexpr std::string_view list[] = {"bd47c022cd376e586bc9a3f5e7890ef07eaa97d29f95f562b04a8d71b37f96d2"};
    CHECK(GloballyBannedIn(76561198012345678ull, list));
    CHECK(!GloballyBannedIn(76561198012345677ull, list) && !GloballyBannedIn(76561198012345679ull, list) && !GloballyBannedIn(0, list));
    // The real list: well-formed entries, and nobody it doesn't name.
    for (std::string_view b : kGlobalBans) {
        CHECK(b.size() == 64);
        for (char c : b) CHECK((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
    CHECK(!GloballyBanned(76561198012345678ull) && !GloballyBanned(0));

    // The server list (GET /v1/bans) and its cache file.
    const std::string h1 = GlobalBanHash(76561198012345678ull), h2 = GlobalBanHash(76561198012345679ull);
    std::vector<std::string> got;
    CHECK(ParseBanList("{\"v\":1,\"bans\":[\"" + h1 + "\", \"" + h2 + "\"]}", got) && got.size() == 2 && got[0] == h1 && got[1] == h2);
    CHECK(GloballyBannedIn(76561198012345679ull, got) && !GloballyBannedIn(76561198012345677ull, got));
    CHECK(ParseBanList(" {\n \"v\": 1,\n \"bans\": [ ]\n}", got) && got.empty());   // an empty list is a list
    CHECK(ParseBanList(SerializeBanList({h1, h2}), got) && got.size() == 2 && got[1] == h2);   // the cache round-trips
    CHECK(ParseBanList(SerializeBanList({}), got) && got.empty());
    // Refused whole, leaving nothing: a raw Steam ID, upper-case or short hex, a cut-off answer, not JSON, no "bans".
    CHECK(!ParseBanList("{\"bans\":[\"" + h1 + "\",\"76561198012345678\"]}", got) && got.empty());
    std::string upper = h1; upper[0] = 'B';
    CHECK(!ParseBanList("{\"bans\":[\"" + upper + "\"]}", got) && got.empty());
    CHECK(!ParseBanList("{\"bans\":[\"" + h1.substr(0, 63) + "\"]}", got));
    CHECK(!ParseBanList("{\"bans\":[\"" + h1 + "\",\"" + h2.substr(0, 10), got) && got.empty());
    CHECK(!ParseBanList("{\"bans\":[\"" + h1 + "\"", got) && got.empty());
    CHECK(!ParseBanList("<html>502 Bad Gateway</html>", got) && !ParseBanList("", got) && !ParseBanList("{\"v\":1}", got));
    CHECK(!ParseBanList("{\"bans\":[" + std::string(1, '"') + h1 + "\" \"" + h2 + "\"]}", got));   // missing comma
    {   // more than kMaxServerBans entries is refused
        std::string big = "{\"bans\":[";
        for (size_t i = 0; i <= kMaxServerBans; ++i) big += (i ? ",\"" : "\"") + h1 + "\"";
        CHECK(!ParseBanList(big + "]}", got) && got.empty());
    }
    CHECK(IsBanHash(h1) && !IsBanHash("") && !IsBanHash(upper));
    if (g_fail) { std::printf("test_hsm_global_bans: %d failure(s)\n", g_fail); return 1; }
    std::printf("PASS test_hsm_global_bans\n");
    return 0;
}
