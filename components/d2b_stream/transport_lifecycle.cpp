// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/transport_lifecycle.hpp>

namespace stackchan::d2b {

void TransportLifecycle::log(Event event)
{
    if (event_count_ < events_.size()) events_[event_count_++] = event;
}

bool TransportLifecycle::connect(int fd)
{
    if (fd < 0 || stage_ != Stage::disconnected || generation_ == UINT32_MAX) return false;
    fd_ = fd;
    ++generation_;
    stage_ = Stage::connected;
    stream_id_ = 0;
    recognition_us_ = 0;
    next_sequence_ = 0;
    token_pending_ = false;
    retry_at_ = 0;
    backoff_shift_ = 0;
    event_count_ = 0;
    log(Event::connected);
    return true;
}

bool TransportLifecycle::hello_accepted()
{
    if (stage_ != Stage::connected) return false;
    stage_ = Stage::ready;
    log(Event::ready);
    return true;
}

bool TransportLifecycle::stream_started(std::uint32_t stream_id)
{
    if (stage_ != Stage::ready || stream_id == 0) return false;
    stage_ = Stage::streaming;
    stream_id_ = stream_id;
    recognition_us_ = 0;
    next_sequence_ = 0;
    log(Event::streaming);
    return true;
}

bool TransportLifecycle::note_produced(std::uint32_t generation,
                                       std::uint64_t next_sequence)
{
    if (generation != generation_ ||
        (stage_ != Stage::streaming && stage_ != Stage::stop_intent) ||
        next_sequence < next_sequence_) return false;
    next_sequence_ = next_sequence;
    return true;
}

bool TransportLifecycle::request_stop(std::uint64_t recognition_us)
{
    if (stage_ != Stage::streaming) return false;
    recognition_us_ = recognition_us;
    stage_ = Stage::stop_intent;
    log(Event::stop_intent);
    return true;
}

bool TransportLifecycle::producer_ack(std::uint64_t next_sequence)
{
    if (stage_ != Stage::stop_intent || next_sequence < next_sequence_) return false;
    next_sequence_ = next_sequence;
    stage_ = Stage::producer_acked;
    log(Event::producer_acked);
    return true;
}

bool TransportLifecycle::acquisition_drained()
{
    if (stage_ != Stage::producer_acked) return false;
    stage_ = Stage::end_queued;
    log(Event::end_queued);
    return true;
}

bool TransportLifecycle::end_send_succeeded()
{
    if (stage_ != Stage::end_queued) return false;
    stage_ = Stage::end_sent;
    log(Event::end_sent);
    return true;
}

bool TransportLifecycle::stopped_enqueued()
{
    if (stage_ != Stage::end_sent) return false;
    stage_ = Stage::stopped_queued;
    log(Event::stopped_queued);
    return true;
}

bool TransportLifecycle::stopped_send_succeeded()
{
    if (stage_ != Stage::stopped_queued) return false;
    stage_ = Stage::ready;
    stream_id_ = 0;
    recognition_us_ = 0;
    next_sequence_ = 0;
    log(Event::stopped_sent);
    return true;
}

bool TransportLifecycle::disconnect()
{
    if (stage_ == Stage::disconnected) return false;
    stage_ = Stage::disconnected;
    fd_ = -1;
    stream_id_ = 0;
    recognition_us_ = 0;
    next_sequence_ = 0;
    token_pending_ = false;
    log(Event::disconnected);
    return true;
}

bool TransportLifecycle::schedule(Token& out, std::uint32_t now_ticks,
                                  bool output_pending)
{
    const bool retry_due = static_cast<std::int32_t>(now_ticks - retry_at_) >= 0;
    if (!connected() || !output_pending || token_pending_ || !retry_due) return false;
    pending_token_ = Token{fd_, generation_};
    token_pending_ = true;
    out = pending_token_;
    return true;
}

bool TransportLifecycle::token_current(const Token& token) const
{
    return token_pending_ && token.fd == pending_token_.fd &&
           token.generation == pending_token_.generation && token.fd == fd_ &&
           token.generation == generation_;
}

bool TransportLifecycle::complete_token(const Token& token)
{
    if (!token_current(token)) return false;
    token_pending_ = false;
    retry_at_ = 0;
    backoff_shift_ = 0;
    return true;
}

bool TransportLifecycle::queue_work_failed(const Token& token,
                                           std::uint32_t now_ticks)
{
    if (!token_current(token)) return false;
    token_pending_ = false;
    if (backoff_shift_ < 6) ++backoff_shift_;
    retry_at_ = now_ticks + (std::uint32_t{1} << backoff_shift_);
    return true;
}

bool TransportLifecycle::retry_due(std::uint32_t now_ticks,
                                   bool output_pending) const
{
    return connected() && output_pending && !token_pending_ &&
           static_cast<std::int32_t>(now_ticks - retry_at_) >= 0;
}

} // namespace stackchan::d2b
