#pragma once

#include <string>

namespace pf {

// Coalesces repeated display ticks onto one project-frame evaluation. `key`
// must include every serialized graph setting and media identity that affects
// the rendered frame.
class EvaluationCache {
public:
    bool shouldEvaluate(int frame, const std::string &key) {
        if (frame == frame_ && key == key_) return false;
        frame_ = frame;
        key_ = key;
        return true;
    }

    void reset() {
        frame_ = -1;
        key_.clear();
    }

private:
    int frame_ = -1;
    std::string key_;
};

}  // namespace pf
