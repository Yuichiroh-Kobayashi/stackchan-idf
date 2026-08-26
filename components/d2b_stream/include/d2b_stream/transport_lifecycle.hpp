// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstdint>

namespace stackchan::d2b {

class TransportLifecycle {
public:
    enum class Stage : std::uint8_t {
        disconnected, connected, ready, streaming, stop_intent,
        producer_acked, end_queued, end_sent, stopped_queued,
    };
    enum class Event : std::uint8_t {
        connected, ready, streaming, stop_intent, producer_acked,
        end_queued, end_sent, stopped_queued, stopped_sent, disconnected,
    };
    struct Token { int fd{-1}; std::uint32_t generation{}; };

    bool connect(int fd);
    bool hello_accepted();
    bool stream_started(std::uint32_t stream_id);
    bool note_produced(std::uint32_t generation, std::uint64_t next_sequence);
    bool request_stop(std::uint64_t recognition_us);
    bool producer_ack(std::uint64_t next_sequence);
    bool acquisition_drained();
    bool end_send_succeeded();
    bool stopped_enqueued();
    bool stopped_send_succeeded();
    bool disconnect();

    bool schedule(Token& out, std::uint32_t now_ticks, bool output_pending);
    bool token_current(const Token& token) const;
    bool complete_token(const Token& token);
    bool queue_work_failed(const Token& token, std::uint32_t now_ticks);
    bool retry_due(std::uint32_t now_ticks, bool output_pending) const;

    bool connected() const { return stage_ != Stage::disconnected; }
    bool producer_should_run() const { return stage_ == Stage::streaming; }
    bool stop_requested() const {
        return stage_ == Stage::stop_intent || stage_ == Stage::producer_acked ||
               stage_ == Stage::end_queued || stage_ == Stage::end_sent ||
               stage_ == Stage::stopped_queued;
    }
    bool streaming_or_stopping() const {
        return stage_ == Stage::streaming || stop_requested();
    }
    Stage stage() const { return stage_; }
    int fd() const { return fd_; }
    std::uint32_t generation() const { return generation_; }
    std::uint32_t stream_id() const { return stream_id_; }
    std::uint64_t recognition_us() const { return recognition_us_; }
    std::uint64_t next_sequence() const { return next_sequence_; }
    bool token_pending() const { return token_pending_; }
    std::uint8_t event_count() const { return event_count_; }
    Event event(std::uint8_t index) const { return events_[index]; }

private:
    void log(Event event);
    Stage stage_{Stage::disconnected};
    int fd_{-1};
    std::uint32_t generation_{};
    std::uint32_t stream_id_{};
    std::uint64_t recognition_us_{};
    std::uint64_t next_sequence_{};
    bool token_pending_{};
    Token pending_token_{};
    std::uint32_t retry_at_{};
    std::uint8_t backoff_shift_{};
    std::array<Event, 16> events_{};
    std::uint8_t event_count_{};
};

} // namespace stackchan::d2b
