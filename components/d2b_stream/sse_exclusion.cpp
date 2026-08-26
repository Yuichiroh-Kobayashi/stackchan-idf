// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/sse_exclusion.hpp>

namespace stackchan::d2b {

bool SseExclusion::begin_sse()
{
    if (state_ != State::idle) return false;
    state_ = State::worker_active;
    return true;
}

SseExclusion::Admission SseExclusion::request_d2b()
{
    if (state_ == State::idle) {
        state_ = State::d2b_reserved;
        return Admission::reserved_now;
    }
    if (state_ == State::worker_active) {
        // The handshake that requests the stop is rejected. Keeping a D2B
        // reservation after that failed handshake would inhibit SSE forever,
        // so worker completion returns to idle and a later retry reserves D2B.
        state_ = State::worker_stopping;
        return Admission::waiting_for_worker;
    }
    if (state_ == State::d2b_reserved) return Admission::reserved_now;
    return Admission::denied;
}

bool SseExclusion::worker_complete()
{
    if (state_ != State::worker_active && state_ != State::worker_stopping) return false;
    state_ = State::idle;
    return true;
}

bool SseExclusion::commit_d2b()
{
    if (state_ != State::d2b_reserved) return false;
    state_ = State::d2b_active;
    return true;
}

bool SseExclusion::fail_handshake()
{
    if (state_ != State::d2b_reserved) return false;
    state_ = State::idle;
    return true;
}

bool SseExclusion::release_d2b()
{
    if (state_ != State::d2b_reserved && state_ != State::d2b_active) return false;
    state_ = State::idle;
    return true;
}

} // namespace stackchan::d2b
