#pragma once
#include <cstdint>
#include <vector>

namespace hsm::steam {
constexpr uint32_t kHalfSwordApp = 2397300;
constexpr uint32_t kTicketLimit = 4096;
constexpr uint64_t kVerifyMs = 30000;

inline bool CanPlay(uint32_t app, bool online, bool subscribed) {
    return app == kHalfSwordApp && online && subscribed;
}

// One fresh ticket per pair of lobby members. Only Steam's callback can approve
// the remote license. The peer's acknowledgement keeps Hello behind both checks.
struct License {
    uint64_t started = 0;
    uint32_t handle = 0;
    std::vector<uint8_t> ticket;
    bool begun = false, verified = false, sent = false, acknowledged = false, failed = false;

    // A rejected peer stays blocked until Steam reports it has left.
    bool admitted = false, released = false;
    bool Allowed() const { return !failed && verified && sent && acknowledged; }
    void Expire(uint64_t now) {
        if (!Allowed() && now - started >= kVerifyMs) failed = true;
    }
    template<class Begin>
    void Receive(const std::vector<uint8_t>& data, Begin begin) {
        if (failed) return;
        if (data.size() == 1 && data.front() == 1) {
            acknowledged = true;
        } else if (!begun) {
            begun = data.size() >= 2 && data.size() <= kTicketLimit && begin(data);
            if (!begun) failed = true;
        }
    }
    void Validate(int response) {
        if (!begun || failed) return;
        if (response != 0) failed = true;   // includes revocation after admission
        else verified = true;
    }
};
}  // namespace hsm::steam
