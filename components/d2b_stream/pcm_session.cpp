// SPDX-License-Identifier: BSL-1.0
#include <d2b_stream/pcm_session.hpp>

#include <limits>

namespace stackchan::d2b {
namespace {

void saturating_drop(std::uint64_t& counter)
{
    constexpr auto increment = static_cast<std::uint64_t>(kPcmSamplesPerBlock);
    counter = counter > std::numeric_limits<std::uint64_t>::max() - increment
                  ? std::numeric_limits<std::uint64_t>::max()
                  : counter + increment;
}

} // namespace

void AcquisitionQueue::push(PcmBlock block)
{
    if (size_ == queue_.size()) {
        head_ = (head_ + 1) % queue_.size();
        --size_;
        saturating_drop(dropped_);
    }
    queue_[(head_ + size_) % queue_.size()] = block;
    ++size_;
}

std::optional<PcmBlock> AcquisitionQueue::pop()
{
    if (size_ == 0) return std::nullopt;
    const auto result = queue_[head_];
    head_ = (head_ + 1) % queue_.size();
    --size_;
    return result;
}

bool OutputQueue::push(const OutboundFrame& frame)
{
    if (size_ == queue_.size()) {
        if (!frame.terminal) saturating_drop(dropped_);
        return false;
    }
    queue_[(head_ + size_) % queue_.size()] = frame;
    ++size_;
    return true;
}

std::optional<OutboundFrame> OutputQueue::pop()
{
    if (size_ == 0) return std::nullopt;
    const auto result = queue_[head_];
    head_ = (head_ + 1) % queue_.size();
    --size_;
    return result;
}

void PcmSession::producer_loss() { producer_loss_ = true; }
bool PcmSession::has_positive_gap(std::uint64_t sequence) const
{
    if (!first_output_accepted_) return sequence > 0;
    return !first_ && sequence > previous_end_;
}
bool PcmSession::output_loss()
{
    if (!first_output_accepted_) {
        zero_lost_ = true;
        return false;
    }
    output_loss_ = true;
    return true;
}

bool PcmSession::encode_data(const PcmBlock& block, OutboundFrame& output)
{
    if (!first_output_accepted_ && block.sequence != 0) {
        zero_lost_ = true;
        return false;
    }
    if (!first_ && block.sequence < previous_end_) return false;

    std::uint64_t next_sequence{};
    if (!checked_add(block.sequence, kPcmSamplesPerBlock, next_sequence)) return false;
    std::uint8_t flags = first_ ? kFlagStreamStart : 0;
    if (!first_ && block.sequence > previous_end_) flags |= kFlagDiscontinuity;
    if (producer_loss_ || output_loss_) {
        flags |= kFlagDiscontinuity;
        if (producer_loss_) flags |= kFlagProducerOverflow;
        if (output_loss_) flags |= kFlagOutputQueueDrop;
    }
    const Envelope envelope{kFrameFixedRateSamples, flags, stream_id_,
                            static_cast<std::uint32_t>(kPcmSamplesPerBlock),
                            block.sequence, block.timestamp_us};
    if (!encode_envelope(envelope, output.bytes.data(), output.bytes.size())) return false;
    for (std::size_t i = 0; i < block.samples.size(); ++i) {
        const auto bits = static_cast<std::uint16_t>(block.samples[i]);
        output.bytes[kEnvelopeBytes + 2 * i] = static_cast<std::uint8_t>(bits);
        output.bytes[kEnvelopeBytes + 2 * i + 1] = static_cast<std::uint8_t>(bits >> 8);
    }
    output.size = kMaximumBinaryFrameSize;
    output.terminal = false;
    first_ = false;
    previous_end_ = next_sequence;
    pending_cause_ = producer_loss_ || output_loss_;
    return true;
}

void PcmSession::commit_output_accept()
{
    first_output_accepted_ = true;
    if (!pending_cause_) return;
    producer_loss_ = false;
    output_loss_ = false;
    pending_cause_ = false;
}

bool PcmSession::encode_end(std::uint64_t next_sequence, std::uint64_t recognized_us,
                            OutboundFrame& output) const
{
    const Envelope envelope{kFrameStreamEnd, kFlagStreamEnd, stream_id_, 0,
                            next_sequence, recognized_us};
    if (!encode_envelope(envelope, output.bytes.data(), output.bytes.size())) return false;
    output.size = kEnvelopeBytes;
    output.terminal = true;
    return true;
}

bool DrainToken::schedule()
{
    if (scheduled_) return false;
    scheduled_ = true;
    return true;
}
void DrainToken::clear() { scheduled_ = false; }
void DrainToken::failed() { scheduled_ = false; ++failures_; }

} // namespace stackchan::d2b
