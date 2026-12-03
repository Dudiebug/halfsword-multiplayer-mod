#include "net/discord_presence.h"
#include "log.h"
#include <windows.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace hsm::discord {
namespace {

std::mutex g_mu;
std::condition_variable g_cv;
DiscordActivity g_want;          // under g_mu: the newest activity from the game thread
bool g_dirty = false;            // under g_mu: g_want changed since the worker last took it
std::atomic<bool> g_started{false};

constexpr uint32_t kRetryMs = 15000;   // Discord not running: look again this often
constexpr uint32_t kPollMs = 500;      // connected: read Discord's frames this often

HANDLE OpenPipe() {
    for (int n = 0; n < 10; ++n) {
        wchar_t name[40];
        swprintf(name, 40, L"\\\\.\\pipe\\discord-ipc-%d", n);
        HANDLE h = CreateFileW(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE) return h;
    }
    return INVALID_HANDLE_VALUE;
}

bool WriteAll(HANDLE h, const std::string& bytes) {
    size_t done = 0;
    while (done < bytes.size()) {
        DWORD wrote = 0;
        if (!WriteFile(h, bytes.data() + done, DWORD(bytes.size() - done), &wrote, nullptr) || wrote == 0) return false;
        done += wrote;
    }
    return true;
}

// Reads only what is already there (PeekNamedPipe first), so the worker never blocks on a quiet Discord.
bool Drain(HANDLE h, std::string& buf) {
    for (;;) {
        DWORD avail = 0;
        if (!PeekNamedPipe(h, nullptr, 0, nullptr, &avail, nullptr)) return false;
        if (avail == 0) return true;
        char chunk[4096];
        DWORD got = 0;
        if (!ReadFile(h, chunk, avail < sizeof chunk ? avail : DWORD(sizeof chunk), &got, nullptr) || got == 0) return false;
        buf.append(chunk, got);
        if (buf.size() > 2 * kDiscordMaxFrame) return false;
    }
}

// Handles the whole frames in `buf`. False drops the connection (Discord closed it, or it sent something that is not Discord).
bool Handle(HANDLE h, std::string& buf, bool& ready) {
    for (;;) {
        DiscordOp op{}; std::string json; size_t used = 0; bool bad = false;
        if (!DiscordParseFrame(buf, op, json, used, bad)) return !bad;
        buf.erase(0, used);
        if (op == DiscordOp::Ping) { if (!WriteAll(h, DiscordFrame(DiscordOp::Pong, json))) return false; continue; }
        if (op == DiscordOp::Close) { HSM_LOG("discord: Discord closed the presence pipe: %.200s", json.c_str()); return false; }
        if (op != DiscordOp::Frame) continue;
        if (!ready && json.find("\"READY\"") != std::string::npos) { ready = true; HSM_LOG("discord: connected to Discord"); continue; }
        if (json.find("\"ERROR\"") != std::string::npos) HSM_LOG("discord: Discord refused the presence: %.200s", json.c_str());
    }
}

void Worker(std::string appId) {
    const uint32_t pid = GetCurrentProcessId();
    uint32_t nonce = 0;
    bool loggedMissing = false;
    for (;;) {
        HANDLE h = OpenPipe();
        if (h == INVALID_HANDLE_VALUE) {
            if (!loggedMissing) { loggedMissing = true; HSM_LOG("discord: Discord is not running; presence waits for it"); }
            std::unique_lock<std::mutex> lk(g_mu);
            g_cv.wait_for(lk, std::chrono::milliseconds(kRetryMs));
            continue;
        }
        loggedMissing = false;
        std::string buf;
        bool ready = false, ok = WriteAll(h, DiscordFrame(DiscordOp::Handshake, DiscordHandshake(appId)));
        DiscordActivity sent;
        bool sentAny = false;
        while (ok) {
            ok = Drain(h, buf) && Handle(h, buf, ready);
            if (!ok) break;
            DiscordActivity want;
            {
                std::unique_lock<std::mutex> lk(g_mu);
                if (!g_dirty) g_cv.wait_for(lk, std::chrono::milliseconds(kPollMs));
                want = g_want; g_dirty = false;
            }
            if (!ready || (sentAny && want == sent)) continue;
            if (!sentAny && want.details.empty()) { sent = want; sentAny = true; continue; }   // nothing shown yet, nothing to clear
            ok = WriteAll(h, DiscordFrame(DiscordOp::Frame, DiscordSetActivity(pid, ++nonce, want)));
            if (ok) {
                HSM_LOG("discord: presence \"%s\" / \"%s\"", want.details.c_str(), want.state.c_str());
                sent = want; sentAny = true;
            }
        }
        CloseHandle(h);
        HSM_LOG("discord: presence pipe closed; looking for Discord again in %u s", kRetryMs / 1000);
        {   // Discord shows nothing for a closed pipe: send the newest activity again once reconnected.
            std::lock_guard<std::mutex> lk(g_mu);
            g_dirty = true;
        }
        std::unique_lock<std::mutex> lk(g_mu);
        g_cv.wait_for(lk, std::chrono::milliseconds(kRetryMs));
    }
}

}  // namespace

void Start(bool enabled, const std::string& appId) {
    if (!enabled) { HSM_LOG("discord: presence off (discord_presence=0)"); return; }
    if (!DiscordAppIdValid(appId)) { HSM_LOG("discord: presence off (no Discord application id in discord_app_id)"); return; }
    if (g_started.exchange(true)) return;
    std::thread(Worker, appId).detach();
}

void Set(const DiscordActivity& a) {
    if (!g_started.load()) return;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (a == g_want) return;
        g_want = a; g_dirty = true;
    }
    g_cv.notify_one();
}

}  // namespace hsm::discord
