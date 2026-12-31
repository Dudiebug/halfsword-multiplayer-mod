// E1 diagnostics for one vertex-paint queue. AddTask numbers tasks from 1 through 99,999.
// A decrease between samples is consistent with ID reuse. Sampling can miss a wrap or see a reset.
#pragma once
#include <cstdint>
#include <string>

namespace hsm {

class PaintCounterHistory {
public:
    // Zero before the first task and unreadable samples both break the comparison.
    std::string Sample(int32_t id) {
        const bool valid = id >= 0 && id <= 99999;
        if (id > 0 && id < previous_) {
            ++drops_;
            from_ = previous_;
            to_ = id;
        }
        previous_ = valid ? id : 0;
        std::string text = "id counter " + (valid ? std::to_string(id) : "?") + ", drops " + std::to_string(drops_);
        if (drops_) text += " (" + std::to_string(from_) + "->" + std::to_string(to_) + ")";
        return text;
    }

private:
    int32_t previous_ = 0, from_ = 0, to_ = 0;
    uint32_t drops_ = 0;
};

}  // namespace hsm
