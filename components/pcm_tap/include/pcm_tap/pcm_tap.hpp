// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0

#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace stackchan::pcm_tap {

inline constexpr std::size_t kSamplesPerFrame = 256;
inline constexpr std::size_t kCapacityFrames = 4;

struct PcmFrame {
    std::uint64_t first_sample_sequence{};
    std::uint32_t generation{};
    std::array<std::int16_t, kSamplesPerFrame> samples{};
};

enum class PublishResult {
    Disabled,
    Published,
    DroppedFull,
};

enum class ControlResult {
    Completed,
    ProducerInFlight,
};

struct AttachResult {
    ControlResult result;
    // Valid only when result is Completed.
    std::uint32_t generation;
};

struct TapStats {
    std::uint32_t generation{};
    std::uint32_t pending_frames{};
    std::uint32_t dropped_frames{};
    std::uint32_t dropped_samples{};
    bool active{};
};

// Fixed-capacity single-producer/single-consumer PCM retention.
//
// The mic task is the sole producer. The future local D2B producer is the sole
// consumer and also owns attach()/detach(); those control calls and try_pop()
// must not be invoked concurrently by multiple consumers. Control attempts
// never wait: ProducerInFlight means the caller must retry later. A detach
// attempt makes the tap inactive immediately, while cleanup and zeroization
// complete only when a later attempt observes the producer quiescent.
// try_publish() never waits, retries, logs, or allocates.
class PcmTap {
public:
    PcmTap() noexcept = default;

    PcmTap(const PcmTap&) = delete;
    PcmTap& operator=(const PcmTap&) = delete;

    [[nodiscard]] AttachResult attach() noexcept;
    [[nodiscard]] ControlResult detach() noexcept;

    [[nodiscard]] PublishResult try_publish(const std::array<std::int16_t, kSamplesPerFrame>& samples) noexcept;
    [[nodiscard]] bool try_pop(PcmFrame& frame) noexcept;

    // Diagnostic snapshot only: fields are loaded individually, not as one
    // cross-field atomic transaction. pending_frames is always clamped to the
    // fixed ring capacity during a concurrent lifecycle transition.
    [[nodiscard]] TapStats stats() const noexcept;

private:
    static constexpr std::uint32_t kActiveBit = 1U << 0;
    static constexpr std::uint32_t kProducerBit = 1U << 1;
    static constexpr std::uint32_t kGenerationIncrement = 1U << 2;
    static constexpr std::uint32_t kGenerationMask = ~(kActiveBit | kProducerBit);

    void reset_session() noexcept;
    void clear_slots() noexcept;

    std::array<PcmFrame, kCapacityFrames> slots_{};

    // The producer release-publishes a completed slot through write_count_.
    // The consumer acquire-loads it before copying, then release-publishes the
    // freed slot through read_count_; the producer acquire-loads that value.
    std::atomic<std::uint32_t> write_count_{0};
    std::atomic<std::uint32_t> read_count_{0};

    // active/generation/producer-in-flight share one atomic word, so detach
    // cannot miss a producer entering between separate atomic operations.
    std::atomic<std::uint32_t> lifecycle_{0};
    std::atomic<std::uint32_t> dropped_frames_{0};
    std::atomic<std::uint32_t> dropped_samples_{0};

    // Sole-producer state. attach()/detach() touch it only after the producer
    // is excluded, so it does not need a wider, potentially non-lock-free
    // 64-bit atomic on ESP32-S3.
    std::uint64_t next_sample_sequence_{0};
};

// Process-lifetime, default-disabled tap used by the existing mic-lip task and
// a future local consumer. This component has no network or M5Unified knowledge.
[[nodiscard]] PcmTap& microphone_tap() noexcept;

} // namespace stackchan::pcm_tap
