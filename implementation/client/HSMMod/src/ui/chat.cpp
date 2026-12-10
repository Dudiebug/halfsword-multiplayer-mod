#include "ui/chat.h"
#include "ui/hud_host.h"
#include "ui/notices.h"
#include "ui/umg.h"
#include "match/hsm_hud_style.h"
#include "hsm_chat.h"
#include "gameplay/fetch_link.h"
#include "log.h"
#include <windows.h>
#include <array>
#include <deque>
#include <utility>

namespace hsm::ui {
using namespace hsm::ue;
namespace {

constexpr uint32_t kRepeatDelayMs = 400, kRepeatEveryMs = 60;
constexpr uint32_t kPendingMs = 5000;                          // how long ChatOpenWith waits for the chat to be openable
constexpr int kZOrder = 60;
constexpr float kWidth = 620;                                  // the panel's width: longer lines wrap
constexpr Rgba kInputBack = style::kSmokeDense;

struct LogRow { Box row; Text name, text; };

hsm::ui::HudHost host{"chat"};   // the UI_HUD the overlay sits on

// Widget state. Rebuilt when the UI_HUD instance goes away; chat data below survives that.
struct Widgets {
    bool built = false;
    Kit kit;
    Box column;
    Fixed logBox; Panel logPanel; std::array<LogRow, kChatLogLines> rows;
    Fixed inputBox; Text prompt, draft, counter, hint;
    Text idle;
} w;

struct Key { bool down = false; uint32_t heldSince = 0, lastRepeat = 0; };

struct Data {
    std::deque<ChatEntry> lines;
    std::deque<std::string> outgoing;
    hsm::ChatSession session;
    hsm::ChatMenuNote menuNote;             // "Close the menu to chat." once per opening of a menu
    std::function<void(bool)> capture;
    std::function<bool()> paused;
    int openVk = VK_RETURN;
    int swallowVk = 0;                      // the letter key that opened the chat, not typed until it is let go of
    bool stale = true;                      // keys were not read (another window in front, no HUD): Drain before Poll
    Key keys[256];
    bool hudShown = false; uint32_t hudAt = 0;   // the match HUD's last state, and when it came up (the idle hint)
    uint32_t typingAt = 0;                  // the caret's phase: when the line opened or was last typed into
    bool refused = false; uint32_t refusedAt = 0;   // the last Enter was refused by the rate limiter ("slow down")
    bool tavern = false;                    // the Progression Tavern: no UI_HUD, the Tavern's screen is the host
    uint32_t tavernWarnAt = 0;              // when the "nothing to sit on" line was last logged
    bool lobbyTyping = false;               // the multiplayer page's chat box has the keyboard
    uint32_t added = 0;                     // lines ever shown
    bool pending = false; std::string pendingText; uint32_t pendingAt = 0;   // ChatOpenWith: open with this typed, when possible
} d;

uint32_t NowMs() { return uint32_t(GetTickCount64()); }   // wrap-safe for elapsed-time math

// Chat text: the game's font, a dark outline, never taking clicks.
Text MakeText(float size, Rgba color) {
    Text t = w.kit.MakeText();
    if (!t) return t;
    t.Font(size, 1, style::kOutlineInk);
    t.Color(color);
    t.Align(Justify::Left);
    return t;
}

// A box of the chat's width holding a padded panel.
Panel MakeBand(Fixed& box, Rgba color, Margin padding) {
    box = w.kit.MakeFixed();
    box.Width(kWidth);
    w.column.Add(box).Align(HAlign::Left, VAlign::Bottom).Padding({0, 0, 0, 4});
    Panel p = w.kit.MakePanel();
    p.Color(color);
    p.Padding(padding);
    box.Content(p).Align(HAlign::Fill, VAlign::Fill);
    return p;
}

bool Build() {
    w.built = true;
    w.kit = Kit(host.Obj(), Vis::HitTestInvisible);
    const bool onTavern = host.OnTavernScreen();
    Canvas root = onTavern ? w.kit.FirstCanvas() : w.kit.Root();   // the Tavern's screens need not have a canvas as their root
    if (!root) { HSM_LOG("chat: %s root is not a CanvasPanel; chat overlay disabled", onTavern ? "the Tavern screen" : "UI_HUD"); return false; }
    ProbeFont(w.kit, host.Obj());
    // Bottom-left, growing upwards: the log panel, the input row under it, the idle hint at the bottom.
    w.column = w.kit.MakeColumn();
    root.Add(w.column).Anchor({{0.012, 0.965}, {0.012, 0.965}}, {0, 1}).AutoSize().Z(kZOrder);
    if (style::HudOpacity() < 1.f) w.column.Opacity(style::HudOpacity());   // hud_opacity
    w.logPanel = MakeBand(w.logBox, style::kSmoke, {12, 6, 12, 6});
    Box lines = w.kit.MakeColumn();
    w.logPanel.Content(lines).Align(HAlign::Fill, VAlign::Bottom);
    for (LogRow& r : w.rows) {
        r.row = w.kit.MakeRow();
        lines.Add(r.row).Align(HAlign::Fill, VAlign::Top).Padding({0, 1, 0, 1});
        r.name = MakeText(style::type::kEmphasis, style::kIron);
        r.row.Add(r.name).Align(HAlign::Left, VAlign::Top).Padding({0, 0, 8, 0});
        r.text = MakeText(style::type::kEmphasis, style::kBone);
        r.text.Wrap(true);
        r.row.Add(r.text).Fill().Align(HAlign::Fill, VAlign::Top);
    }
    Panel input = MakeBand(w.inputBox, kInputBack, {12, 4, 12, 4});
    Box inputColumn = w.kit.MakeColumn();
    input.Content(inputColumn).Align(HAlign::Fill, VAlign::Center);
    Box row = w.kit.MakeRow();
    inputColumn.Add(row).Align(HAlign::Fill, VAlign::Top);
    w.prompt = MakeText(style::type::kEmphasis, style::kBloodInk);
    w.prompt.Set(">");
    row.Add(w.prompt).Align(HAlign::Left, VAlign::Top).Padding({0, 0, 8, 0});
    w.draft = MakeText(style::type::kEmphasis, style::kBone);
    w.draft.Wrap(true);
    row.Add(w.draft).Fill().Align(HAlign::Fill, VAlign::Top);
    Box foot = w.kit.MakeRow();                          // under the line: "(N left)" near the byte cap, then the keys, at the right
    inputColumn.Add(foot).Align(HAlign::Fill, VAlign::Top).Padding({0, 2, 0, 0});
    w.counter = MakeText(style::type::kBody, style::kWarn);
    w.counter.Align(Justify::Right);
    foot.Add(w.counter).Fill().Align(HAlign::Fill, VAlign::Center);
    w.hint = MakeText(style::type::kBody, style::kIron);
    foot.Add(w.hint).Align(HAlign::Right, VAlign::Center).Padding({12, 0, 0, 0});
    w.idle = MakeText(style::type::kBody, style::kIron);
    w.idle.Shadow({style::kShadowPx, style::kShadowPx}, style::kShadowInk);   // outline and a shadow: it reads on a bright map
    w.column.Add(w.idle).Align(HAlign::Left, VAlign::Bottom).Padding({2, 0, 0, 0});
    if (!w.draft || !w.counter || !w.hint || !w.idle) { HSM_LOG("chat: could not make the chat widgets"); return false; }
    HSM_LOG("chat: overlay added to %s", onTavern ? "the Tavern screen (no UI_HUD there)" : "UI_HUD");
    return true;
}

bool Foreground() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

// Fresh press this frame, or (when allowRepeat) an auto-repeat while held. Updates the key's edge state. `state` is the
// key's GetAsyncKeyState: bit 15 down now, bit 0 pressed since the key was last asked, so a tap shorter than a frame
// (pressed and released between two polls, which a 20 fps frame makes common) still fires once (0.8.0-pre7, #65).
bool Fires(int vk, SHORT state, uint32_t now, bool allowRepeat) {
    Key& k = d.keys[vk];
    if (!(state & 0x8000)) { const bool tapped = (state & 1) && !k.down; k.down = false; return tapped; }
    if (!k.down) { k.down = true; k.heldSince = k.lastRepeat = now; return true; }
    if (!allowRepeat) return false;
    if (uint32_t(now - k.heldSince) < kRepeatDelayMs || uint32_t(now - k.lastRepeat) < kRepeatEveryMs) return false;
    k.lastRepeat = now;
    return true;
}
bool Fires(int vk, uint32_t now, bool allowRepeat) { return Fires(vk, GetAsyncKeyState(vk), now, allowRepeat); }

// One event into the session; the keyboard follows what it reports, and every take and give-back is logged (with why,
// when the event stands for something else: a level change is a hidden HUD).
void Feed(hsm::ChatEvent e, uint32_t now, const std::string& text = std::string(), const char* why = nullptr) {
    const hsm::ChatStep st = d.session.On(e, now, text);
    if (d.session.typing() && (st.captureChanged || e == hsm::ChatEvent::Char || e == hsm::ChatEvent::Backspace)) {
        d.typingAt = now;                   // the caret shows solid while keys go in, and blinks once they stop
    }
    if (st.captureChanged) d.refused = false;
    if (st.refused) { d.refused = true; d.refusedAt = now; }
    if (st.captureChanged) {
        if (d.capture) d.capture(st.capture);
        HSM_LOG("chat: capture %s (%s%s%s)", st.capture ? "on" : "off", hsm::ChatEventName(e), why ? ": " : "", why ? why : "");
    }
    if (st.send) d.outgoing.push_back(*st.send);
}

// Typed text as UTF-8 (the session refuses control characters and anything past the wire limit).
std::string Utf8(const wchar_t* in, int n) {
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, in, n, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return std::string();
    std::string u(size_t(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, in, n, u.data(), bytes, nullptr, nullptr);
    return u;
}

// The clipboard's text as UTF-8, empty when it holds none or cannot be opened (another program has it open). Only the
// first kClipUnits UTF-16 units are read: the draft holds 120 bytes, and a huge clipboard is not converted in full.
std::string ClipboardUtf8() {
    constexpr size_t kClipUnits = 8192;
    std::string out;
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) return out;
    if (!OpenClipboard(nullptr)) { HSM_LOG("chat: paste: the clipboard is in use"); return out; }
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h))) {
            size_t cap = GlobalSize(h) / sizeof(wchar_t), n = 0;
            if (cap > kClipUnits) cap = kClipUnits;
            while (n < cap && p[n]) ++n;
            static_assert(sizeof(wchar_t) == sizeof(char16_t), "UTF-16 wchar_t");
            out = hsm::Utf8FromUtf16(reinterpret_cast<const char16_t*>(p), n);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return out;
}

// Ctrl+V: the clipboard's text into the draft, as much of it as fits (PasteText makes it one line of valid text).
void Paste(uint32_t now) {
    const std::string text = hsm::PasteText(ClipboardUtf8(), d.session.freeBytes());
    if (!text.empty()) Feed(hsm::ChatEvent::Char, now, text);
}

// Keyboard state for ToUnicode, from this poll's async state (the thread message queue may not be pumped).
void BuildKeyState(BYTE (&ks)[256], const SHORT (&st)[256]) {
    for (int vk = 0; vk < 256; ++vk) ks[vk] = (st[vk] & 0x8000) ? 0x80 : 0;
    if (GetKeyState(VK_CAPITAL) & 1) ks[VK_CAPITAL] |= 1;
}

// Back from a stretch with no Poll: what the keys did meanwhile is not ours. GetAsyncKeyState's "pressed since last asked"
// bit still holds an Enter pressed in another window (Discord), in a menu or in the lobby's chat box, which opened the
// chat on the first Poll back with no key pressed in the fight (#136). Every key is asked once and forgotten, and a key
// still held counts as down already (it fires only once pressed again).
// Returns how many keys had a tap waiting (released, with the bit set), for the log.
int Drain() {
    int taps = 0;
    for (int vk = 0x08; vk <= 0xFE; ++vk) {
        const SHORT st = GetAsyncKeyState(vk);
        d.keys[vk] = Key{};
        d.keys[vk].down = (st & 0x8000) != 0;
        if ((st & 1) && !d.keys[vk].down) ++taps;
    }
    return taps;
}

// The chat has just opened: every key pressed while it was closed still has its "pressed since last asked" bit set, because
// only the open key was asked. The first typing poll would read each as a tap and type it (#1976). Ask every key once and
// forget it; a key still held counts as down already.
void DrainOnOpen(const char* how) {
    const int taps = Drain();
    HSM_LOG("chat: opened by %s; %d key(s) pressed before it opened were dropped, not typed", how, taps);
}

void Poll(uint32_t now) {
    if (!d.session.typing()) {
        const bool fired = Fires(d.openVk, now, false);
        const bool menu = d.paused && d.paused();
        if (d.menuNote.Step(menu, fired)) {   // no chat over a menu: the first press in it says so (Enter is a menu key too), and what was typed before is kept
            Notify(hsm::notices::Id::ChatPaused);
            HSM_LOG("chat: the chat key was pressed with a menu open; said so once, no chat");
        }
        if (!fired || menu) return;
        if (d.openVk != VK_RETURN) d.swallowVk = d.openVk;
        Feed(d.openVk == VK_RETURN ? hsm::ChatEvent::Enter : hsm::ChatEvent::OpenKey, now);
        if (d.session.typing()) DrainOnOpen("key");
        return;
    }
    if (d.paused && d.paused()) { Feed(hsm::ChatEvent::Paused, now); return; }
    SHORT st[256] = {};   // every key read once per poll: GetAsyncKeyState clears the "pressed since" bit it reports
    for (int vk = 0x08; vk <= 0xFE; ++vk) st[vk] = GetAsyncKeyState(vk);
    if (Fires(VK_ESCAPE, st[VK_ESCAPE], now, false)) { Feed(hsm::ChatEvent::Escape, now); return; }
    if (Fires(VK_RETURN, st[VK_RETURN], now, false)) { Feed(hsm::ChatEvent::Enter, now); return; }
    BYTE ks[256] = {};
    bool ksReady = false;
    // Ctrl is a command, not text (ToUnicode would give a control character); AltGr reports Ctrl too and does type.
    const bool ctrl = ((st[VK_CONTROL] | st[VK_LCONTROL] | st[VK_RCONTROL]) & 0x8000) && !(st[VK_RMENU] & 0x8000);
    for (int vk = 0x08; vk <= 0xFE; ++vk) {
        if (vk == VK_RETURN || vk == VK_ESCAPE) continue;
        if (vk == d.swallowVk) {   // held since it opened the chat: typed only once pressed again
            if (!(st[vk] & 0x8000)) { d.swallowVk = 0; d.keys[vk].down = false; }
            continue;
        }
        if (!Fires(vk, st[vk], now, !(ctrl && vk == 'V'))) continue;   // a held Ctrl+V pastes once
        if (ctrl) { if (vk == 'V') Paste(now); continue; }
        if (vk == VK_BACK) { Feed(hsm::ChatEvent::Backspace, now); continue; }
        if (!ksReady) { BuildKeyState(ks, st); ksReady = true; }
        WCHAR buf[8] = {};
        int n = ToUnicode(UINT(vk), MapVirtualKeyW(UINT(vk), MAPVK_VK_TO_VSC), ks, buf, 8, 0x4);   // 0x4: keep dead-key state
        if (n > 0) Feed(hsm::ChatEvent::Char, now, Utf8(buf, n));
    }
}

// ChatOpenWith's request that never came true. REPORT A BUG waits for the chat to type /bug into it: when the chat does not open,
// a notice says to press the chat key and type it.
void GiveUpPending(const char* why) {
    d.pending = false;
    HSM_LOG("chat: could not open with text: %s", why);
    if (d.pendingText.rfind("/bug", 0) == 0) Notify(hsm::notices::BugChatTimeout(hsm::ChatKeyLabel(d.session.key())));
}

// ChatOpenWith's request, once the chat can open (the key press would be refused the same way).
void OpenPending(uint32_t now) {
    if (uint32_t(now - d.pendingAt) > kPendingMs) { GiveUpPending("gave up"); return; }
    if (d.session.typing()) { d.pending = false; return; }
    if (d.paused && d.paused()) return;
    d.pending = false;
    d.session.ForgetDraft();   // the prefilled line is the whole line, not added to what a pause kept
    Feed(hsm::ChatEvent::OpenKey, now, std::string(), "text prefilled");
    if (d.session.typing()) { DrainOnOpen("text prefilled"); Feed(hsm::ChatEvent::Char, now, d.pendingText); }
}

void Draw(const ChatScene& s) {
    // Within 100 ms while a line is being typed: a respawn mid-line took the box away for up to a second (#65).
    if (host.Follow(s.visible, w.built, d.session.typing() ? 100 : 1000, d.tavern && s.visible) == hsm::ui::HudHost::Step::Changed) w = Widgets{};
    if (!host.Obj()) {
        // In the Tavern with nothing to sit on: the chat takes keys and sends, but shows nothing. Said every 30 s.
        if (d.tavern && s.visible && uint32_t(NowMs() - d.tavernWarnAt) > 30000) {
            d.tavernWarnAt = NowMs();
            HSM_LOG("chat: in the Tavern, but neither UI_HUD nor the Tavern's screen is on screen; nothing to draw the chat on yet");
        }
        return;
    }
    if (!w.built && !Build()) return;
    w.column.Pivot({0, 1}); w.column.Scale(style::HudScale());   // HUD SIZE (#4235), about the bottom left
    w.column.Show(s.visible);
    if (!s.visible) return;
    w.logBox.Show(s.panel > 0);
    w.logPanel.Color({style::kSmoke.r, style::kSmoke.g, style::kSmoke.b, style::kSmoke.a * s.panel});
    for (size_t i = 0; i < w.rows.size(); ++i) {
        LogRow& r = w.rows[i];
        r.row.Show(i < s.lines.size());
        if (i >= s.lines.size()) continue;
        const ChatLineView& l = s.lines[i];
        r.name.Set(l.name.text); r.name.Color(l.name.color);
        r.text.Set(l.text.text); r.text.Color(l.text.color);
        r.row.Opacity(l.opacity);
    }
    w.inputBox.Show(s.input);
    if (s.input) {
        w.draft.Set(s.draft + (s.caret ? "_" : " "));
        w.hint.Set(s.hint.text); w.hint.Color(s.hint.color);
        w.counter.Set(s.counter.text); w.counter.Color(s.counter.color);
    }
    w.idle.Show(s.idle.visible);
    if (s.idle.visible) { w.idle.Set(s.idle.text); w.idle.Color(s.idle.color); w.idle.Opacity(s.idle.opacity); }
}

int VkOf(ChatKey k) {
    switch (k) {
        case ChatKey::T: return 'T';
        case ChatKey::Y: return 'Y';
        case ChatKey::U: return 'U';
        case ChatKey::Enter: break;
    }
    return VK_RETURN;
}

}  // namespace

void ChatSetup(ChatKey key, std::function<void(bool on)> capture, std::function<bool()> paused) {
    d.session = hsm::ChatSession(key);
    d.openVk = VkOf(key);
    d.capture = std::move(capture);
    d.paused = std::move(paused);
}

void ChatTick(const HudScene& m, bool tavern) {
    uint32_t now = NowMs();
    d.tavern = tavern;
    if (m.visible && !d.hudShown) d.hudAt = now;
    d.hudShown = m.visible;
    if (!Foreground() || !m.visible) {
        // Keys are read only while the game window is foreground and the overlay is active; a line being typed is dropped
        // and the keyboard given back.
        for (Key& k : d.keys) k.down = false;
        d.swallowVk = 0;
        d.stale = true;
        d.menuNote.Reset();
        if (d.session.typing()) Feed(!Foreground() ? hsm::ChatEvent::FocusLost : hsm::ChatEvent::HudHidden, now);
    } else if (!d.session.typing() && game::fetchlink::KeysHeld()) {
        // Fetch's menu has the keyboard: the chat key is Fetch's, and what is pressed meanwhile is forgotten when it closes
        // (Drain). A line already being typed is left as it is (Fetch closes its menu then).
        d.stale = true;
    } else {
        if (d.stale) { Drain(); d.stale = false; }
        if (d.pending) OpenPending(now);
        Poll(now);
    }
    if (d.pending && uint32_t(now - d.pendingAt) > kPendingMs) {   // the chat never came up (no fight on screen)
        GiveUpPending(m.visible ? "the chat is not on this screen (it was busy)" : "the chat is not on this screen (no fight here)");
    }
    ChatLocal c;
    c.hud = m.visible; c.hudAtMs = d.hudAt; c.key = d.session.key();
    c.lines.assign(d.lines.begin(), d.lines.end());
    c.typing = d.session.typing(); c.typingAtMs = d.typingAt; c.draft = d.session.draft();
    c.refused = d.refused; c.refusedAtMs = d.refusedAt;
    Draw(BuildChatScene(c, now));
    NoticesTick(m);   // the notices and the kill feed, in the corner opposite the chat
}

std::optional<std::string> TakeOutgoing() {
    if (d.outgoing.empty()) return std::nullopt;
    std::string s = std::move(d.outgoing.front());
    d.outgoing.pop_front();
    return s;
}

void ShowLine(const std::string& name, Rgba ink, const std::string& text) {
    std::string clean = hsm::SanitizeChat(text);
    if (clean.empty()) return;
    d.lines.push_back(ChatEntry{hsm::SanitizeChat(name), ink, clean, NowMs()});
    ++d.added;
    while (d.lines.size() > hsm::kChatLogLines) d.lines.pop_front();
}

void ChatOpenWith(const std::string& text) {
    if (d.session.typing()) return;
    d.pending = true; d.pendingText = text; d.pendingAt = NowMs();
}

bool Typing() { return d.session.typing() || d.lobbyTyping; }

bool ChatHudShown() { return d.hudShown; }
void SetLobbyTyping(bool on) { d.lobbyTyping = on; }
std::vector<ChatEntry> ChatHistory() { return std::vector<ChatEntry>(d.lines.begin(), d.lines.end()); }
uint32_t ChatLinesAdded() { return d.added; }
void ChatClearLines() { d.lines.clear(); }

void ChatDrop(const char* why) {
    NoticesDrop();    // no HUD to show them on (the chat is gone with it)
    d.stale = true;   // no ChatTick this frame (no session): the keys go unread
    d.session.ForgetDraft();   // what a pause kept belongs to this match
    if (!d.session.typing()) return;
    d.swallowVk = 0;
    Feed(hsm::ChatEvent::HudHidden, NowMs(), std::string(), why);
}

}  // namespace hsm::ui
