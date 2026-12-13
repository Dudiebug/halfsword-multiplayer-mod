#include "net/global_bans.h"
#include "net/http_client.h"
#include "gameplay/lobby.h"
#include "log.h"
#include "paths.h"
#include "session/hsm_global_bans.h"
#include <windows.h>
#include <atomic>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace hsm::bans {
namespace {
std::atomic<bool> g_started{false};
std::mutex g_mu;
std::shared_ptr<const std::vector<std::string>> g_list = std::make_shared<std::vector<std::string>>();   // under g_mu

constexpr size_t kMaxBody = kMaxServerBans * 70 + 64;   // 64 hex, quotes and a comma per entry

std::wstring CachePath() { return ModFilePath(L"HSMMod.globalbans"); }

void Set(std::vector<std::string> list) {
    auto p = std::make_shared<const std::vector<std::string>>(std::move(list));
    std::lock_guard<std::mutex> lock(g_mu);
    g_list = std::move(p);
}

void LoadCache() {
    std::string text;
    if (FILE* f = _wfopen(CachePath().c_str(), L"rb")) {
        text.resize(kMaxBody);
        text.resize(std::fread(text.data(), 1, text.size(), f));
        std::fclose(f);
    } else {
        return;
    }
    std::vector<std::string> list;
    if (!ParseBanList(text, list)) { HSM_LOG("bans: HSMMod.globalbans is not a ban list; ignored"); return; }
    HSM_LOG("bans: %zu on the cached server list", list.size());
    Set(std::move(list));
}

void SaveCache(const std::vector<std::string>& list) {
    const std::wstring path = CachePath(), tmp = path + L".tmp";
    const std::string text = SerializeBanList(list);
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) { HSM_LOG("bans: could not write HSMMod.globalbans"); return; }
    const bool ok = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    std::fclose(f);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) HSM_LOG("bans: could not write HSMMod.globalbans");
}

void Fetch(std::string reportUrl) {
    std::string rest = reportUrl.rfind("https://", 0) == 0 ? reportUrl.substr(8) : std::string();
    const size_t slash = rest.find('/');
    const std::string host = rest.substr(0, slash);
    std::string base = slash == std::string::npos ? "" : rest.substr(slash);
    while (!base.empty() && base.back() == '/') base.pop_back();
    bool ok = !host.empty();
    for (char ch : host + base)
        ok = ok && ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '-' || ch == '/' || ch == '_');
    if (!ok) { HSM_LOG("bans: no server list (report_url is not https://host)"); return; }
    net::HttpRequest req;
    req.host = net::Wide(host);
    req.path = net::Wide(base + "/v1/bans");
    req.headers = L"Accept: application/json";
    req.agent = L"HSMMod/" + net::Wide(game::kModVersion);
    req.maxBody = kMaxBody + 1;
    req.timeoutMs = 15000;
    const net::HttpResponse r = net::Http(req);
    if (r.fail != net::HttpResponse::Fail::None) { HSM_LOG("bans: server list not fetched (no answer from %s); using the cached one", host.c_str()); return; }
    if (r.status != 200) { HSM_LOG("bans: server list not fetched (%s answered %u); using the cached one", host.c_str(), r.status); return; }
    std::vector<std::string> list;
    if (r.body.size() > kMaxBody || !ParseBanList(r.body, list)) { HSM_LOG("bans: the server's answer is not a ban list; using the cached one"); return; }
    HSM_LOG("bans: %zu on the server list", list.size());
    SaveCache(list);
    Set(std::move(list));
}
}  // namespace

void Start(const std::string& reportUrl) {
    if (g_started.exchange(true)) return;
    LoadCache();
    std::thread(Fetch, reportUrl).detach();
}

bool Banned(uint64_t steamId) {
    if (!steamId) return false;
    if (GloballyBanned(steamId)) return true;
    std::shared_ptr<const std::vector<std::string>> list;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        list = g_list;
    }
    return GloballyBannedIn(steamId, *list);
}
}  // namespace hsm::bans
