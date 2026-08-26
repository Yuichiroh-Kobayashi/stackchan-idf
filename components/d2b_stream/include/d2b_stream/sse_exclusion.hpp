// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <cstdint>

namespace stackchan::d2b {

// Pure fixed-state ownership model shared by the ESP SSE adapter and host
// tests. Callers serialize transitions with their platform lock.
class SseExclusion {
public:
    enum class State : std::uint8_t {
        idle,
        worker_active,
        worker_stopping,
        d2b_reserved,
        d2b_active,
    };
    enum class Admission : std::uint8_t { denied, waiting_for_worker, reserved_now };

    bool begin_sse();
    Admission request_d2b();
    bool worker_complete();
    bool commit_d2b();
    bool fail_handshake();
    bool release_d2b();
    bool excluded() const {
        return state_ == State::worker_stopping || state_ == State::d2b_reserved ||
               state_ == State::d2b_active;
    }
    bool sse_may_send() const { return state_ == State::worker_active; }
    bool d2b_active() const { return state_ == State::d2b_active; }
    State state() const { return state_; }
private:
    State state_{State::idle};
};

} // namespace stackchan::d2b
