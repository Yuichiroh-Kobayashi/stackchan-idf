# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""32-byte common binary envelope + `pcm-audio` v0.1 payload.

Layout (all multi-byte fields little-endian), per `docs/protocol-v0.1.md`
section 8 of the D2B oracle repository:

| Offset | Size | Field                       |
| -----: | ---: | ---------------------------- |
|      0 |    4 | magic `D2BS`                 |
|      4 |    1 | protocol major                |
|      5 |    1 | protocol minor                |
|      6 |    1 | frame type                    |
|      7 |    1 | flags                         |
|      8 |    4 | stream ID (uint32)            |
|     12 |    4 | sample count (uint32)         |
|     16 |    8 | first sample sequence (uint64)|
|     24 |    8 | first sample timestamp us (uint64) |

For `pcm-audio` v0.1 reference parameters (mono, 16 kHz, 256 samples/frame,
S16LE) the payload is exactly 512 bytes, for a 544-byte total data frame.
`STREAM_END` (frame type 0x10) carries no payload at all: 32 bytes total.

This module only performs *structural*, single-frame checks -- checks that
can be decided from the bytes of one frame alone, with no reference to any
other frame or session state. Cross-frame continuity (sequence gaps,
timestamp regression, anchor-formula timing tolerance, STREAM_START/
STREAM_ID bookkeeping) lives in `pcm_session.py`; the specific
cause-flag + DISCONTINUITY + positive-gap policy lives in `gap_policy.py`.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Sequence, Union

# --- Wire constants -------------------------------------------------------

MAGIC = b"D2BS"
PROTOCOL_MAJOR = 0
PROTOCOL_MINOR = 1

FRAME_FIXED_RATE_SAMPLES = 0x01  # pcm-audio data
FRAME_TIMESTAMPED_SAMPLES = 0x02  # vi-measurement data (out of scope here)
FRAME_STREAM_END = 0x10  # payload-free end marker, common to all profiles

FLAG_STREAM_START = 0x01
FLAG_STREAM_END = 0x02
FLAG_DISCONTINUITY = 0x04
FLAG_PRODUCER_OVERFLOW = 0x08
FLAG_OUTPUT_QUEUE_DROP = 0x10
FLAG_SOURCE_PAUSED = 0x20
FLAG_TIMEBASE_RESET = 0x40
FLAG_RESERVED = 0x80

CAUSE_FLAGS = FLAG_PRODUCER_OVERFLOW | FLAG_OUTPUT_QUEUE_DROP | FLAG_SOURCE_PAUSED
# TIMEBASE_RESET is also a "cause" in the DISCONTINUITY-must-accompany-it
# sense (docs/error-and-gap-semantics.md section 5), but it is intentionally
# kept out of CAUSE_FLAGS because it does not carry the "positive sequence
# gap within this stream" requirement that PRODUCER_OVERFLOW /
# OUTPUT_QUEUE_DROP / SOURCE_PAUSED carry -- see gap_policy.py.
DISCONTINUITY_REQUIRING_FLAGS = CAUSE_FLAGS | FLAG_TIMEBASE_RESET

ENVELOPE_SIZE = 32
_ENVELOPE_STRUCT = struct.Struct("<4sBBBBIIQQ")
assert _ENVELOPE_STRUCT.size == ENVELOPE_SIZE

# --- pcm-audio v0.1 reference parameter set --------------------------------
# docs/profiles/pcm-audio-v0.1.md section 1. This is the *only* parameter
# set this host spike (or the v0.1 reference implementation) accepts.

PCM_SAMPLE_FORMAT = "pcm-s16le-interleaved"
PCM_CHANNEL_COUNT = 1
PCM_CHANNEL_MASK = 1
PCM_RATE_NUMERATOR = 16000
PCM_RATE_DENOMINATOR = 1
PCM_SAMPLES_PER_FRAME = 256
PCM_PAYLOAD_BYTES = PCM_SAMPLES_PER_FRAME * PCM_CHANNEL_COUNT * 2
PCM_DATA_FRAME_BYTES = ENVELOPE_SIZE + PCM_PAYLOAD_BYTES

PCM_REFERENCE_PARAMETERS = {
    "sample_format": PCM_SAMPLE_FORMAT,
    "channel_count": PCM_CHANNEL_COUNT,
    "channel_mask": PCM_CHANNEL_MASK,
    "sample_rate": {"numerator": PCM_RATE_NUMERATOR, "denominator": PCM_RATE_DENOMINATOR},
    "samples_per_frame": PCM_SAMPLES_PER_FRAME,
}


class FrameError(Exception):
    """A structural (single-frame) protocol violation.

    `code` uses the same short identifier vocabulary as the D2B oracle's own
    test-vector `expected_error` values (e.g. "bad_magic",
    "reserved_flag_set", "pcm_payload_length_mismatch") so that running the
    oracle's official vectors through this parser can assert on the exact
    error identifier, not just "some error was raised".
    """

    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(detail or code)
        self.code = code


def _is_uint(value: int, bits: int) -> bool:
    return isinstance(value, int) and not isinstance(value, bool) and 0 <= value < (1 << bits)


@dataclass(frozen=True)
class Envelope:
    """Raw envelope fields, unpacked but not yet semantically validated."""

    magic: bytes
    protocol_major: int
    protocol_minor: int
    frame_type: int
    flags: int
    stream_id: int
    sample_count: int
    first_sample_sequence: int
    first_sample_timestamp_us: int


@dataclass(frozen=True)
class PcmDataFrame:
    """A decoded, fully validated `FIXED_RATE_SAMPLES` (pcm-audio) frame."""

    stream_id: int
    flags: int
    sequence: int
    timestamp_us: int
    samples: tuple

    @property
    def stream_start(self) -> bool:
        return bool(self.flags & FLAG_STREAM_START)

    @property
    def discontinuity(self) -> bool:
        return bool(self.flags & FLAG_DISCONTINUITY)

    @property
    def producer_overflow(self) -> bool:
        return bool(self.flags & FLAG_PRODUCER_OVERFLOW)

    @property
    def output_queue_drop(self) -> bool:
        return bool(self.flags & FLAG_OUTPUT_QUEUE_DROP)

    @property
    def source_paused(self) -> bool:
        return bool(self.flags & FLAG_SOURCE_PAUSED)

    @property
    def timebase_reset(self) -> bool:
        return bool(self.flags & FLAG_TIMEBASE_RESET)

    @property
    def sample_count(self) -> int:
        return len(self.samples)

    @property
    def payload_length(self) -> int:
        return len(self.samples) * 2

    @property
    def first_pcm_value(self) -> int:
        return self.samples[0]


@dataclass(frozen=True)
class StreamEndFrame:
    """A decoded, fully validated `STREAM_END` (0x10) frame."""

    stream_id: int
    sequence: int
    timestamp_us: int

    flags = FLAG_STREAM_END
    sample_count = 0
    payload_length = 0
    stream_end = True


ParsedFrame = Union[PcmDataFrame, StreamEndFrame]


def _unpack_envelope(data: bytes) -> Envelope:
    if len(data) < ENVELOPE_SIZE:
        raise FrameError("envelope_too_short", f"{len(data)} bytes, need >= {ENVELOPE_SIZE}")
    fields = _ENVELOPE_STRUCT.unpack_from(data)
    return Envelope(*fields)


def _validate_structural(env: Envelope) -> None:
    """Single-frame checks: no other frame or session state required."""

    if env.magic != MAGIC:
        raise FrameError("bad_magic", repr(env.magic))
    if (env.protocol_major, env.protocol_minor) != (PROTOCOL_MAJOR, PROTOCOL_MINOR):
        raise FrameError(
            "version_mismatch", f"{env.protocol_major}.{env.protocol_minor}"
        )
    if env.flags & FLAG_RESERVED:
        raise FrameError("reserved_flag_set", f"flags=0x{env.flags:02x}")
    if env.flags & FLAG_STREAM_START and env.flags & FLAG_STREAM_END:
        raise FrameError("stream_start_end_conflict")
    if env.stream_id == 0:
        raise FrameError("invalid_stream_id")

    if env.frame_type == FRAME_STREAM_END:
        if env.flags != FLAG_STREAM_END:
            raise FrameError("invalid_stream_end_flags", f"flags=0x{env.flags:02x}")
        if env.sample_count != 0:
            raise FrameError("invalid_stream_end", "sample_count must be 0")
        return

    # Any other recognized frame type is a data frame.
    if env.frame_type not in (FRAME_FIXED_RATE_SAMPLES, FRAME_TIMESTAMPED_SAMPLES):
        raise FrameError("unknown_frame_type", f"0x{env.frame_type:02x}")
    if env.flags & FLAG_STREAM_END:
        raise FrameError("data_stream_end_flag", "STREAM_END flag on a data frame")
    if env.sample_count == 0:
        raise FrameError("sample_count_zero")
    if env.first_sample_sequence + env.sample_count - 1 > 2**64 - 1:
        raise FrameError("sequence_overflow")
    if env.flags & DISCONTINUITY_REQUIRING_FLAGS and not env.flags & FLAG_DISCONTINUITY:
        raise FrameError("missing_discontinuity_flag")
    if env.flags & FLAG_TIMEBASE_RESET and not env.flags & FLAG_STREAM_START:
        raise FrameError("timebase_reset_requires_stream_start")


def parse_pcm_wire_frame(data: bytes) -> ParsedFrame:
    """Parse and structurally validate one complete WebSocket binary message.

    Accepts exactly `FIXED_RATE_SAMPLES` (pcm-audio reference parameters
    only) and `STREAM_END` frames. `TIMESTAMPED_SAMPLES` (0x02, the
    vi-measurement frame type) is a recognized *common* frame type but is
    rejected here with `pcm_frame_type_mismatch` because this parser only
    implements the pcm-audio profile.

    Raises `FrameError` for any structural violation. Does not know about,
    and cannot check, cross-frame continuity (sequence gaps, timestamp
    regression, STREAM_START bookkeeping) -- see `pcm_session.py`.
    """

    env = _unpack_envelope(data)
    _validate_structural(env)
    payload = data[ENVELOPE_SIZE:]

    if env.frame_type == FRAME_STREAM_END:
        if payload:
            raise FrameError("invalid_stream_end", "STREAM_END must carry no payload")
        return StreamEndFrame(
            stream_id=env.stream_id,
            sequence=env.first_sample_sequence,
            timestamp_us=env.first_sample_timestamp_us,
        )

    if env.frame_type != FRAME_FIXED_RATE_SAMPLES:
        raise FrameError("pcm_frame_type_mismatch", f"0x{env.frame_type:02x}")
    if env.sample_count != PCM_SAMPLES_PER_FRAME:
        raise FrameError(
            "pcm_sample_count_mismatch",
            f"{env.sample_count} != {PCM_SAMPLES_PER_FRAME}",
        )
    expected_payload_length = env.sample_count * PCM_CHANNEL_COUNT * 2
    if len(payload) != expected_payload_length:
        raise FrameError(
            "pcm_payload_length_mismatch",
            f"{len(payload)} != {expected_payload_length}",
        )
    samples = struct.unpack(f"<{env.sample_count}h", payload)
    return PcmDataFrame(
        stream_id=env.stream_id,
        flags=env.flags,
        sequence=env.first_sample_sequence,
        timestamp_us=env.first_sample_timestamp_us,
        samples=samples,
    )


def build_pcm_data_frame(
    *,
    stream_id: int,
    sequence: int,
    timestamp_us: int,
    flags: int,
    samples: Sequence[int],
) -> bytes:
    """Build one exact 544-byte `FIXED_RATE_SAMPLES` reference frame.

    `flags` is the caller's fully-formed flag byte (STREAM_START,
    DISCONTINUITY, cause flags, ...); this function does not add or infer
    any flag. Self-checks the result through `parse_pcm_wire_frame` before
    returning it, so a caller can never obtain a frame from this function
    that this module's own parser would reject.
    """

    if len(samples) != PCM_SAMPLES_PER_FRAME:
        raise ValueError(
            f"pcm-audio v0.1 reference frames carry exactly "
            f"{PCM_SAMPLES_PER_FRAME} samples, got {len(samples)}"
        )
    if not _is_uint(stream_id, 32) or stream_id == 0:
        raise ValueError("stream_id must be a nonzero uint32")
    if not _is_uint(sequence, 64):
        raise ValueError("sequence must be a uint64")
    if not _is_uint(timestamp_us, 64):
        raise ValueError("timestamp_us must be a uint64")
    if not _is_uint(flags, 8):
        raise ValueError("flags must be a uint8")

    envelope = _ENVELOPE_STRUCT.pack(
        MAGIC,
        PROTOCOL_MAJOR,
        PROTOCOL_MINOR,
        FRAME_FIXED_RATE_SAMPLES,
        flags,
        stream_id,
        PCM_SAMPLES_PER_FRAME,
        sequence,
        timestamp_us,
    )
    payload = struct.pack(f"<{PCM_SAMPLES_PER_FRAME}h", *samples)
    frame = envelope + payload
    assert len(frame) == PCM_DATA_FRAME_BYTES
    parse_pcm_wire_frame(frame)  # self-check: never emit what we would reject
    return frame


def build_stream_end_frame(*, stream_id: int, sequence: int, timestamp_us: int) -> bytes:
    """Build the exact 32-byte, payload-free `STREAM_END` frame.

    Per spec: `sample_count` MUST be 0, there is no payload, and *only* the
    STREAM_END flag bit is set -- this function has no parameter that could
    add another flag, so a caller cannot construct a non-conforming
    STREAM_END frame through this API.
    """

    if not _is_uint(stream_id, 32) or stream_id == 0:
        raise ValueError("stream_id must be a nonzero uint32")
    if not _is_uint(sequence, 64):
        raise ValueError("sequence must be a uint64")
    if not _is_uint(timestamp_us, 64):
        raise ValueError("timestamp_us must be a uint64")

    frame = _ENVELOPE_STRUCT.pack(
        MAGIC,
        PROTOCOL_MAJOR,
        PROTOCOL_MINOR,
        FRAME_STREAM_END,
        FLAG_STREAM_END,
        stream_id,
        0,
        sequence,
        timestamp_us,
    )
    assert len(frame) == ENVELOPE_SIZE
    parse_pcm_wire_frame(frame)  # self-check
    return frame
