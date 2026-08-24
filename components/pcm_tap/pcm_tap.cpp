// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0

#include "pcm_tap/pcm_tap.hpp"

namespace stackchan::pcm_tap {

namespace {

PcmTap g_microphone_tap;

} // namespace

AttachResult PcmTap::attach() noexcept {
    // Closing the old session first prevents a producer that has not yet won
    // its entry CAS from entering. An already-entered producer keeps its bit
    // until its one bounded attempt finishes; control never waits for it.
    const std::uint32_t previous = lifecycle_.fetch_and(~kActiveBit, std::memory_order_acq_rel);
    if ((previous & kProducerBit) != 0U) {
        return AttachResult{.result = ControlResult::ProducerInFlight, .generation = 0};
    }

    reset_session();

    std::uint32_t generation_bits =
        (previous & kGenerationMask) + kGenerationIncrement;
    if (generation_bits == 0U) {
        generation_bits = kGenerationIncrement;
    }

    // Release makes the reset session state visible before a producer can
    // observe the active session.
    lifecycle_.store(generation_bits | kActiveBit, std::memory_order_release);
    return AttachResult{
        .result = ControlResult::Completed,
        .generation = generation_bits / kGenerationIncrement,
    };
}

ControlResult PcmTap::detach() noexcept {
    // Inactive becomes publication-visible on the first attempt, prohibiting
    // new producer entry and consumer visibility. Cleanup is retryable so this
    // control path cannot preempt an in-flight producer and spin indefinitely.
    const std::uint32_t previous = lifecycle_.fetch_and(~kActiveBit, std::memory_order_acq_rel);
    if ((previous & kProducerBit) != 0U) {
        return ControlResult::ProducerInFlight;
    }

    reset_session();
    return ControlResult::Completed;
}

void PcmTap::reset_session() noexcept {
    write_count_.store(0, std::memory_order_relaxed);
    read_count_.store(0, std::memory_order_relaxed);
    dropped_frames_.store(0, std::memory_order_relaxed);
    dropped_samples_.store(0, std::memory_order_relaxed);
    next_sample_sequence_ = 0;
    clear_slots();
}

PublishResult PcmTap::try_publish(const std::array<std::int16_t, kSamplesPerFrame>& samples) noexcept {
    std::uint32_t lifecycle = lifecycle_.load(std::memory_order_acquire);
    if ((lifecycle & kActiveBit) == 0U || (lifecycle & kProducerBit) != 0U) {
        return PublishResult::Disabled;
    }
    if (!lifecycle_.compare_exchange_strong(lifecycle, lifecycle | kProducerBit, std::memory_order_acq_rel,
                                            std::memory_order_acquire)) {
        // A concurrent lifecycle transition wins; the producer never retries.
        return PublishResult::Disabled;
    }
    const std::uint32_t generation = (lifecycle & kGenerationMask) / kGenerationIncrement;

    const std::uint64_t frame_sequence = next_sample_sequence_;
    next_sample_sequence_ += kSamplesPerFrame;

    const std::uint32_t write = write_count_.load(std::memory_order_relaxed);
    const std::uint32_t read = read_count_.load(std::memory_order_acquire);
    if (write - read >= kCapacityFrames) {
        dropped_frames_.fetch_add(1U, std::memory_order_relaxed);
        dropped_samples_.fetch_add(static_cast<std::uint32_t>(kSamplesPerFrame), std::memory_order_relaxed);
        lifecycle_.fetch_and(~kProducerBit, std::memory_order_release);
        return PublishResult::DroppedFull;
    }

    PcmFrame& slot = slots_[write % kCapacityFrames];
    slot.first_sample_sequence = frame_sequence;
    slot.generation = generation;
    slot.samples = samples;

    // Publish only after the complete frame copy is visible to the consumer.
    write_count_.store(write + 1U, std::memory_order_release);
    lifecycle_.fetch_and(~kProducerBit, std::memory_order_release);
    return PublishResult::Published;
}

bool PcmTap::try_pop(PcmFrame& frame) noexcept {
    const std::uint32_t lifecycle = lifecycle_.load(std::memory_order_acquire);
    if ((lifecycle & kActiveBit) == 0U) {
        return false;
    }

    const std::uint32_t read = read_count_.load(std::memory_order_relaxed);
    const std::uint32_t write = write_count_.load(std::memory_order_acquire);
    if (read == write) {
        return false;
    }

    const PcmFrame candidate = slots_[read % kCapacityFrames];
    const std::uint32_t current_lifecycle = lifecycle_.load(std::memory_order_acquire);
    const std::uint32_t generation = (current_lifecycle & kGenerationMask) / kGenerationIncrement;
    if ((current_lifecycle & kActiveBit) == 0U || candidate.generation != generation) {
        return false;
    }

    frame = candidate;
    // Release prevents the producer from reusing the slot until our copy is
    // complete; its acquire-load pairs with this store.
    read_count_.store(read + 1U, std::memory_order_release);
    return true;
}

TapStats PcmTap::stats() const noexcept {
    const std::uint32_t lifecycle = lifecycle_.load(std::memory_order_acquire);
    const bool active = (lifecycle & kActiveBit) != 0U;
    const std::uint32_t write = write_count_.load(std::memory_order_acquire);
    const std::uint32_t read = read_count_.load(std::memory_order_acquire);
    const std::uint32_t observed_pending = write - read;
    const std::uint32_t bounded_pending = observed_pending <= kCapacityFrames ? observed_pending : 0;
    return TapStats{
        .generation = (lifecycle & kGenerationMask) / kGenerationIncrement,
        .pending_frames = active ? bounded_pending : 0,
        .dropped_frames = active ? dropped_frames_.load(std::memory_order_relaxed) : 0,
        .dropped_samples = active ? dropped_samples_.load(std::memory_order_relaxed) : 0,
        .active = active,
    };
}

void PcmTap::clear_slots() noexcept {
    // Volatile stores keep privacy zeroization observable to the compiler.
    for (PcmFrame& slot : slots_) {
        slot.first_sample_sequence = 0;
        slot.generation = 0;
        volatile std::int16_t* sample = slot.samples.data();
        for (std::size_t i = 0; i < slot.samples.size(); ++i) {
            sample[i] = 0;
        }
    }
}

PcmTap& microphone_tap() noexcept {
    return g_microphone_tap;
}

} // namespace stackchan::pcm_tap
