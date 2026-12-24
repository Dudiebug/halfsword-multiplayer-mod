// The lobby owner publishes the proposal and tally. Each player can write only their own answer.
#pragma once
#include "match/hsm_lobby_scene.h"
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace hsm {

struct ModeBallot {
    enum class Result { None, Open, Passed, Failed, Expired, Cancelled };
    static constexpr uint64_t duration = 30000;
    uint64_t owner = 0, serial = 0;
    size_t card = 0;
    Result result = Result::None;
    unsigned yes = 0, no = 0, total = 0, seconds = 0;
    bool open() const { return result == Result::Open; }
    unsigned needed() const { return total / 2 + 1; }
    std::string Answer(bool agree) const {
        return std::to_string(owner) + ":" + std::to_string(serial) + (agree ? ":y" : ":n");
    }
    std::string Encode() const {
        return std::to_string(owner) + ":" + std::to_string(serial) + ":" + std::to_string(card) + ":" +
               std::to_string(int(result)) + ":" + std::to_string(yes) + ":" + std::to_string(no) + ":" +
               std::to_string(total) + ":" + std::to_string(seconds);
    }
    static ModeBallot Read(std::string_view text, uint64_t host) {
        if (!host || text.empty() || text.size() > 96) return {};
        uint64_t f[8]{};
        const char* p = text.data();
        const char* end = p + text.size();
        for (size_t i = 0; i < 8; ++i) {
            const auto r = std::from_chars(p, end, f[i]);
            if (r.ec != std::errc{}) return {};
            p = r.ptr;
            if (i < 7 && (p == end || *p++ != ':')) return {};
        }
        if (p != end || f[0] != host || !f[1] || f[2] >= kModeCardCount ||
            f[3] < unsigned(Result::Open) || f[3] > unsigned(Result::Cancelled) ||
            f[6] < kMinPlayerLimit || f[6] > kMaxPlayerLimit || !f[4] || f[4] > f[6] || f[5] > f[6] - f[4] || f[7] > duration / 1000) return {};
        return {host, f[1], size_t(f[2]), Result(f[3]), unsigned(f[4]), unsigned(f[5]), unsigned(f[6]), unsigned(f[7])};
    }
};

class ModeVote {
    std::vector<uint64_t> electorate_;
    uint64_t end_ = 0;
public:
    using Result = ModeBallot::Result;
    ModeBallot view;
    static bool Available(size_t card, const std::vector<ModeCard>& modes) {
        return card < modes.size() && modes[card].shown && modes[card].enabled && !modes[card].selected;
    }
    bool Start(uint64_t host, size_t card, std::vector<uint64_t> members, uint64_t now, const std::vector<ModeCard>& modes) {
        if (view.open() || members.size() < kMinPlayerLimit || members.size() > kMaxPlayerLimit || !Available(card, modes)) return false;
        std::sort(members.begin(), members.end());
        if (!members.front() || !std::binary_search(members.begin(), members.end(), host) ||
            std::adjacent_find(members.begin(), members.end()) != members.end()) return false;
        electorate_ = std::move(members);
        end_ = now + ModeBallot::duration;
        view = {host, std::max(now, view.serial + 1), card, Result::Open, 1, 0, unsigned(electorate_.size()), unsigned(ModeBallot::duration / 1000)};
        return true;
    }
    // A change of seats cancels the proposal. A departing voter cannot turn a minority into a majority.
    Result Tick(uint64_t now, const std::vector<std::pair<uint64_t, std::string>>& votes) {
        if (!view.open()) return view.result;
        if (now >= end_) return view.result = Result::Expired;
        std::vector<uint64_t> present;
        for (const auto& v : votes) present.push_back(v.first);
        std::sort(present.begin(), present.end());
        if (present != electorate_) return view.result = Result::Cancelled;
        view.seconds = unsigned((end_ - now + 999) / 1000);
        view.yes = 1; view.no = 0;
        const auto yes = view.Answer(true), no = view.Answer(false);
        for (const auto& [id, answer] : votes) {
            if (id == view.owner) continue;
            if (answer == yes) ++view.yes;
            if (answer == no) ++view.no;
        }
        if (view.yes >= view.needed()) view.result = Result::Passed;
        else if (view.total - view.no < view.needed()) view.result = Result::Failed;
        return view.result;
    }
};

}  // namespace hsm
