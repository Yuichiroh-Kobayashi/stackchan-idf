// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include <d2b_stream/protocol.hpp>

namespace stackchan::d2b {

class AcquisitionQueue {
public:
    void push(PcmBlock block);
    std::optional<PcmBlock> pop();
    std::size_t size() const { return size_; }
    std::uint64_t dropped_samples() const { return dropped_; }

private:
    std::array<PcmBlock, 4> queue_{};
    std::size_t head_{};
    std::size_t size_{};
    std::uint64_t dropped_{};
};

class OutputQueue {
public:
    bool push(const OutboundFrame& frame);
    std::optional<OutboundFrame> pop();
    std::size_t size() const { return size_; }
    std::uint64_t dropped_samples() const { return dropped_; }

private:
    std::array<OutboundFrame, 2> queue_{};
    std::size_t head_{};
    std::size_t size_{};
    std::uint64_t dropped_{};
};

class PcmSession {
public:
    explicit PcmSession(std::uint32_t stream_id, std::uint64_t /*anchor_us*/)
        : stream_id_(stream_id) {}
    bool encode_data(const PcmBlock& block, OutboundFrame& out);
    // Clear discontinuity causes only after the fully encoded record entered
    // the bounded output queue.
    void commit_output_accept();
    bool encode_end(std::uint64_t next_sequence, std::uint64_t recognized_us,
                    OutboundFrame& out) const;
    // True only when this sequence would expose a positive gap on the wire.
    // A producer-overflow cause is deferred until that record is consumed.
    bool has_positive_gap(std::uint64_t sequence) const;
    void producer_loss();
    // False means sequence 0 was rejected before any data reached the output
    // path and the stream must close rather than invent a later start.
    bool output_loss();
    bool sequence_zero_lost() const { return zero_lost_; }

private:
    std::uint32_t stream_id_;
    bool first_{true};
    bool first_output_accepted_{};
    bool producer_loss_{};
    bool output_loss_{};
    bool pending_cause_{};
    bool zero_lost_{};
    std::uint64_t previous_end_{};
};

class DrainToken {
public:
    bool schedule();
    void clear();
    unsigned failures() const { return failures_; }
    void failed();

private:
    bool scheduled_{};
    unsigned failures_{};
};

struct DeliveryIdentity {
    int fd{-1};
    std::uint32_t generation{};
    bool matches(int current_fd, std::uint32_t current_generation) const
    {
        return fd == current_fd && generation == current_generation;
    }
};

} // namespace stackchan::d2b
