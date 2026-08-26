// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/protocol.hpp>

#include <cstring>
#include <limits>
#include <sstream>

namespace stackchan::d2b {
namespace {

void put32(std::uint8_t* output, std::uint32_t value)
{
    for (unsigned i = 0; i < 4; ++i) output[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
void put64(std::uint8_t* output, std::uint64_t value)
{
    for (unsigned i = 0; i < 8; ++i) output[i] = static_cast<std::uint8_t>(value >> (8 * i));
}
std::uint32_t get32(const std::uint8_t* input)
{
    std::uint32_t value = 0;
    for (int i = 3; i >= 0; --i) value = (value << 8) | input[i];
    return value;
}
std::uint64_t get64(const std::uint8_t* input)
{
    std::uint64_t value = 0;
    for (int i = 7; i >= 0; --i) value = (value << 8) | input[i];
    return value;
}

bool known_type(std::uint8_t type)
{
    return type == kFrameFixedRateSamples || type == kFrameStreamEnd;
}

bool valid_flags(std::uint8_t type, std::uint8_t flags)
{
    if ((flags & 0x80) != 0) return false;
    if (type == kFrameStreamEnd) return flags == kFlagStreamEnd;
    if (type != kFrameFixedRateSamples || (flags & kFlagStreamEnd) != 0) return false;
    constexpr std::uint8_t causes = kFlagProducerOverflow | kFlagOutputQueueDrop |
                                    kFlagSourcePaused | kFlagTimebaseReset;
    if ((flags & causes) != 0 && (flags & kFlagDiscontinuity) == 0) return false;
    if ((flags & kFlagTimebaseReset) != 0 && (flags & kFlagStreamStart) == 0) return false;
    return true;
}

std::uint64_t safe_json_integer(std::uint64_t value)
{
    constexpr std::uint64_t maximum = 9'007'199'254'740'991ULL;
    return value > maximum ? maximum : value;
}

} // namespace

bool checked_add(std::uint64_t left, std::uint64_t right, std::uint64_t& output)
{
    if (right > std::numeric_limits<std::uint64_t>::max() - left) return false;
    output = left + right;
    return true;
}

bool pcm_timestamp(std::uint64_t anchor_us, std::uint64_t sequence, std::uint64_t& output)
{
    constexpr std::uint64_t rate = 16'000;
    constexpr std::uint64_t micros = 1'000'000;
    const std::uint64_t whole = sequence / rate;
    const std::uint64_t remainder = sequence % rate;
    if (whole > std::numeric_limits<std::uint64_t>::max() / micros) return false;
    const std::uint64_t whole_us = whole * micros;
    const std::uint64_t remainder_us = (remainder * micros) / rate;
    std::uint64_t offset{};
    return checked_add(whole_us, remainder_us, offset) && checked_add(anchor_us, offset, output);
}

bool encode_envelope(const Envelope& envelope, std::uint8_t* output,
                     std::size_t output_size)
{
    if (!output || output_size < kEnvelopeBytes || !known_type(envelope.frame_type) ||
        !valid_flags(envelope.frame_type, envelope.flags) || envelope.stream_id == 0) return false;
    if ((envelope.frame_type == kFrameStreamEnd && envelope.sample_count != 0) ||
        (envelope.frame_type == kFrameFixedRateSamples && envelope.sample_count == 0)) return false;
    std::uint64_t last{};
    if (envelope.sample_count != 0 &&
        !checked_add(envelope.sequence, envelope.sample_count - 1, last)) return false;
    std::memcpy(output, "D2BS", 4);
    output[4] = 0;
    output[5] = 1;
    output[6] = envelope.frame_type;
    output[7] = envelope.flags;
    put32(output + 8, envelope.stream_id);
    put32(output + 12, envelope.sample_count);
    put64(output + 16, envelope.sequence);
    put64(output + 24, envelope.timestamp_us);
    return true;
}

std::optional<Envelope> decode_envelope(const std::uint8_t* bytes, std::size_t size,
                                        EnvelopeError* error)
{
    const auto fail = [error](EnvelopeError value) -> std::optional<Envelope> {
        if (error) *error = value;
        return std::nullopt;
    };
    if (!bytes || size < kEnvelopeBytes) return fail(EnvelopeError::short_frame);
    if (std::memcmp(bytes, "D2BS", 4) != 0) return fail(EnvelopeError::magic);
    if (bytes[4] != 0 || bytes[5] != 1) return fail(EnvelopeError::version);
    Envelope envelope{bytes[6], bytes[7], get32(bytes + 8), get32(bytes + 12),
                      get64(bytes + 16), get64(bytes + 24)};
    if (!known_type(envelope.frame_type)) return fail(EnvelopeError::type);
    if (!valid_flags(envelope.frame_type, envelope.flags)) return fail(EnvelopeError::flags);
    if (envelope.stream_id == 0 ||
        (envelope.frame_type == kFrameStreamEnd && envelope.sample_count != 0) ||
        (envelope.frame_type == kFrameFixedRateSamples && envelope.sample_count == 0)) {
        return fail(EnvelopeError::count);
    }
    std::size_t expected_payload = 0;
    if (envelope.frame_type == kFrameFixedRateSamples) {
        if (envelope.sample_count > std::numeric_limits<std::size_t>::max() / 2) {
            return fail(EnvelopeError::overflow);
        }
        expected_payload = static_cast<std::size_t>(envelope.sample_count) * 2;
    }
    if (size - kEnvelopeBytes != expected_payload) return fail(EnvelopeError::length);
    std::uint64_t last{};
    if (envelope.sample_count != 0 &&
        !checked_add(envelope.sequence, envelope.sample_count - 1, last)) {
        return fail(EnvelopeError::overflow);
    }
    if (error) *error = EnvelopeError::none;
    return envelope;
}

std::string capabilities_json()
{
    return R"({"protocol":"d2b-stream","version":"0.1","maximum_binary_frame_size":544,"maximum_control_message_size":2048,"maximum_active_stream_sessions":1,"maximum_control_connections":1,"persistent_capture_supported":false,"security_mode":"unauthenticated-read-only","streams":[{"id":"audio-0","label":"Audio input","profiles":[{"profile":"pcm-audio","parameter_sets":[{"sample_format":"pcm-s16le-interleaved","channel_count":1,"channel_mask":1,"sample_rate":{"numerator":16000,"denominator":1},"samples_per_frame":256}]}]}]})";
}

std::string public_status_json(bool streaming, std::uint64_t uptime_us,
                               std::uint64_t producer_drop_count,
                               std::uint64_t output_drop_count,
                               std::uint64_t queued_samples,
                               std::uint32_t connected_clients)
{
    std::ostringstream output;
    output << "{\"protocol\":\"d2b-stream\",\"version\":\"0.1\",\"state\":\""
           << (streaming ? "streaming" : "idle") << "\",\"uptime_us\":"
           << safe_json_integer(uptime_us) << ",\"producer_drop_count\":"
           << safe_json_integer(producer_drop_count) << ",\"output_queue_drop_count\":"
           << safe_json_integer(output_drop_count) << ",\"queued_sample_count\":"
           << safe_json_integer(queued_samples) << ",\"connected_client_count\":"
           << safe_json_integer(connected_clients) << '}';
    return output.str();
}

} // namespace stackchan::d2b
