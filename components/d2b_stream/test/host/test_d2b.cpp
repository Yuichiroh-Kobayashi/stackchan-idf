// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/control_session.hpp>
#include <d2b_stream/pcm_session.hpp>
#include <d2b_stream/sse_exclusion.hpp>
#include <d2b_stream/transport_lifecycle.hpp>
#include <d2b_synthetic_source/synthetic_source.hpp>

#include <array>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <limits>
#include <string>

using namespace stackchan::d2b;

namespace {

[[noreturn]] void fail(const char* expression, int line)
{
    std::cerr << "CHECK failed at line " << line << ": " << expression << '\n';
    std::abort();
}
#define CHECK(expression) do { if (!(expression)) fail(#expression, __LINE__); } while (false)

constexpr std::string_view kHello =
    R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"]})";
constexpr std::string_view kStart =
    R"({"type":"start_stream","stream":"audio-0","profile":"pcm-audio","parameters":{"sample_format":"pcm-s16le-interleaved","channel_count":1,"channel_mask":1,"sample_rate":{"numerator":16000,"denominator":1},"samples_per_frame":256}})";

struct TestClock final : Clock {
    unsigned reads{};
    std::uint64_t value{2'000'000};
    std::uint64_t now_us() override { ++reads; return value; }
};

PcmBlock block(std::uint64_t sequence)
{
    PcmBlock result{};
    result.sequence = sequence;
    CHECK(pcm_timestamp(2'000'000, sequence, result.timestamp_us));
    for (std::size_t i = 0; i < result.samples.size(); ++i) {
        const auto phase = static_cast<std::uint16_t>((sequence + i) & 0xffffU);
        result.samples[i] = static_cast<std::int16_t>(static_cast<std::int32_t>(phase) - 32768);
    }
    return result;
}

OutboundFrame official_frame()
{
    PcmSession session(21, 0);
    OutboundFrame frame{};
    CHECK(session.encode_data(block(0), frame));
    return frame;
}

void ready(ControlSession& session)
{
    CHECK(session.receive(kHello).error == ControlError::none);
}

void test_01_exact_official_pcm_vector()
{
    // Exact byte comparison against pcm_first_frame in the pinned D2B oracle's
    // test-vectors/pcm-audio-frames.json (stream 21, anchor 2,000,000 us).
    const auto frame = official_frame();
    CHECK(frame.size == 544);
    constexpr std::array<std::uint8_t, 32> header{
        0x44, 0x32, 0x42, 0x53, 0x00, 0x01, 0x01, 0x01,
        0x15, 0x00, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x80, 0x84, 0x1e, 0x00, 0x00, 0x00, 0x00, 0x00,
    };
    CHECK(std::memcmp(frame.bytes.data(), header.data(), header.size()) == 0);
    for (std::size_t i = 0; i < 256; ++i) {
        CHECK(frame.bytes[32 + 2 * i] == static_cast<std::uint8_t>(i));
        CHECK(frame.bytes[33 + 2 * i] == 0x80);
    }
}

void test_02_envelope_negative_cases()
{
    const auto good = official_frame();
    EnvelopeError error{};
    CHECK(!decode_envelope(nullptr, 32, &error) && error == EnvelopeError::short_frame);
    CHECK(!decode_envelope(good.bytes.data(), 31, &error) && error == EnvelopeError::short_frame);

    auto bytes = good.bytes;
    bytes[0] ^= 1;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::magic);
    bytes = good.bytes;
    bytes[5] = 2;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::version);
    bytes = good.bytes;
    bytes[6] = 3;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::type);
    bytes = good.bytes;
    bytes[7] = 0x80;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::flags);
    bytes = good.bytes;
    bytes[7] = kFlagProducerOverflow;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::flags);
    bytes = good.bytes;
    bytes[7] = kFlagDiscontinuity | kFlagTimebaseReset;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::flags);
    bytes = good.bytes;
    bytes[8] = 0;
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::count);
    CHECK(!decode_envelope(good.bytes.data(), good.size - 1, &error) && error == EnvelopeError::length);

    bytes = good.bytes;
    std::memset(bytes.data() + 16, 0xff, 8);
    CHECK(!decode_envelope(bytes.data(), good.size, &error) && error == EnvelopeError::overflow);
    Envelope invalid{kFrameFixedRateSamples, kFlagStreamStart, 1, 2, UINT64_MAX, 0};
    CHECK(!encode_envelope(invalid, bytes.data(), bytes.size()));
}

void test_03_strict_json_and_ranges()
{
    ControlSession duplicate;
    CHECK(duplicate.receive(
              R"({"type":"hello","\u0074ype":"hello","protocol":"d2b-stream","versions":["0.1"]})")
              .error == ControlError::invalid_message);
    ControlSession trailing;
    CHECK(trailing.receive(std::string{kHello} + " null").error == ControlError::invalid_message);
    ControlSession nonfinite;
    CHECK(nonfinite.receive(R"({"type":"ping","correlation":NaN})").error ==
          ControlError::invalid_message);
    ControlSession infinity;
    CHECK(infinity.receive(R"({"type":"ping","correlation":-Infinity})").error ==
          ControlError::invalid_message);
    ControlSession nested_duplicate;
    CHECK(nested_duplicate.receive(
              R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","scheme":"pairing-token","token":"x"}})")
              .error == ControlError::invalid_message);
    ControlSession malformed_utf8;
    std::string bad = R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"client_name":")";
    bad.push_back(static_cast<char>(0xc0));
    bad += R"("})";
    CHECK(malformed_utf8.receive(bad).error == ControlError::invalid_message);

    ControlSession fractional;
    ready(fractional);
    std::string request{kStart};
    const auto count = request.find("\"channel_count\":1");
    CHECK(count != std::string::npos);
    request.replace(count, std::strlen("\"channel_count\":1"), "\"channel_count\":1.0");
    CHECK(fractional.receive(request).error == ControlError::invalid_message);

    ControlSession overflow;
    ready(overflow);
    request = std::string{kStart};
    const auto mask = request.find("\"channel_mask\":1");
    request.replace(mask, std::strlen("\"channel_mask\":1"), "\"channel_mask\":4294967296");
    CHECK(overflow.receive(request).error == ControlError::invalid_message);

    ControlSession extra_parameter;
    ready(extra_parameter);
    request = std::string{kStart};
    const auto samples = request.find("\"samples_per_frame\":256");
    const auto end_parameters = samples == std::string::npos
                                    ? std::string::npos
                                    : samples + std::strlen("\"samples_per_frame\":256");
    CHECK(end_parameters != std::string::npos);
    request.insert(end_parameters, ",\"extra\":0");
    CHECK(extra_parameter.receive(request).error == ControlError::unsupported_parameters);

    ControlSession oversized;
    CHECK(oversized.receive(std::string(2049, ' ')).error == ControlError::frame_too_large);

    ControlSession authentication;
    CHECK(authentication.receive(
              R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","token":"secret"}})")
              .error == ControlError::unauthorized);
    CHECK(authentication.state() == State::closed);

    for (const auto malformed : {
             R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{}})",
             R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","token":"x","extra":true}})",
             R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"other","token":"x"}})",
             R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","token":""}})"}) {
        ControlSession invalid_authentication;
        CHECK(invalid_authentication.receive(malformed).error ==
              ControlError::invalid_message);
        CHECK(invalid_authentication.state() == State::connected);
    }
    ControlSession oversized_authentication;
    const std::string oversized_token(257, 'x');
    CHECK(oversized_authentication.receive(
              std::string{R"({"type":"hello","protocol":"d2b-stream","versions":["0.1"],"authentication":{"scheme":"pairing-token","token":")"} +
              oversized_token + R"("}})")
              .error == ControlError::invalid_message);
}

void test_04_control_states_and_errors()
{
    ControlSession session;
    CHECK(session.receive(R"({"type":"ping","correlation":"x"})").error ==
          ControlError::invalid_state);
    const auto hello = session.receive(kHello);
    CHECK(hello.error == ControlError::none);
    CHECK(hello.reply ==
          R"({"type":"welcome","protocol":"d2b-stream","version":"0.1","max_control_message_size":2048,"max_binary_frame_size":544,"session_state":"ready"})");
    CHECK(session.receive(kHello).error == ControlError::invalid_state);
    CHECK(session.receive(R"({"type":"ping","correlation":"a\"b"})").reply ==
          R"({"type":"pong","correlation":"a\"b"})");
    CHECK(session.receive(R"({"type":"stop_stream"})").error == ControlError::invalid_state);
    ControlSession unsupported_version;
    CHECK(unsupported_version.receive(
              R"({"type":"hello","protocol":"d2b-stream","versions":["0.2"]})")
              .error == ControlError::unsupported_version);
    CHECK(session.receive(kStart).start);
    session.assign_stream(77);
    CHECK(session.receive(kStart).error == ControlError::invalid_state);
    CHECK(session.receive(R"({"type":"stop_stream","stream_id":78})").error ==
          ControlError::unknown_stream);
    CHECK(session.receive(R"({"type":"stop_stream","stream_id":77,"reason":"done"})").stop);
    CHECK(session.receive(R"({"type":"stop_stream","stream_id":77})").error ==
          ControlError::invalid_state);
    session.finish_stop();
    CHECK(session.state() == State::ready);
}

void test_05_stream_id_allocation_and_exhaustion()
{
    StreamIdAllocator allocator;
    CHECK(*allocator.allocate() == 1);
    CHECK(*allocator.allocate() == 2);
    StreamIdAllocator last{UINT32_MAX};
    CHECK(*last.allocate() == UINT32_MAX);
    CHECK(!last.allocate());
    StreamIdAllocator invalid{0};
    CHECK(!invalid.allocate());
}

void test_06_synthetic_signed_ramp_and_wrap()
{
    TestClock clock;
    synthetic::SyntheticSource source;
    CHECK(source.start());
    PcmBlock generated{};
    CHECK(source.next(generated, clock));
    CHECK(generated.sequence == 0 && generated.samples.front() == -32768 &&
          generated.samples.back() == -32513);
    for (unsigned i = 0; i < 255; ++i) CHECK(source.next(generated, clock));
    CHECK(source.next(generated, clock));
    CHECK(generated.sequence == 65'536 && generated.samples.front() == -32768);
}

void test_07_one_anchor_and_no_later_clock_reads()
{
    TestClock clock;
    synthetic::SyntheticSource source;
    CHECK(source.start() && clock.reads == 0);
    PcmBlock generated{};
    CHECK(source.next(generated, clock) && clock.reads == 1);
    CHECK(source.next(generated, clock) && clock.reads == 1);
    CHECK(generated.timestamp_us == 2'016'000);
}

void test_08_checked_16k_timing()
{
    std::uint64_t timestamp{};
    CHECK(pcm_timestamp(1, 256, timestamp) && timestamp == 16'001);
    CHECK(pcm_timestamp(2'000'000, 65'536, timestamp) && timestamp == 6'096'000);
    CHECK(!pcm_timestamp(UINT64_MAX, 1, timestamp));
    std::uint64_t sum{};
    CHECK(!checked_add(UINT64_MAX, 1, sum));
}

void test_09_acquisition_drops_oldest()
{
    AcquisitionQueue queue;
    for (unsigned i = 0; i < 5; ++i) queue.push(block(i * 256));
    CHECK(queue.size() == 4 && queue.dropped_samples() == 256);
    CHECK(queue.pop()->sequence == 256);
    CHECK(queue.pop()->sequence == 512);
}

void test_10_output_drops_new_data()
{
    OutputQueue queue;
    OutboundFrame data{};
    CHECK(queue.push(data) && queue.push(data));
    CHECK(!queue.push(data) && queue.size() == 2 && queue.dropped_samples() == 256);
    CHECK(queue.pop().has_value() && queue.pop().has_value() && !queue.pop());
}

void test_11_cause_coalescing_and_positive_gaps()
{
    PcmSession session(1, 0);
    OutboundFrame frame{};
    CHECK(session.encode_data(block(0), frame));
    session.commit_output_accept();
    CHECK(!session.has_positive_gap(256));
    CHECK(session.has_positive_gap(512));
    // A producer drop observed while a contiguous record is already in flight
    // must not annotate that record. Apply it only at the first positive gap.
    CHECK(session.encode_data(block(256), frame));
    CHECK(frame.bytes[7] == 0);
    session.commit_output_accept();
    session.producer_loss();
    CHECK(session.output_loss());
    CHECK(session.encode_data(block(768), frame));
    CHECK((frame.bytes[7] & (kFlagDiscontinuity | kFlagProducerOverflow |
                            kFlagOutputQueueDrop)) == 0x1c);
    // No commit simulates output rejection; both causes remain latched.
    CHECK(session.encode_data(block(1'024), frame));
    CHECK((frame.bytes[7] & 0x1c) == 0x1c);
    session.commit_output_accept();
    CHECK(session.encode_data(block(1'536), frame));
    CHECK(frame.bytes[7] == kFlagDiscontinuity);
}

void test_12_sequence_zero_loss_is_fail_closed()
{
    PcmSession session(1, 0);
    OutboundFrame frame{};
    CHECK(!session.encode_data(block(256), frame));
    CHECK(session.sequence_zero_lost());
    CHECK(!session.encode_data(block(512), frame));

    PcmSession output_rejected(2, 0);
    CHECK(output_rejected.encode_data(block(0), frame));
    CHECK(!output_rejected.output_loss());
    CHECK(output_rejected.sequence_zero_lost());
    CHECK(!output_rejected.encode_data(block(256), frame));
}

void test_13_stale_fd_generation_aba_rejected()
{
    TransportLifecycle lifecycle;
    CHECK(lifecycle.connect(3));
    TransportLifecycle::Token token{};
    CHECK(lifecycle.schedule(token, 0, true) && lifecycle.token_current(token));
    CHECK(lifecycle.disconnect() && !lifecycle.token_current(token));
    CHECK(lifecycle.connect(3));
    CHECK(lifecycle.generation() != token.generation && !lifecycle.token_current(token));
    DeliveryIdentity old{3, token.generation};
    CHECK(!old.matches(3, lifecycle.generation()));
}

void test_14_fragmented_text_limits()
{
    FragmentAssembler fragments;
    std::string_view complete{};
    std::string first(1024, 'a');
    std::string second(1024, 'b');
    CHECK(fragments.append(FragmentAssembler::Opcode::text, first, false, complete));
    CHECK(fragments.append(FragmentAssembler::Opcode::continuation, second, true, complete));
    CHECK(complete.size() == 2048 && complete.front() == 'a' && complete.back() == 'b');
    CHECK(fragments.append(FragmentAssembler::Opcode::text, "x", false, complete));
    std::string too_large(2048, 'y');
    CHECK(!fragments.append(FragmentAssembler::Opcode::continuation, too_large, true, complete));
    CHECK(fragments.last_error() == FragmentAssembler::Error::too_large);
    CHECK(!fragments.append(FragmentAssembler::Opcode::continuation, "x", true, complete));
    CHECK(fragments.last_error() == FragmentAssembler::Error::invalid_opcode);
    CHECK(fragments.append(FragmentAssembler::Opcode::text, "{}", true, complete));
    CHECK(fragments.append(FragmentAssembler::Opcode::text, "", true, complete));
    CHECK(complete.empty());
    CHECK(!fragments.append(FragmentAssembler::Opcode::binary, "{}", true, complete));
    CHECK(fragments.last_error() == FragmentAssembler::Error::invalid_opcode);
}

void test_15_binary_control_rejected()
{
    ControlSession session;
    CHECK(session.receive("{}", true).error == ControlError::invalid_message);
}

void test_16_abrupt_disconnect_cleanup()
{
    TransportLifecycle lifecycle;
    CHECK(lifecycle.connect(4) && lifecycle.hello_accepted() && lifecycle.stream_started(9));
    const auto generation = lifecycle.generation();
    CHECK(lifecycle.disconnect());
    CHECK(lifecycle.fd() == -1 && lifecycle.stage() == TransportLifecycle::Stage::disconnected &&
          lifecycle.stream_id() == 0 && lifecycle.generation() == generation);
}

void test_17_stream_end_precedes_stream_stopped()
{
    TransportLifecycle lifecycle;
    CHECK(lifecycle.connect(4) && lifecycle.hello_accepted() && lifecycle.stream_started(9));
    CHECK(lifecycle.request_stop(77) && lifecycle.producer_ack(256));
    CHECK(lifecycle.acquisition_drained());
    CHECK(lifecycle.stage() == TransportLifecycle::Stage::end_queued);
    CHECK(!lifecycle.stopped_enqueued());
    CHECK(lifecycle.end_send_succeeded() && lifecycle.stopped_enqueued());
    CHECK(lifecycle.stopped_send_succeeded() &&
          lifecycle.stage() == TransportLifecycle::Stage::ready);
    CHECK(lifecycle.event(5) == TransportLifecycle::Event::end_queued);
    CHECK(lifecycle.event(6) == TransportLifecycle::Event::end_sent);
    CHECK(lifecycle.event(7) == TransportLifecycle::Event::stopped_queued);
    CHECK(lifecycle.event(8) == TransportLifecycle::Event::stopped_sent);
}

void test_18_stop_uses_recognition_timestamp()
{
    TransportLifecycle lifecycle;
    CHECK(lifecycle.connect(4) && lifecycle.hello_accepted() && lifecycle.stream_started(9));
    CHECK(lifecycle.request_stop(1'234));
    CHECK(!lifecycle.request_stop(9'999));
    CHECK(lifecycle.recognition_us() == 1'234);
    CHECK(lifecycle.producer_ack(256) && lifecycle.acquisition_drained());
    PcmSession pcm(9, 0);
    OutboundFrame end{};
    CHECK(pcm.encode_end(lifecycle.next_sequence(), lifecycle.recognition_us(), end));
    CHECK(end.size == 32 && end.bytes[6] == kFrameStreamEnd && end.bytes[7] == kFlagStreamEnd);
    const auto decoded = decode_envelope(end.bytes.data(), end.size);
    CHECK(decoded && decoded->timestamp_us == 1'234 && decoded->sequence == 256);
}

void test_19_exact_capabilities()
{
    constexpr std::string_view expected =
        R"({"protocol":"d2b-stream","version":"0.1","maximum_binary_frame_size":544,"maximum_control_message_size":2048,"maximum_active_stream_sessions":1,"maximum_control_connections":1,"persistent_capture_supported":false,"security_mode":"unauthenticated-read-only","streams":[{"id":"audio-0","label":"Audio input","profiles":[{"profile":"pcm-audio","parameter_sets":[{"sample_format":"pcm-s16le-interleaved","channel_count":1,"channel_mask":1,"sample_rate":{"numerator":16000,"denominator":1},"samples_per_frame":256}]}]}]})";
    CHECK(capabilities_json() == expected);
}

void test_20_public_status_r1_closed_and_private()
{
    const auto status = public_status_json(false, 1, 2, 3, 4, 1);
    CHECK(status ==
          R"({"protocol":"d2b-stream","version":"0.1","state":"idle","uptime_us":1,"producer_drop_count":2,"output_queue_drop_count":3,"queued_sample_count":4,"connected_client_count":1})");
    for (const auto forbidden : {"stream_id", "client_name", "ip", "mac", "authentication",
                                 "token", "parameters", "sample_format", "filename"}) {
        CHECK(status.find(forbidden) == std::string::npos);
    }
    const auto clamped = public_status_json(false, UINT64_MAX, UINT64_MAX, 0, 0, 0);
    CHECK(clamped.find("9007199254740991") != std::string::npos);
}

void test_21_sse_exclusion_state_machine()
{
    SseExclusion exclusion;
    CHECK(exclusion.begin_sse());
    CHECK(exclusion.request_d2b() == SseExclusion::Admission::waiting_for_worker);
    CHECK(exclusion.state() == SseExclusion::State::worker_stopping);
    CHECK(exclusion.excluded() && !exclusion.sse_may_send());
    CHECK(exclusion.request_d2b() == SseExclusion::Admission::denied);
    CHECK(exclusion.worker_complete() && exclusion.state() == SseExclusion::State::idle);
    CHECK(exclusion.request_d2b() == SseExclusion::Admission::reserved_now);
    CHECK(exclusion.commit_d2b() && exclusion.d2b_active() && !exclusion.begin_sse());
    CHECK(exclusion.release_d2b() && exclusion.begin_sse() && exclusion.worker_complete());
    CHECK(exclusion.request_d2b() == SseExclusion::Admission::reserved_now);
    CHECK(exclusion.fail_handshake() && exclusion.state() == SseExclusion::State::idle);
}

void test_22_queue_work_retry_no_spin_or_terminal_starvation()
{
    TransportLifecycle lifecycle;
    CHECK(lifecycle.connect(4));
    TransportLifecycle::Token token{};
    CHECK(lifecycle.schedule(token, 0, true));
    CHECK(!lifecycle.schedule(token, 0, true));
    CHECK(lifecycle.queue_work_failed(token, 0));
    CHECK(!lifecycle.retry_due(1, true) && lifecycle.retry_due(2, true));
    CHECK(lifecycle.schedule(token, 2, true) && lifecycle.complete_token(token));
    CHECK(!lifecycle.retry_due(3, false));

    OutputQueue output;
    OutboundFrame data{};
    OutboundFrame terminal{};
    terminal.terminal = true;
    CHECK(output.push(data) && output.push(data));
    CHECK(!output.push(terminal));
    CHECK(output.pop().has_value());
    CHECK(output.push(terminal));
    CHECK(!output.pop()->terminal && output.pop()->terminal);
}

} // namespace

int main()
{
    const std::array tests{
        test_01_exact_official_pcm_vector, test_02_envelope_negative_cases,
        test_03_strict_json_and_ranges, test_04_control_states_and_errors,
        test_05_stream_id_allocation_and_exhaustion, test_06_synthetic_signed_ramp_and_wrap,
        test_07_one_anchor_and_no_later_clock_reads, test_08_checked_16k_timing,
        test_09_acquisition_drops_oldest, test_10_output_drops_new_data,
        test_11_cause_coalescing_and_positive_gaps, test_12_sequence_zero_loss_is_fail_closed,
        test_13_stale_fd_generation_aba_rejected, test_14_fragmented_text_limits,
        test_15_binary_control_rejected, test_16_abrupt_disconnect_cleanup,
        test_17_stream_end_precedes_stream_stopped, test_18_stop_uses_recognition_timestamp,
        test_19_exact_capabilities, test_20_public_status_r1_closed_and_private,
        test_21_sse_exclusion_state_machine,
        test_22_queue_work_retry_no_spin_or_terminal_starvation,
    };
    for (const auto test : tests) test();
    std::cout << "d2b_stream host tests passed: " << tests.size() << " cases\n";
}
