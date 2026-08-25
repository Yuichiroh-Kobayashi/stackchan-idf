// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0

#include "pcm_tap_physical_probe.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/idf_additions.h>
#include <freertos/task.h>

#include <pcm_tap/pcm_tap.hpp>

namespace stackchan::app {
namespace {

constexpr const char* kTag = "s2b-probe";
constexpr const char* kTaskName = "pcm-tap-probe";
constexpr std::uint32_t kProbeStackBytes = 8192;
constexpr UBaseType_t kProbeMinStackHwmBytes = 2048;
constexpr UBaseType_t kProbePriority = tskIDLE_PRIORITY + 1;
constexpr BaseType_t kProbeCore = 0;
constexpr std::int64_t kP0DurationUs = 10'000'000;
constexpr std::int64_t kP1DurationUs = 60'000'000;
constexpr std::int64_t kP1QuietDurationUs = 10'000'000;
constexpr std::int64_t kP1SpeechDurationUs = 10'000'000;
constexpr std::int64_t kP1NormalDurationUs = 40'000'000;
constexpr std::int64_t kP2DurationUs = 30'000'000;
constexpr std::int64_t kP4DurationUs = 10'000'000;
constexpr std::int64_t kControlTimeoutUs = 5'000'000;
constexpr std::int64_t kFirstFrameTimeoutUs = 1'000'000;
constexpr TickType_t kSlowConsumerDelay = pdMS_TO_TICKS(100);
constexpr std::uint32_t kLifecycleCycles = 100;

static_assert(kP1QuietDurationUs + kP1SpeechDurationUs + kP1NormalDurationUs ==
              kP1DurationUs);

struct ControlTotals {
    std::uint32_t attach_completed{};
    std::uint32_t attach_in_flight{};
    std::uint32_t detach_completed{};
    std::uint32_t detach_in_flight{};
    std::uint32_t max_attach_retries{};
    std::uint32_t max_detach_retries{};
    std::uint32_t max_completion_latency_ms{};
};

struct AttachOutcome {
    bool completed{};
    std::uint32_t generation{};
    std::uint32_t retries{};
    std::uint32_t elapsed_ms{};
};

struct DetachOutcome {
    bool completed{};
    std::uint32_t retries{};
    std::uint32_t elapsed_ms{};
};

struct SequenceAggregate {
    std::uint64_t frames{};
    std::uint64_t first_sequence{};
    std::uint64_t last_sequence{};
    std::uint64_t gap_events{};
    std::uint64_t gap_samples{};
    bool have_frame{};
};

struct PcmAggregate {
    std::uint64_t frames{};
    std::uint64_t nonzero_samples{};
    std::uint32_t peak_min{std::numeric_limits<std::uint32_t>::max()};
    std::uint32_t peak_max{};
    double peak_sum{};
    double rms_min{std::numeric_limits<double>::infinity()};
    double rms_max{};
    double rms_sum{};
};

[[noreturn]] void fail_and_stop(const char* marker, const char* reason)
{
    ESP_LOGE(kTag, "%s reason=%s", marker, reason);
    ESP_LOGE(kTag, "S2B_PROBE_AUTOMATED_FAIL");
    vTaskDelete(nullptr);
    for (;;) {
        vTaskDelay(portMAX_DELAY);
    }
}

std::uint32_t elapsed_ms(std::int64_t start_us)
{
    // Qualification wall-clock only.
    // Not D2B first-sample timestamp authority.
    return static_cast<std::uint32_t>((esp_timer_get_time() - start_us) / 1000);
}

void require_minimum_elapsed(const char* phase,
                             std::int64_t start_us,
                             std::int64_t minimum_us)
{
    if (esp_timer_get_time() - start_us < minimum_us) {
        fail_and_stop("S2B_PROBE_DURATION_CONTRACT_FAILED", phase);
    }
}

void delay_until(std::int64_t end_us)
{
    while (esp_timer_get_time() < end_us) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void log_resource_snapshot(const char* phase)
{
    const std::size_t internal_free = heap_caps_get_free_size(MALLOC_CAP_INTERNAL);
    const std::size_t internal_largest = heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL);
    const std::size_t dma_free = heap_caps_get_free_size(MALLOC_CAP_DMA);
    const std::size_t dma_largest = heap_caps_get_largest_free_block(MALLOC_CAP_DMA);
    const std::size_t psram_free = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
    const std::size_t psram_largest = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
    const UBaseType_t probe_hwm_bytes = uxTaskGetStackHighWaterMark(nullptr);
    const TaskHandle_t mic_lip = xTaskGetHandle("mic-lip");

    ESP_LOGI(kTag,
             "RESOURCE phase=%s internal_free=%u internal_largest=%u dma_free=%u dma_largest=%u "
             "psram_free=%u psram_largest=%u probe_hwm_bytes=%u",
             phase,
             static_cast<unsigned>(internal_free),
             static_cast<unsigned>(internal_largest),
             static_cast<unsigned>(dma_free),
             static_cast<unsigned>(dma_largest),
             static_cast<unsigned>(psram_free),
             static_cast<unsigned>(psram_largest),
             static_cast<unsigned>(probe_hwm_bytes));
    if (probe_hwm_bytes < kProbeMinStackHwmBytes) {
        fail_and_stop("STACKCHAN_S2B_PROBE_STACK_MARGIN_FAILED",
                      "probe stack high-water mark below 2048 bytes");
    }
    if (mic_lip == nullptr) {
        ESP_LOGW(kTag, "MIC_LIP_HWM_NOT_AVAILABLE");
    } else {
        // ESP-IDF 5.5.4 Xtensa defines StackType_t as uint8_t, so the HWM
        // count is bytes on this target.
        ESP_LOGI(kTag, "RESOURCE phase=%s mic_lip_hwm_bytes=%u",
                 phase,
                 static_cast<unsigned>(uxTaskGetStackHighWaterMark(mic_lip)));
    }
}

AttachOutcome attach_with_retry(ControlTotals& totals)
{
    auto& tap = pcm_tap::microphone_tap();
    const std::int64_t start_us = esp_timer_get_time();
    std::uint32_t retries = 0;
    for (;;) {
        const pcm_tap::AttachResult result = tap.attach();
        if (result.result == pcm_tap::ControlResult::Completed) {
            ++totals.attach_completed;
            totals.max_attach_retries = std::max(totals.max_attach_retries, retries);
            const std::uint32_t duration_ms = elapsed_ms(start_us);
            totals.max_completion_latency_ms =
                std::max(totals.max_completion_latency_ms, duration_ms);
            return AttachOutcome{
                .completed = true,
                .generation = result.generation,
                .retries = retries,
                .elapsed_ms = duration_ms,
            };
        }
        ++retries;
        ++totals.attach_in_flight;
        if (esp_timer_get_time() - start_us >= kControlTimeoutUs) {
            return AttachOutcome{
                .completed = false,
                .generation = 0,
                .retries = retries,
                .elapsed_ms = elapsed_ms(start_us),
            };
        }
        // Required scheduler opportunity after ProducerInFlight; no busy-spin.
        vTaskDelay(1);
    }
}

DetachOutcome detach_with_retry(ControlTotals& totals)
{
    auto& tap = pcm_tap::microphone_tap();
    const std::int64_t start_us = esp_timer_get_time();
    std::uint32_t retries = 0;
    for (;;) {
        const pcm_tap::ControlResult result = tap.detach();
        if (result == pcm_tap::ControlResult::Completed) {
            ++totals.detach_completed;
            totals.max_detach_retries = std::max(totals.max_detach_retries, retries);
            const std::uint32_t duration_ms = elapsed_ms(start_us);
            totals.max_completion_latency_ms =
                std::max(totals.max_completion_latency_ms, duration_ms);
            return DetachOutcome{
                .completed = true,
                .retries = retries,
                .elapsed_ms = duration_ms,
            };
        }
        ++retries;
        ++totals.detach_in_flight;
        if (esp_timer_get_time() - start_us >= kControlTimeoutUs) {
            return DetachOutcome{
                .completed = false,
                .retries = retries,
                .elapsed_ms = elapsed_ms(start_us),
            };
        }
        // Required scheduler opportunity after ProducerInFlight; no busy-spin.
        vTaskDelay(1);
    }
}

void observe_frame(const pcm_tap::PcmFrame& frame,
                   std::uint32_t expected_generation,
                   SequenceAggregate& sequence,
                   PcmAggregate& pcm)
{
    if (frame.generation != expected_generation) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "stale generation delivery");
    }

    if (!sequence.have_frame) {
        sequence.have_frame = true;
        sequence.first_sequence = frame.first_sample_sequence;
    } else {
        const std::uint64_t expected =
            sequence.last_sequence + pcm_tap::kSamplesPerFrame;
        if (frame.first_sample_sequence < expected) {
            fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "sample sequence regression");
        }
        if (frame.first_sample_sequence > expected) {
            ++sequence.gap_events;
            sequence.gap_samples += frame.first_sample_sequence - expected;
        }
    }
    sequence.last_sequence = frame.first_sample_sequence;
    ++sequence.frames;

    std::uint32_t peak = 0;
    std::uint64_t sum_squares = 0;
    std::uint64_t nonzero = 0;
    for (const std::int16_t sample : frame.samples) {
        const std::int32_t widened = sample;
        const std::uint32_t magnitude = static_cast<std::uint32_t>(
            widened < 0 ? -widened : widened);
        peak = std::max(peak, magnitude);
        sum_squares += static_cast<std::uint64_t>(widened * widened);
        if (sample != 0) {
            ++nonzero;
        }
    }
    const double rms = std::sqrt(static_cast<double>(sum_squares) /
                                 static_cast<double>(frame.samples.size()));
    ++pcm.frames;
    pcm.nonzero_samples += nonzero;
    pcm.peak_min = std::min(pcm.peak_min, peak);
    pcm.peak_max = std::max(pcm.peak_max, peak);
    pcm.peak_sum += static_cast<double>(peak);
    pcm.rms_min = std::min(pcm.rms_min, rms);
    pcm.rms_max = std::max(pcm.rms_max, rms);
    pcm.rms_sum += rms;
}

void log_pcm_summary(const char* phase,
                     const SequenceAggregate& sequence,
                     const PcmAggregate& pcm)
{
    const double peak_mean = pcm.frames == 0 ? 0.0 : pcm.peak_sum / pcm.frames;
    const double rms_mean = pcm.frames == 0 ? 0.0 : pcm.rms_sum / pcm.frames;
    const std::uint32_t peak_min = pcm.frames == 0 ? 0 : pcm.peak_min;
    const double rms_min = pcm.frames == 0 ? 0.0 : pcm.rms_min;
    ESP_LOGI(kTag,
             "PCM phase=%s frames=%llu first_seq=%llu last_seq=%llu gap_events=%llu gap_samples=%llu "
             "nonzero_samples=%llu peak_min=%u peak_max=%u peak_mean=%.2f rms_min=%.2f rms_max=%.2f rms_mean=%.2f",
             phase,
             static_cast<unsigned long long>(sequence.frames),
             static_cast<unsigned long long>(sequence.first_sequence),
             static_cast<unsigned long long>(sequence.last_sequence),
             static_cast<unsigned long long>(sequence.gap_events),
             static_cast<unsigned long long>(sequence.gap_samples),
             static_cast<unsigned long long>(pcm.nonzero_samples),
             static_cast<unsigned>(peak_min),
             static_cast<unsigned>(pcm.peak_max),
             peak_mean,
             rms_min,
             pcm.rms_max,
             rms_mean);
}

std::uint32_t run_p1_window(const char* phase,
                            const char* operator_cue,
                            std::int64_t duration_us,
                            std::uint32_t expected_generation,
                            SequenceAggregate& total_sequence,
                            PcmAggregate& total_pcm)
{
    auto& tap = pcm_tap::microphone_tap();
    const pcm_tap::TapStats before = tap.stats();
    if (!before.active || before.generation != expected_generation) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P1 window session inactive or changed");
    }

    ESP_LOGI(kTag, "%s", operator_cue);
    const std::int64_t start_us = esp_timer_get_time();
    SequenceAggregate sequence{};
    PcmAggregate pcm{};
    while (esp_timer_get_time() < start_us + duration_us) {
        bool popped = false;
        pcm_tap::PcmFrame frame{};
        while (tap.try_pop(frame)) {
            popped = true;
            observe_frame(frame, expected_generation, sequence, pcm);
            observe_frame(frame, expected_generation, total_sequence, total_pcm);
        }
        if (!popped) {
            vTaskDelay(1);
        }
    }
    require_minimum_elapsed(phase, start_us, duration_us);

    const pcm_tap::TapStats after = tap.stats();
    if (!after.active || after.generation != expected_generation) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P1 window session ended or changed");
    }
    if (!sequence.have_frame) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P1 window observed no frames");
    }
    const std::uint32_t dropped_frames = after.dropped_frames - before.dropped_frames;
    const std::uint32_t dropped_samples = after.dropped_samples - before.dropped_samples;
    const std::uint32_t duration_ms = elapsed_ms(start_us);
    const double peak_mean = pcm.frames == 0 ? 0.0 : pcm.peak_sum / pcm.frames;
    const double rms_mean = pcm.frames == 0 ? 0.0 : pcm.rms_sum / pcm.frames;
    const std::uint32_t peak_min = pcm.frames == 0 ? 0 : pcm.peak_min;
    const double rms_min = pcm.frames == 0 ? 0.0 : pcm.rms_min;

    ESP_LOGI(kTag,
             "P1_WINDOW phase=%s elapsed_ms=%u frames_consumed=%llu samples_observed=%llu "
             "first_seq=%llu last_seq=%llu sequence_regressions=0 sequence_gap_count=%llu "
             "gap_samples=%llu tap_dropped_frames_delta=%u tap_dropped_samples_delta=%u "
             "tap_dropped_frames_total=%u tap_dropped_samples_total=%u nonzero_samples=%llu "
             "peak_abs_min=%u peak_abs_max=%u peak_abs_mean=%.2f "
             "rms_min=%.2f rms_max=%.2f rms_mean=%.2f",
             phase,
             static_cast<unsigned>(duration_ms),
             static_cast<unsigned long long>(sequence.frames),
             static_cast<unsigned long long>(sequence.frames * pcm_tap::kSamplesPerFrame),
             static_cast<unsigned long long>(sequence.first_sequence),
             static_cast<unsigned long long>(sequence.last_sequence),
             static_cast<unsigned long long>(sequence.gap_events),
             static_cast<unsigned long long>(sequence.gap_samples),
             static_cast<unsigned>(dropped_frames),
             static_cast<unsigned>(dropped_samples),
             static_cast<unsigned>(after.dropped_frames),
             static_cast<unsigned>(after.dropped_samples),
             static_cast<unsigned long long>(pcm.nonzero_samples),
             static_cast<unsigned>(peak_min),
             static_cast<unsigned>(pcm.peak_max),
             peak_mean,
             rms_min,
             pcm.rms_max,
             rms_mean);
    return duration_ms;
}

void run_probe(void*)
{
    auto& tap = pcm_tap::microphone_tap();
    ControlTotals totals{};

    ESP_LOGI(kTag,
             "S2B_PROBE_START task=%s core=%d priority=%u stack_bytes=%u hwm_unit=bytes",
             kTaskName,
             static_cast<int>(kProbeCore),
             static_cast<unsigned>(kProbePriority),
             static_cast<unsigned>(kProbeStackBytes));

    const pcm_tap::TapStats p0_initial = tap.stats();
    if (p0_initial.active || p0_initial.pending_frames != 0) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P0 tap not inactive");
    }
    if (xTaskGetHandle("mic-lip") == nullptr) {
        fail_and_stop("STACKCHAN_S2B_RESOURCE_FAILED", "mic-lip task not found");
    }
    ESP_LOGI(kTag, "PHASE P0 START duration_s=10 tap=inactive operator=quiet_then_short_speech");
    const std::int64_t p0_start = esp_timer_get_time();
    delay_until(p0_start + kP0DurationUs);
    require_minimum_elapsed("P0", p0_start, kP0DurationUs);
    const std::uint32_t p0_elapsed_ms = elapsed_ms(p0_start);
    const pcm_tap::TapStats p0_final = tap.stats();
    if (p0_final.active || p0_final.pending_frames != 0) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P0 inactive state changed");
    }
    log_resource_snapshot("P0");
    ESP_LOGI(kTag,
             "PHASE P0 PASS elapsed_ms=%u generation=%u active=%d pending=%u drops_frames=%u drops_samples=%u mic_lip_exists=1",
             static_cast<unsigned>(p0_elapsed_ms),
             static_cast<unsigned>(p0_final.generation),
             p0_final.active ? 1 : 0,
             static_cast<unsigned>(p0_final.pending_frames),
             static_cast<unsigned>(p0_final.dropped_frames),
             static_cast<unsigned>(p0_final.dropped_samples));

    const AttachOutcome p1_attach = attach_with_retry(totals);
    if (!p1_attach.completed) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P1 attach timeout");
    }
    const pcm_tap::TapStats p1_attached_stats = tap.stats();
    if (!p1_attached_stats.active || p1_attached_stats.generation != p1_attach.generation) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P1 attach completed without active session");
    }
    ESP_LOGI(kTag,
             "PHASE P1 ATTACHED generation=%u attach_retries=%u attach_elapsed_ms=%u active=1",
             static_cast<unsigned>(p1_attach.generation),
             static_cast<unsigned>(p1_attach.retries),
             static_cast<unsigned>(p1_attach.elapsed_ms));
    const std::int64_t p1_active_start = esp_timer_get_time();
    ESP_LOGI(kTag, "PHASE P1 START active_duration_s=60 consumer=fast windows=Q10_S10_N40");
    SequenceAggregate p1_sequence{};
    PcmAggregate p1_pcm{};
    const std::uint32_t p1q_elapsed_ms = run_p1_window(
        "P1-Q",
        "S2B_OPERATOR P1-Q START: keep quiet for 10 s",
        kP1QuietDurationUs,
        p1_attach.generation,
        p1_sequence,
        p1_pcm);
    const std::uint32_t p1s_elapsed_ms = run_p1_window(
        "P1-S",
        "S2B_OPERATOR P1-S START: speak normally for 10 s",
        kP1SpeechDurationUs,
        p1_attach.generation,
        p1_sequence,
        p1_pcm);
    const std::uint32_t p1n_elapsed_ms = run_p1_window(
        "P1-N",
        "S2B_OPERATOR P1-N START: normal use for 40 s",
        kP1NormalDurationUs,
        p1_attach.generation,
        p1_sequence,
        p1_pcm);
    require_minimum_elapsed("P1-total-active", p1_active_start, kP1DurationUs);
    const std::uint32_t p1_active_elapsed_ms = elapsed_ms(p1_active_start);
    const pcm_tap::TapStats p1_stats = tap.stats();
    log_pcm_summary("P1", p1_sequence, p1_pcm);
    log_resource_snapshot("P1");
    if (!p1_sequence.have_frame || p1_pcm.nonzero_samples == 0) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P1 real PCM absent or all-zero");
    }
    if (p1_sequence.first_sequence != 0) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P1 first sequence was not zero");
    }
    if (p1_sequence.gap_events != 0 && p1_stats.dropped_frames == 0) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P1 sequence gap without tap drop");
    }
    ESP_LOGI(kTag,
             "PHASE P1 PASS elapsed_ms=%u generation=%u attach_retries=%u attach_elapsed_ms=%u active=%d pending=%u dropped_frames=%u dropped_samples=%u",
             static_cast<unsigned>(p1_active_elapsed_ms),
             static_cast<unsigned>(p1_attach.generation),
             static_cast<unsigned>(p1_attach.retries),
             static_cast<unsigned>(p1_attach.elapsed_ms),
             p1_stats.active ? 1 : 0,
             static_cast<unsigned>(p1_stats.pending_frames),
             static_cast<unsigned>(p1_stats.dropped_frames),
             static_cast<unsigned>(p1_stats.dropped_samples));

    // Remove any final fast-phase backlog before deliberately slowing down.
    pcm_tap::PcmFrame discarded{};
    while (tap.try_pop(discarded)) {
    }
    const pcm_tap::TapStats p2_before = tap.stats();

    ESP_LOGI(kTag,
             "PHASE P2 START duration_s=30 consumer_delay_ms=100 ring_capacity_frames=%u operator=normal_speech",
             static_cast<unsigned>(pcm_tap::kCapacityFrames));
    const std::int64_t p2_start = esp_timer_get_time();
    SequenceAggregate p2_sequence{};
    PcmAggregate p2_pcm{};
    while (esp_timer_get_time() < p2_start + kP2DurationUs) {
        vTaskDelay(kSlowConsumerDelay);
        pcm_tap::PcmFrame frame{};
        if (tap.try_pop(frame)) {
            observe_frame(frame, p1_attach.generation, p2_sequence, p2_pcm);
        }
        if (tap.stats().pending_frames > pcm_tap::kCapacityFrames) {
            fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "ring pending exceeds capacity");
        }
    }
    require_minimum_elapsed("P2", p2_start, kP2DurationUs);
    const std::uint32_t p2_elapsed_ms = elapsed_ms(p2_start);
    const pcm_tap::TapStats p2_stats = tap.stats();
    const std::uint32_t p2_dropped_frames =
        p2_stats.dropped_frames - p2_before.dropped_frames;
    const std::uint32_t p2_dropped_samples =
        p2_stats.dropped_samples - p2_before.dropped_samples;
    log_pcm_summary("P2", p2_sequence, p2_pcm);
    log_resource_snapshot("P2");
    if (p2_dropped_frames == 0 || p2_dropped_samples == 0) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P2 deliberate overflow not observed");
    }
    if (p2_dropped_samples != p2_dropped_frames * pcm_tap::kSamplesPerFrame) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P2 drop sample accounting mismatch");
    }
    if (p2_sequence.gap_events == 0 || p2_sequence.gap_samples == 0) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P2 positive sequence gap not observed");
    }
    if (p2_sequence.gap_samples % pcm_tap::kSamplesPerFrame != 0 ||
        p2_sequence.gap_samples > p2_dropped_samples) {
        fail_and_stop("STACKCHAN_S2B_PHYSICAL_RUNTIME_FAILED", "P2 sequence gap accounting mismatch");
    }
    ESP_LOGI(kTag,
             "PHASE P2 PASS elapsed_ms=%u generation=%u active=%d pending=%u dropped_frames_delta=%u "
             "dropped_samples_delta=%u dropped_frames_total=%u dropped_samples_total=%u gap_events=%llu gap_samples=%llu",
             static_cast<unsigned>(p2_elapsed_ms),
             static_cast<unsigned>(p1_attach.generation),
             p2_stats.active ? 1 : 0,
             static_cast<unsigned>(p2_stats.pending_frames),
             static_cast<unsigned>(p2_dropped_frames),
             static_cast<unsigned>(p2_dropped_samples),
             static_cast<unsigned>(p2_stats.dropped_frames),
             static_cast<unsigned>(p2_stats.dropped_samples),
             static_cast<unsigned long long>(p2_sequence.gap_events),
             static_cast<unsigned long long>(p2_sequence.gap_samples));

    const std::int64_t p3_start = esp_timer_get_time();
    ESP_LOGI(kTag, "PHASE P3 START cycles=%u", static_cast<unsigned>(kLifecycleCycles));
    std::uint32_t previous_generation = p1_attach.generation;
    for (std::uint32_t cycle = 0; cycle < kLifecycleCycles; ++cycle) {
        const DetachOutcome detached = detach_with_retry(totals);
        if (!detached.completed) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 detach timeout");
        }
        const pcm_tap::TapStats detached_stats = tap.stats();
        pcm_tap::PcmFrame stale{};
        if (detached_stats.active || detached_stats.pending_frames != 0 || tap.try_pop(stale)) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 detached state invalid");
        }

        const AttachOutcome attached = attach_with_retry(totals);
        if (!attached.completed) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 attach timeout");
        }
        if (attached.generation == previous_generation) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 generation did not change");
        }
        previous_generation = attached.generation;

        const std::int64_t frame_deadline = esp_timer_get_time() + kFirstFrameTimeoutUs;
        bool first_frame_seen = false;
        while (esp_timer_get_time() < frame_deadline) {
            pcm_tap::PcmFrame first{};
            if (tap.try_pop(first)) {
                if (first.generation != attached.generation) {
                    fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 stale generation frame");
                }
                if (first.first_sample_sequence != 0) {
                    fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 first sequence was not zero");
                }
                first_frame_seen = true;
                break;
            }
            vTaskDelay(1);
        }
        if (!first_frame_seen) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P3 first frame timeout");
        }
    }
    ESP_LOGI(kTag,
             "PHASE P3 PASS elapsed_ms=%u cycles=%u failed_cycles=0 final_generation=%u stale_frames=0 "
             "max_detach_retries=%u max_attach_retries=%u max_completion_latency_ms=%u",
             elapsed_ms(p3_start),
             static_cast<unsigned>(kLifecycleCycles),
             static_cast<unsigned>(previous_generation),
             static_cast<unsigned>(totals.max_detach_retries),
             static_cast<unsigned>(totals.max_attach_retries),
             static_cast<unsigned>(totals.max_completion_latency_ms));

    const DetachOutcome final_detach = detach_with_retry(totals);
    if (!final_detach.completed) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P4 final detach timeout");
    }
    const pcm_tap::TapStats p4_initial = tap.stats();
    pcm_tap::PcmFrame p4_stale{};
    if (p4_initial.active || p4_initial.pending_frames != 0 || tap.try_pop(p4_stale)) {
        fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P4 initial detached state invalid");
    }
    ESP_LOGI(kTag,
             "PHASE P4 DETACHED generation=%u detach_retries=%u detach_elapsed_ms=%u active=0 pending=0 try_pop=false",
             static_cast<unsigned>(p4_initial.generation),
             static_cast<unsigned>(final_detach.retries),
             static_cast<unsigned>(final_detach.elapsed_ms));
    ESP_LOGI(kTag, "PHASE P4 START duration_s=10 final_state=detached operator=normal_speech");
    const std::int64_t p4_start = esp_timer_get_time();
    while (esp_timer_get_time() < p4_start + kP4DurationUs) {
        const pcm_tap::TapStats stats = tap.stats();
        pcm_tap::PcmFrame frame{};
        if (stats.active || stats.pending_frames != 0 || tap.try_pop(frame)) {
            fail_and_stop("STACKCHAN_S2B_LIFECYCLE_FAILED", "P4 detached privacy state changed");
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    require_minimum_elapsed("P4", p4_start, kP4DurationUs);
    const std::uint32_t p4_elapsed_ms = elapsed_ms(p4_start);
    const pcm_tap::TapStats p4_stats = tap.stats();
    log_resource_snapshot("P4");
    ESP_LOGI(kTag,
             "PHASE P4 PASS elapsed_ms=%u generation=%u active=%d pending=%u try_pop=false new_publication=false final_detach_retries=%u",
             static_cast<unsigned>(p4_elapsed_ms),
             static_cast<unsigned>(p4_stats.generation),
             p4_stats.active ? 1 : 0,
             static_cast<unsigned>(p4_stats.pending_frames),
             static_cast<unsigned>(final_detach.retries));
    ESP_LOGI(kTag,
             "CONTROL_SUMMARY attach_completed=%u attach_producer_in_flight=%u detach_completed=%u "
             "detach_producer_in_flight=%u max_attach_retries=%u max_detach_retries=%u max_completion_latency_ms=%u",
             static_cast<unsigned>(totals.attach_completed),
             static_cast<unsigned>(totals.attach_in_flight),
             static_cast<unsigned>(totals.detach_completed),
             static_cast<unsigned>(totals.detach_in_flight),
             static_cast<unsigned>(totals.max_attach_retries),
             static_cast<unsigned>(totals.max_detach_retries),
             static_cast<unsigned>(totals.max_completion_latency_ms));
    ESP_LOGI(kTag,
             "DURATION_SUMMARY P0_elapsed_ms=%u P1Q_elapsed_ms=%u P1S_elapsed_ms=%u "
             "P1N_elapsed_ms=%u P1_total_active_elapsed_ms=%u P2_elapsed_ms=%u P4_elapsed_ms=%u",
             static_cast<unsigned>(p0_elapsed_ms),
             static_cast<unsigned>(p1q_elapsed_ms),
             static_cast<unsigned>(p1s_elapsed_ms),
             static_cast<unsigned>(p1n_elapsed_ms),
             static_cast<unsigned>(p1_active_elapsed_ms),
             static_cast<unsigned>(p2_elapsed_ms),
             static_cast<unsigned>(p4_elapsed_ms));
    ESP_LOGI(kTag, "S2B_PROBE_P0_P4_AUTOMATED_PASS");
    vTaskDelete(nullptr);
}

} // namespace

void start_pcm_tap_physical_probe(bool mic_lip_mode)
{
    if (!mic_lip_mode) {
        ESP_LOGI(kTag, "S2B_PROBE_NOT_APPLICABLE");
        return;
    }

    const BaseType_t result = xTaskCreatePinnedToCore(
        run_probe,
        kTaskName,
        kProbeStackBytes,
        nullptr,
        kProbePriority,
        nullptr,
        kProbeCore);
    if (result != pdPASS) {
        ESP_LOGE(kTag, "STACKCHAN_S2B_RESOURCE_FAILED reason=probe task create failed");
    }
}

} // namespace stackchan::app
