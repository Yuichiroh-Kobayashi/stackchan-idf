// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0

#include "pcm_tap/pcm_tap.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <thread>

namespace {

using stackchan::pcm_tap::kCapacityFrames;
using stackchan::pcm_tap::kSamplesPerFrame;
using stackchan::pcm_tap::AttachResult;
using stackchan::pcm_tap::ControlResult;
using stackchan::pcm_tap::PcmFrame;
using stackchan::pcm_tap::PcmTap;
using stackchan::pcm_tap::PublishResult;

using Samples = std::array<std::int16_t, kSamplesPerFrame>;

int g_tests = 0;

[[noreturn]] void fail(const char* test, const char* expression) {
    std::cerr << "FAIL " << test << ": " << expression << '\n';
    std::exit(1);
}

#define CHECK(test, expression)                                                                                        \
    do {                                                                                                               \
        if (!(expression))                                                                                             \
            fail((test), #expression);                                                                                 \
    } while (false)

Samples ramp(std::int16_t base) {
    Samples samples{};
    for (std::size_t i = 0; i < samples.size(); ++i) {
        samples[i] = static_cast<std::int16_t>(base + static_cast<std::int16_t>(i));
    }
    return samples;
}

std::uint32_t attach_completed(PcmTap& tap, const char* test) {
    const AttachResult result = tap.attach();
    CHECK(test, result.result == ControlResult::Completed);
    CHECK(test, result.generation != 0);
    return result.generation;
}

void detach_completed(PcmTap& tap, const char* test) {
    CHECK(test, tap.detach() == ControlResult::Completed);
}

// The host target uses -fno-access-control to create a deterministic private
// state seam without adding any test hook to the production API or binary.
struct PcmTapTestAccess {
    static void hold_producer_bit(PcmTap& tap) {
        const std::uint32_t previous = tap.lifecycle_.fetch_or(PcmTap::kProducerBit, std::memory_order_acq_rel);
        CHECK("hold_producer_bit", (previous & PcmTap::kActiveBit) != 0U);
        CHECK("hold_producer_bit", (previous & PcmTap::kProducerBit) == 0U);
    }

    static void complete_stale_frame(PcmTap& tap, std::uint32_t generation, const Samples& samples) {
        const std::uint32_t write = tap.write_count_.load(std::memory_order_relaxed);
        PcmFrame& slot = tap.slots_[write % kCapacityFrames];
        slot.first_sample_sequence = tap.next_sample_sequence_;
        tap.next_sample_sequence_ += kSamplesPerFrame;
        slot.generation = generation;
        slot.samples = samples;
        tap.write_count_.store(write + 1U, std::memory_order_release);
        tap.lifecycle_.fetch_and(~PcmTap::kProducerBit, std::memory_order_release);
    }

    static void release_producer_bit(PcmTap& tap) {
        tap.lifecycle_.fetch_and(~PcmTap::kProducerBit, std::memory_order_release);
    }

    static void set_counter_skew(PcmTap& tap, std::uint32_t write, std::uint32_t read) {
        tap.write_count_.store(write, std::memory_order_relaxed);
        tap.read_count_.store(read, std::memory_order_relaxed);
    }

    static bool any_retained_pcm(const PcmTap& tap) {
        for (const PcmFrame& slot : tap.slots_) {
            for (const std::int16_t sample : slot.samples) {
                if (sample != 0) return true;
            }
        }
        return false;
    }

    static bool slots_are_zeroized(const PcmTap& tap) {
        for (const PcmFrame& slot : tap.slots_) {
            if (slot.first_sample_sequence != 0 || slot.generation != 0) return false;
            for (const std::int16_t sample : slot.samples) {
                if (sample != 0) return false;
            }
        }
        return true;
    }
};

void disabled_publish() {
    constexpr const char* name = "disabled_publish";
    PcmTap tap;
    CHECK(name, tap.try_publish(ramp(1)) == PublishResult::Disabled);
    CHECK(name, !tap.stats().active);
    ++g_tests;
}

void attach_starts_generation() {
    constexpr const char* name = "attach_starts_generation";
    PcmTap tap;
    const auto generation = attach_completed(tap, name);
    CHECK(name, tap.stats().active);
    CHECK(name, tap.stats().generation == generation);
    ++g_tests;
}

void frame_round_trip_is_exact() {
    constexpr const char* name = "frame_round_trip_is_exact";
    PcmTap tap;
    const auto generation = attach_completed(tap, name);
    const Samples expected = ramp(-120);
    CHECK(name, tap.try_publish(expected) == PublishResult::Published);
    PcmFrame actual{};
    CHECK(name, tap.try_pop(actual));
    CHECK(name, actual.generation == generation);
    CHECK(name, actual.first_sample_sequence == 0);
    CHECK(name, actual.samples == expected);
    ++g_tests;
}

void sequence_advances_by_frame() {
    constexpr const char* name = "sequence_advances_by_frame";
    PcmTap tap;
    (void)attach_completed(tap, name);
    for (std::uint64_t i = 0; i < 3; ++i) {
        CHECK(name, tap.try_publish(ramp(static_cast<std::int16_t>(i))) == PublishResult::Published);
    }
    PcmFrame frame{};
    for (std::uint64_t i = 0; i < 3; ++i) {
        CHECK(name, tap.try_pop(frame));
        CHECK(name, frame.first_sample_sequence == i * kSamplesPerFrame);
    }
    ++g_tests;
}

void full_ring_is_bounded_and_counted() {
    constexpr const char* name = "full_ring_is_bounded_and_counted";
    PcmTap tap;
    (void)attach_completed(tap, name);
    for (std::size_t i = 0; i < kCapacityFrames; ++i) {
        CHECK(name, tap.try_publish(ramp(static_cast<std::int16_t>(i))) == PublishResult::Published);
    }
    for (int i = 0; i < 1000; ++i) {
        CHECK(name, tap.try_publish(ramp(20)) == PublishResult::DroppedFull);
    }
    const auto stats = tap.stats();
    CHECK(name, stats.pending_frames == kCapacityFrames);
    CHECK(name, stats.dropped_frames == 1000);
    CHECK(name, stats.dropped_samples == 1000 * kSamplesPerFrame);
    ++g_tests;
}

void sequence_advances_across_drop_gap() {
    constexpr const char* name = "sequence_advances_across_drop_gap";
    PcmTap tap;
    (void)attach_completed(tap, name);
    for (std::size_t i = 0; i < kCapacityFrames; ++i) {
        CHECK(name, tap.try_publish(ramp(static_cast<std::int16_t>(i))) == PublishResult::Published);
    }
    CHECK(name, tap.try_publish(ramp(99)) == PublishResult::DroppedFull);

    PcmFrame frame{};
    CHECK(name, tap.try_pop(frame));
    CHECK(name, tap.try_publish(ramp(100)) == PublishResult::Published);
    for (std::size_t i = 1; i < kCapacityFrames; ++i) {
        CHECK(name, tap.try_pop(frame));
    }
    CHECK(name, tap.try_pop(frame));
    CHECK(name, frame.first_sample_sequence == (kCapacityFrames + 1) * kSamplesPerFrame);
    ++g_tests;
}

void detach_disables_and_clears() {
    constexpr const char* name = "detach_disables_and_clears";
    PcmTap tap;
    (void)attach_completed(tap, name);
    CHECK(name, tap.try_publish(ramp(3)) == PublishResult::Published);
    detach_completed(tap, name);
    CHECK(name, tap.try_publish(ramp(4)) == PublishResult::Disabled);
    CHECK(name, tap.stats().pending_frames == 0);
    PcmFrame frame{};
    CHECK(name, !tap.try_pop(frame));
    ++g_tests;
}

void restart_resets_sequence_and_changes_generation() {
    constexpr const char* name = "restart_resets_sequence_and_changes_generation";
    PcmTap tap;
    const auto first_generation = attach_completed(tap, name);
    CHECK(name, tap.try_publish(ramp(1)) == PublishResult::Published);
    detach_completed(tap, name);
    const auto second_generation = attach_completed(tap, name);
    CHECK(name, second_generation != first_generation);
    CHECK(name, tap.try_publish(ramp(2)) == PublishResult::Published);
    PcmFrame frame{};
    CHECK(name, tap.try_pop(frame));
    CHECK(name, frame.generation == second_generation);
    CHECK(name, frame.first_sample_sequence == 0);
    ++g_tests;
}

void caller_storage_is_copied() {
    constexpr const char* name = "caller_storage_is_copied";
    PcmTap tap;
    (void)attach_completed(tap, name);
    Samples source = ramp(7);
    const Samples expected = source;
    CHECK(name, tap.try_publish(source) == PublishResult::Published);
    source.fill(-1);
    PcmFrame frame{};
    CHECK(name, tap.try_pop(frame));
    CHECK(name, frame.samples == expected);
    ++g_tests;
}

PublishResult publish_stack_frame(PcmTap& tap) {
    const Samples local = ramp(13);
    return tap.try_publish(local);
}

void stack_storage_is_not_aliased() {
    constexpr const char* name = "stack_storage_is_not_aliased";
    PcmTap tap;
    (void)attach_completed(tap, name);
    CHECK(name, publish_stack_frame(tap) == PublishResult::Published);
    const Samples expected = ramp(13);
    std::array<std::int16_t, 4096> overwrite{};
    overwrite.fill(-300);
    CHECK(name, overwrite.front() == -300);
    PcmFrame frame{};
    CHECK(name, tap.try_pop(frame));
    CHECK(name, frame.samples == expected);
    ++g_tests;
}

void consumer_can_disappear() {
    constexpr const char* name = "consumer_can_disappear";
    PcmTap tap;
    (void)attach_completed(tap, name);
    for (int i = 0; i < 10000; ++i) {
        (void)tap.try_publish(ramp(static_cast<std::int16_t>(i)));
    }
    CHECK(name, tap.stats().pending_frames == kCapacityFrames);
    CHECK(name, tap.stats().dropped_frames == 10000 - kCapacityFrames);
    ++g_tests;
}

void detach_pending_is_non_spinning_and_private() {
    constexpr const char* name = "detach_pending_is_non_spinning_and_private";
    PcmTap tap;
    (void)attach_completed(tap, name);
    CHECK(name, tap.try_publish(ramp(41)) == PublishResult::Published);
    CHECK(name, PcmTapTestAccess::any_retained_pcm(tap));

    PcmTapTestAccess::hold_producer_bit(tap);
    CHECK(name, tap.detach() == ControlResult::ProducerInFlight);
    CHECK(name, !tap.stats().active);
    CHECK(name, tap.stats().pending_frames == 0);
    CHECK(name, tap.try_publish(ramp(42)) == PublishResult::Disabled);
    PcmFrame hidden{};
    CHECK(name, !tap.try_pop(hidden));

    // Cleanup must not touch storage until the simulated producer quiesces.
    CHECK(name, PcmTapTestAccess::any_retained_pcm(tap));
    PcmTapTestAccess::release_producer_bit(tap);
    CHECK(name, tap.try_publish(ramp(43)) == PublishResult::Disabled);
    CHECK(name, PcmTapTestAccess::any_retained_pcm(tap));
    CHECK(name, tap.detach() == ControlResult::Completed);
    CHECK(name, PcmTapTestAccess::slots_are_zeroized(tap));
    ++g_tests;
}

void stats_clamps_lifecycle_counter_skew() {
    constexpr const char* name = "stats_clamps_lifecycle_counter_skew";
    PcmTap tap;
    (void)attach_completed(tap, name);

    // Model the transient reset ordering that a non-transactional diagnostic
    // snapshot may observe while lifecycle control owns the consumer side.
    PcmTapTestAccess::set_counter_skew(tap, 0, 1);
    CHECK(name, tap.stats().pending_frames == 0);
    CHECK(name, tap.stats().pending_frames <= kCapacityFrames);
    PcmTapTestAccess::set_counter_skew(tap, 0, 0);
    detach_completed(tap, name);
    ++g_tests;
}

void attach_pending_rejects_stale_generation() {
    constexpr const char* name = "attach_pending_rejects_stale_generation";
    PcmTap tap;
    const std::uint32_t old_generation = attach_completed(tap, name);
    PcmTapTestAccess::hold_producer_bit(tap);

    CHECK(name, tap.detach() == ControlResult::ProducerInFlight);
    const AttachResult pending = tap.attach();
    CHECK(name, pending.result == ControlResult::ProducerInFlight);
    CHECK(name, pending.generation == 0);
    CHECK(name, !tap.stats().active);

    // Model the one bounded old-generation copy that may finish after the
    // detach request. It must be cleared before a new generation activates.
    PcmTapTestAccess::complete_stale_frame(tap, old_generation, ramp(51));
    const AttachResult attached = tap.attach();
    CHECK(name, attached.result == ControlResult::Completed);
    CHECK(name, attached.generation != old_generation);
    CHECK(name, PcmTapTestAccess::slots_are_zeroized(tap));
    PcmFrame stale{};
    CHECK(name, !tap.try_pop(stale));

    CHECK(name, tap.try_publish(ramp(52)) == PublishResult::Published);
    PcmFrame current{};
    CHECK(name, tap.try_pop(current));
    CHECK(name, current.generation == attached.generation);
    CHECK(name, current.first_sample_sequence == 0);
    ++g_tests;
}

void slow_consumer_concurrency_stays_bounded() {
    constexpr const char* name = "slow_consumer_concurrency_stays_bounded";
    PcmTap tap;
    (void)attach_completed(tap, name);
    std::atomic<bool> done{false};
    std::atomic<std::uint32_t> published{0};

    std::thread producer([&] {
        for (int i = 0; i < 50000; ++i) {
            if (tap.try_publish(ramp(static_cast<std::int16_t>(i))) == PublishResult::Published) {
                published.fetch_add(1, std::memory_order_relaxed);
            }
        }
        done.store(true, std::memory_order_release);
    });

    std::uint64_t last_sequence = 0;
    bool have_sequence = false;
    std::uint32_t consumed = 0;
    PcmFrame frame{};
    while (!done.load(std::memory_order_acquire) || tap.stats().pending_frames != 0) {
        if (tap.try_pop(frame)) {
            if (have_sequence) {
                CHECK(name, frame.first_sample_sequence > last_sequence);
            }
            last_sequence = frame.first_sample_sequence;
            have_sequence = true;
            ++consumed;
            if ((consumed % 7U) == 0U) {
                std::this_thread::yield();
            }
        } else {
            std::this_thread::yield();
        }
        CHECK(name, tap.stats().pending_frames <= kCapacityFrames);
    }
    producer.join();
    CHECK(name, consumed == published.load(std::memory_order_relaxed));
    ++g_tests;
}

void lifecycle_control_with_active_publisher() {
    constexpr const char* name = "lifecycle_control_with_active_publisher";
    PcmTap tap;
    (void)attach_completed(tap, name);
    std::atomic<bool> stop{false};

    std::thread producer([&] {
        while (!stop.load(std::memory_order_acquire)) {
            (void)tap.try_publish(ramp(21));
        }
    });

    std::uint32_t previous_generation = tap.stats().generation;
    for (int i = 0; i < 1000; ++i) {
        ControlResult detach_result = ControlResult::ProducerInFlight;
        for (int attempt = 0; attempt < 10000 && detach_result == ControlResult::ProducerInFlight; ++attempt) {
            detach_result = tap.detach();
            CHECK(name, !tap.stats().active);
            CHECK(name, tap.stats().pending_frames <= kCapacityFrames);
            if (detach_result == ControlResult::ProducerInFlight) std::this_thread::yield();
        }
        CHECK(name, detach_result == ControlResult::Completed);
        CHECK(name, !tap.stats().active);
        CHECK(name, tap.stats().pending_frames == 0);
        PcmFrame stale{};
        CHECK(name, !tap.try_pop(stale));
        const auto generation = attach_completed(tap, name);
        CHECK(name, generation != previous_generation);
        previous_generation = generation;
        CHECK(name, tap.stats().pending_frames <= kCapacityFrames);
    }
    stop.store(true, std::memory_order_release);
    producer.join();
    detach_completed(tap, name);
    CHECK(name, tap.stats().pending_frames == 0);
    ++g_tests;
}

void empty_pop_is_non_mutating() {
    constexpr const char* name = "empty_pop_is_non_mutating";
    PcmTap tap;
    (void)attach_completed(tap, name);
    PcmFrame frame{.first_sample_sequence = 123};
    CHECK(name, !tap.try_pop(frame));
    CHECK(name, frame.first_sample_sequence == 123);
    ++g_tests;
}

void pending_count_tracks_consumer_progress() {
    constexpr const char* name = "pending_count_tracks_consumer_progress";
    PcmTap tap;
    (void)attach_completed(tap, name);
    CHECK(name, tap.try_publish(ramp(31)) == PublishResult::Published);
    CHECK(name, tap.try_publish(ramp(32)) == PublishResult::Published);
    CHECK(name, tap.stats().pending_frames == 2);
    PcmFrame frame{};
    CHECK(name, tap.try_pop(frame));
    CHECK(name, tap.stats().pending_frames == 1);
    CHECK(name, tap.try_pop(frame));
    CHECK(name, tap.stats().pending_frames == 0);
    ++g_tests;
}

} // namespace

int main() {
    disabled_publish();
    attach_starts_generation();
    frame_round_trip_is_exact();
    sequence_advances_by_frame();
    full_ring_is_bounded_and_counted();
    sequence_advances_across_drop_gap();
    detach_disables_and_clears();
    restart_resets_sequence_and_changes_generation();
    caller_storage_is_copied();
    stack_storage_is_not_aliased();
    consumer_can_disappear();
    detach_pending_is_non_spinning_and_private();
    attach_pending_rejects_stale_generation();
    stats_clamps_lifecycle_counter_skew();
    slow_consumer_concurrency_stays_bounded();
    lifecycle_control_with_active_publisher();
    empty_pop_is_non_mutating();
    pending_count_tracks_consumer_progress();

    std::cout << "PASS pcm_tap_host_test: " << g_tests << " synthetic tests\n";
    return 0;
}
