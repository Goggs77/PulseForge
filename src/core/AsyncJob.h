#pragma once

#include <chrono>
#include <cstddef>
#include <future>
#include <utility>
#include <vector>

namespace pf {

// A single replaceable background job. Replacing or abandoning the active job
// must not wait for it: its future is kept alive until it finishes, then reaped
// by the owner. This is used by audio import, where a slow decode must not block
// the editor when the user drops another file.
template <typename Result>
class AsyncJob {
public:
    AsyncJob() = default;
    AsyncJob(const AsyncJob &) = delete;
    AsyncJob &operator=(const AsyncJob &) = delete;

    ~AsyncJob() { waitAll(); }

    template <typename Work>
    void start(Work &&work) {
        abandon();
        current_ = std::async(std::launch::async, std::forward<Work>(work));
    }

    bool active() const { return current_.valid(); }

    bool ready() const {
        return current_.valid() &&
               current_.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
    }

    Result take() {
        Result result = current_.get();
        current_ = {};
        return result;
    }

    // Keeps the active future alive while making the slot immediately reusable.
    void abandon() {
        if (!current_.valid()) return;
        retired_.push_back(std::move(current_));
        current_ = {};
    }

    // Releases completed abandoned futures without blocking. Their results are
    // intentionally discarded.
    void reap() {
        for (auto it = retired_.begin(); it != retired_.end();) {
            if (it->wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
                ++it;
                continue;
            }
            it->get();
            it = retired_.erase(it);
        }
    }

    // Used at application shutdown and by tests. Never call this on a path that
    // needs to remain responsive.
    void waitAll() {
        if (current_.valid()) current_.wait();
        for (auto &future : retired_) future.wait();
        current_ = {};
        retired_.clear();
    }

    std::size_t abandonedCount() const { return retired_.size(); }

private:
    std::future<Result> current_;
    std::vector<std::future<Result>> retired_;
};

}  // namespace pf
