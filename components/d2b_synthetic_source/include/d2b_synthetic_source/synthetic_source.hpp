// SPDX-License-Identifier: BSL-1.0
#pragma once
#include <d2b_stream/source.hpp>
namespace stackchan::d2b::synthetic {
class SyntheticSource final : public Source {
public:
    bool start() override;
    bool next(PcmBlock& block, Clock& clock) override;
    void stop() override { running_ = false; }
    std::uint64_t anchor_us() const { return anchor_; }
private:
    bool running_{};
    bool anchored_{};
    std::uint64_t sequence_{};
    std::uint64_t anchor_{};
};
} // namespace stackchan::d2b::synthetic
