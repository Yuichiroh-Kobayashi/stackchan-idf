# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Per-`stream_id` continuity across a sequence of `pcm-audio` binary frames.

`frame.py` validates one frame in isolation; `gap_policy.py` validates one
frame's flags against a caller-computed sequence gap; `timing.py` validates
one frame's timestamp against the session anchor. This module is the glue
that actually walks a stream of frames, keeping the "previous frame" and
"session anchor" state a real receiver (or a real sender's self-check) would
keep, in the order docs/protocol-v0.1.md Appendix A specifies:

    Enforce the negotiated message-size limit; parse the 32-byte envelope;
    validate magic, full version, frame type, flags, stream ID, count, and
    sequence arithmetic; derive payload length; apply the negotiated
    profile equation and record checks; then validate session continuity.
"""

from __future__ import annotations

from dataclasses import dataclass
from typing import Optional

from . import gap_policy, timing
from .frame import (
    ENVELOPE_SIZE,
    PCM_REFERENCE_PARAMETERS,
    FrameError,
    PcmDataFrame,
    StreamEndFrame,
    parse_pcm_wire_frame,
)
from .timing import SessionAnchor


class SessionError(Exception):
    """A session-relative (cross-frame) protocol violation.

    Uses the same short code vocabulary as `FrameError`/`GapPolicyError`/
    `TimingError` so callers (and the oracle-vector cross-check) can treat
    "any layer rejected this frame" uniformly by `.code`.
    """

    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(detail or code)
        self.code = code


@dataclass
class _PreviousFrame:
    first_sample_sequence: int
    sample_count: int
    first_timestamp_us: int


@dataclass
class DecodedPcmFrame:
    """What `PcmStreamSession.submit_frame` returns for a data frame."""

    stream_id: int
    sequence: int
    timestamp_us: int
    sample_count: int
    payload_length: int
    first_pcm_value: int
    stream_start: bool
    stream_end: bool
    discontinuity: bool
    producer_overflow: bool
    output_queue_drop: bool
    source_paused: bool
    timebase_reset: bool
    gap_samples: int
    pcm_expected_timestamp_floor_us: Optional[int]


@dataclass
class DecodedStreamEnd:
    """What `PcmStreamSession.submit_frame` returns for a STREAM_END frame."""

    stream_id: int
    sequence: int
    timestamp_us: int
    sample_count: int = 0
    payload_length: int = 0
    stream_end: bool = True


class PcmStreamSession:
    """Tracks one `pcm-audio` stream (one `stream_id`) across many frames.

    Mirrors what a real receiver (or a sending firmware's own self-check)
    must track: the control-plane state that gates whether binary data is
    even acceptable right now, the negotiated size limit, the session
    anchor, and the previous frame's sequence/count/timestamp.

    Construct one instance per `stream_id`. A `STREAM_END` frame ends this
    session's data plane; per the required "no guessed gap" design (see
    `gap_policy.py`), there is no method on this class that resumes the
    *same* session after an unknown-duration gap -- the only path is to end
    it and construct a brand-new `PcmStreamSession` with a new `stream_id`.
    """

    def __init__(
        self,
        *,
        stream_id: int,
        maximum_binary_frame_size: int,
        parameters: dict = PCM_REFERENCE_PARAMETERS,
        session_state: str = "STREAMING",
    ) -> None:
        if parameters != PCM_REFERENCE_PARAMETERS:
            # docs/profiles/pcm-audio-v0.1.md section 1: "The v0.1 reference
            # implementation MUST return unsupported_parameters for every
            # other set."
            raise SessionError("unsupported_parameters", repr(parameters))
        if stream_id <= 0:
            raise ValueError("stream_id must be a positive integer")
        self.stream_id = stream_id
        self.maximum_binary_frame_size = maximum_binary_frame_size
        self.parameters = parameters
        self.session_state = session_state  # "READY" | "STREAMING" | "CLOSED"
        self.anchor: Optional[SessionAnchor] = None
        self._previous: Optional[_PreviousFrame] = None
        self._ended = False

    @property
    def has_started(self) -> bool:
        return self._previous is not None

    def submit_frame(self, raw: bytes):
        """Feed one complete WebSocket binary message into this session.

        Returns a `DecodedPcmFrame` or `DecodedStreamEnd` on success, or
        raises `SessionError` (or a `FrameError` re-raised as
        `SessionError` with the same `.code`) on any violation.
        """

        if len(raw) > self.maximum_binary_frame_size:
            raise SessionError("frame_too_large", f"{len(raw)} > {self.maximum_binary_frame_size}")
        if self.session_state != "STREAMING":
            raise SessionError("invalid_state", f"binary frame while {self.session_state}")
        if self._ended:
            raise SessionError("invalid_state", "stream already ended")

        try:
            parsed = parse_pcm_wire_frame(raw)
        except FrameError as exc:
            raise SessionError(exc.code, str(exc)) from exc

        if parsed.stream_id != self.stream_id:
            raise SessionError("stream_id_mismatch", f"{parsed.stream_id} != {self.stream_id}")

        is_first = self._previous is None

        if isinstance(parsed, StreamEndFrame):
            return self._submit_stream_end(parsed, is_first)
        assert isinstance(parsed, PcmDataFrame)
        return self._submit_data_frame(parsed, is_first)

    def _submit_data_frame(self, parsed: PcmDataFrame, is_first: bool) -> DecodedPcmFrame:
        if is_first:
            if not parsed.stream_start:
                raise SessionError("missing_stream_start")
            self.anchor = SessionAnchor(
                anchor_sequence=parsed.sequence,
                anchor_timestamp_us=parsed.timestamp_us,
                rate_numerator=self.parameters["sample_rate"]["numerator"],
                rate_denominator=self.parameters["sample_rate"]["denominator"],
            )
            sequence_gap = 0
        else:
            if parsed.stream_start:
                raise SessionError("unexpected_stream_start")
            assert self._previous is not None
            expected_next_sequence = self._previous.first_sample_sequence + self._previous.sample_count
            if expected_next_sequence > 2**64 - 1:
                raise SessionError("sequence_overflow")
            if parsed.sequence < expected_next_sequence:
                raise SessionError("sequence_regression")
            if parsed.timestamp_us < self._previous.first_timestamp_us:
                raise SessionError("timestamp_regression")
            sequence_gap = parsed.sequence - expected_next_sequence

        try:
            gap_policy.validate_gap_policy(
                flags=parsed.flags, sequence_gap=sequence_gap, is_new_stream=is_first
            )
        except gap_policy.GapPolicyError as exc:
            raise SessionError(exc.code, str(exc)) from exc

        assert self.anchor is not None
        try:
            expected = timing.validate_pcm_frame_timing(
                self.anchor, parsed.sequence, parsed.timestamp_us
            )
        except timing.TimingError as exc:
            raise SessionError(exc.code, str(exc)) from exc

        self._previous = _PreviousFrame(
            first_sample_sequence=parsed.sequence,
            sample_count=parsed.sample_count,
            first_timestamp_us=parsed.timestamp_us,
        )

        return DecodedPcmFrame(
            stream_id=parsed.stream_id,
            sequence=parsed.sequence,
            timestamp_us=parsed.timestamp_us,
            sample_count=parsed.sample_count,
            payload_length=parsed.payload_length,
            first_pcm_value=parsed.first_pcm_value,
            stream_start=parsed.stream_start,
            stream_end=False,
            discontinuity=parsed.discontinuity,
            producer_overflow=parsed.producer_overflow,
            output_queue_drop=parsed.output_queue_drop,
            source_paused=parsed.source_paused,
            timebase_reset=parsed.timebase_reset,
            gap_samples=sequence_gap,
            pcm_expected_timestamp_floor_us=expected.numerator // expected.denominator,
        )

    def _submit_stream_end(self, parsed: StreamEndFrame, is_first: bool) -> DecodedStreamEnd:
        if is_first:
            # A STREAM_END with no preceding data frame at all is
            # structurally legal (an empty stream) -- nothing to compare it
            # against.
            pass
        else:
            assert self._previous is not None
            expected_next_sequence = self._previous.first_sample_sequence + self._previous.sample_count
            if parsed.sequence != expected_next_sequence:
                raise SessionError(
                    "stream_end_sequence_mismatch",
                    f"{parsed.sequence} != {expected_next_sequence}",
                )
            if parsed.timestamp_us < self._previous.first_timestamp_us:
                raise SessionError("timestamp_regression")
        self._ended = True
        return DecodedStreamEnd(
            stream_id=parsed.stream_id,
            sequence=parsed.sequence,
            timestamp_us=parsed.timestamp_us,
        )
