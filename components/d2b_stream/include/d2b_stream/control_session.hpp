// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace stackchan::d2b {

enum class State { connected, ready, streaming, closed };
enum class ControlError {
    none, invalid_message, frame_too_large, invalid_state, unauthorized,
    unsupported_version, unsupported_profile, unsupported_parameters,
    unknown_stream, busy,
};
struct ControlResult {
    ControlError error{ControlError::none};
    std::string reply;
    bool start{};
    bool stop{};
};

class StreamIdAllocator {
public:
    explicit StreamIdAllocator(std::uint64_t next = 1) : next_(next) {}
    std::optional<std::uint32_t> allocate();
private:
    std::uint64_t next_;
};

class FragmentAssembler {
public:
    enum class Opcode : std::uint8_t { text, continuation, binary, other };
    enum class Error : std::uint8_t { none, invalid_opcode, too_large };

    bool append(Opcode opcode, std::string_view chunk, bool final,
                std::string_view& complete);
    void reset();
    Error last_error() const { return last_error_; }

private:
    std::array<char, 2049> storage_{};
    std::size_t used_{};
    bool active_{};
    Error last_error_{Error::none};
};

class ControlSession {
public:
    ControlResult receive(std::string_view json, bool binary = false);
    void close();
    State state() const { return state_; }
    std::uint32_t stream_id() const { return stream_id_; }
    void assign_stream(std::uint32_t id);
    void finish_stop();

private:
    State state_{State::connected};
    std::uint32_t stream_id_{};
    bool stop_pending_{};
};

const char* control_error_code(ControlError error);

} // namespace stackchan::d2b
