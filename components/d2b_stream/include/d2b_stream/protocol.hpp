// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace stackchan::d2b {

inline constexpr std::size_t kEnvelopeBytes = 32;
inline constexpr std::size_t kPcmSamplesPerBlock = 256;
inline constexpr std::size_t kPcmPayloadBytes = kPcmSamplesPerBlock * sizeof(std::int16_t);
inline constexpr std::size_t kMaximumBinaryFrameSize = kEnvelopeBytes + kPcmPayloadBytes;
inline constexpr std::size_t kMaximumControlMessageSize = 2048;
inline constexpr std::uint8_t kFrameFixedRateSamples = 0x01;
inline constexpr std::uint8_t kFrameStreamEnd = 0x10;
inline constexpr std::uint8_t kFlagStreamStart = 0x01;
inline constexpr std::uint8_t kFlagStreamEnd = 0x02;
inline constexpr std::uint8_t kFlagDiscontinuity = 0x04;
inline constexpr std::uint8_t kFlagProducerOverflow = 0x08;
inline constexpr std::uint8_t kFlagOutputQueueDrop = 0x10;
inline constexpr std::uint8_t kFlagSourcePaused = 0x20;
inline constexpr std::uint8_t kFlagTimebaseReset = 0x40;

struct Envelope {
    std::uint8_t frame_type{};
    std::uint8_t flags{};
    std::uint32_t stream_id{};
    std::uint32_t sample_count{};
    std::uint64_t sequence{};
    std::uint64_t timestamp_us{};
};

enum class EnvelopeError { none, short_frame, magic, version, flags, type, count, length, overflow };
bool encode_envelope(const Envelope& envelope, std::uint8_t* output, std::size_t output_size);
std::optional<Envelope> decode_envelope(const std::uint8_t* bytes, std::size_t size,
                                        EnvelopeError* error = nullptr);
bool checked_add(std::uint64_t a, std::uint64_t b, std::uint64_t& out);
bool pcm_timestamp(std::uint64_t anchor_us, std::uint64_t sequence, std::uint64_t& out);

struct PcmBlock {
    std::uint64_t sequence{};
    std::uint64_t timestamp_us{};
    std::array<std::int16_t, kPcmSamplesPerBlock> samples{};
};
static_assert(sizeof(PcmBlock) == 528);
static_assert(sizeof(PcmBlock::samples) == kPcmPayloadBytes);

struct OutboundFrame {
    std::array<std::uint8_t, kMaximumBinaryFrameSize> bytes{};
    std::size_t size{};
    bool terminal{};
};
static_assert(kMaximumBinaryFrameSize == 544);

std::string capabilities_json();
std::string public_status_json(bool streaming, std::uint64_t uptime_us,
                               std::uint64_t producer_drop_count,
                               std::uint64_t output_drop_count,
                               std::uint64_t queued_samples,
                               std::uint32_t connected_clients);

} // namespace stackchan::d2b
