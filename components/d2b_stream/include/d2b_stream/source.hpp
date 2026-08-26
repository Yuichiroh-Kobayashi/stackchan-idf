// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <cstdint>
#include <d2b_stream/protocol.hpp>
namespace stackchan::d2b {
struct Clock { virtual ~Clock() = default; virtual std::uint64_t now_us() = 0; };
class Source {
public:
    virtual ~Source() = default;
    // `start` arms only. The producer calls `next` after stream_started was
    // sent; that call captures the sole epoch immediately before sequence 0.
    virtual bool start() = 0;
    virtual bool next(PcmBlock& block, Clock& clock) = 0;
    virtual void stop() = 0;
};
} // namespace stackchan::d2b
