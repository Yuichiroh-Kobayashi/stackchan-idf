// SPDX-License-Identifier: BSL-1.0
#include <d2b_synthetic_source/synthetic_source.hpp>
namespace stackchan::d2b::synthetic {
bool SyntheticSource::start()
{
    sequence_ = 0;
    anchored_ = false;
    running_ = true;
    return true;
}

bool SyntheticSource::next(PcmBlock& b, Clock& clock)
{
    if (!running_) return false;
    // This is the only clock read in the source lifecycle. It occurs on the
    // producer side, immediately before the first block is materialized.
    if (!anchored_) {
        anchor_ = clock.now_us();
        anchored_ = true;
    }
    std::uint64_t timestamp{};
    if (!pcm_timestamp(anchor_, sequence_, timestamp)) {
        running_ = false;
        return false;
    }
    b.sequence = sequence_;
    b.timestamp_us = timestamp;
    const auto phase = static_cast<std::uint16_t>(sequence_ & 0xffffU);
    for (std::size_t i = 0; i < kPcmSamplesPerBlock; ++i) {
        b.samples[i] = static_cast<std::int16_t>(
            static_cast<std::int32_t>(static_cast<std::uint16_t>(phase + i)) - 32768);
    }
    std::uint64_t next_sequence{};
    if (!checked_add(sequence_, kPcmSamplesPerBlock, next_sequence)) {
        running_ = false;
        return false;
    }
    sequence_ = next_sequence;
    return true;
}
} // namespace stackchan::d2b::synthetic
