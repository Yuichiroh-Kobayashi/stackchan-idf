# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""The `pcm-audio` v0.1 anchor + rational-derivation timing contract.

docs/profiles/pcm-audio-v0.1.md section 3 (normative):

    The sender MUST read the device monotonic clock for the first PCM
    sample frame and use that timestamp and sequence as the session
    anchor. For every later transport frame at sequence `s`, the sender
    MUST generate the nominal media timestamp from that anchor and the
    negotiated rational rate:

        anchor_timestamp_us
          + (s - anchor_sequence) * rate_denominator * 1,000,000 / rate_numerator

    Rational arithmetic avoids accumulated rounding. A receiver MAY allow
    at most one microsecond of integer timestamp rounding error. The
    sender MUST NOT independently read a timer to timestamp every later
    transport frame.

`anchor_timestamp_us` is always a value the *caller* supplies to this
module -- exactly as if some not-yet-written firmware layer reads its
monotonic clock exactly once and hands the result in. Nothing in this
module reads a clock, a timer, or wall time; it is pure arithmetic over
caller-supplied integers.

`STREAM_END` does NOT go through this formula at all -- see
`stream_end_timestamp` below and docs/protocol-v0.1.md section 8.1: its
timestamp is "the monotonic time at which the end was recognized", a
second caller-supplied clock read, not something derived from the anchor.
"""

from __future__ import annotations

from dataclasses import dataclass
from fractions import Fraction

#: Per docs/profiles/pcm-audio-v0.1.md section 3: "A receiver MAY allow at
#: most one microsecond of integer timestamp rounding error."
TOLERANCE_US = 1


class TimingError(Exception):
    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(detail or code)
        self.code = code


@dataclass(frozen=True)
class SessionAnchor:
    """The single clock read a real sender takes, once, per stream.

    `anchor_timestamp_us` is caller-supplied -- this spike never decides,
    calls, or hardcodes any real timer/clock API (not `esp_timer_get_time`,
    not anything else). A future firmware layer supplies it.
    """

    anchor_sequence: int
    anchor_timestamp_us: int
    rate_numerator: int
    rate_denominator: int

    def __post_init__(self) -> None:
        if self.rate_numerator <= 0 or self.rate_denominator <= 0:
            raise ValueError("sample_rate numerator/denominator must be positive")


def expected_timestamp_us(anchor: SessionAnchor, sequence: int) -> Fraction:
    """The exact rational nominal timestamp for `sequence`, per the formula.

    Pure `fractions.Fraction` arithmetic -- no floats anywhere, so there is
    no accumulated rounding to audit and no drift to bound.
    """

    sequence_delta = sequence - anchor.anchor_sequence
    return Fraction(anchor.anchor_timestamp_us) + Fraction(
        sequence_delta * anchor.rate_denominator * 1_000_000, anchor.rate_numerator
    )


def derive_pcm_timestamp_us(anchor: SessionAnchor, sequence: int) -> int:
    """What a conforming sender computes and puts on the wire for `sequence`.

    This is the *only* timestamp-producing function a PCM data-frame sender
    needs; it takes no timer/clock argument at all -- by construction there
    is no way to call this in a way that "re-reads a timer per frame",
    because it has no clock input beyond the one-time `anchor`.
    """

    exact = expected_timestamp_us(anchor, sequence)
    # round-half-to-even on the exact rational value; this is at most 0.5us
    # away from the true value, comfortably inside the 1us tolerance below.
    return round(exact)


def validate_pcm_frame_timing(
    anchor: SessionAnchor, sequence: int, timestamp_us: int, *, tolerance_us: int = TOLERANCE_US
) -> Fraction:
    """Check a received data frame's timestamp against the anchor formula.

    Returns the exact expected `Fraction` (useful for reporting
    `pcm_expected_timestamp_floor_us`-style diagnostics). Raises
    `TimingError("pcm_timestamp_out_of_tolerance")` if `timestamp_us` is
    further than `tolerance_us` from the formula's exact value.

    This function only ever looks at `sequence` and the fixed `anchor` --
    it cannot be satisfied by a value that came from re-reading a wall
    clock per frame instead of computing it, because "per frame" clock
    noise is exactly what the tolerance is *not* wide enough to absorb
    (see tests/test_timing.py for a concrete demonstration).
    """

    exact = expected_timestamp_us(anchor, sequence)
    error = abs(Fraction(timestamp_us) - exact)
    if error > tolerance_us:
        raise TimingError(
            "pcm_timestamp_out_of_tolerance",
            f"|{timestamp_us} - {exact}| = {error} > {tolerance_us}us",
        )
    return exact


def stream_end_timestamp(*, next_sequence: int, recognized_timestamp_us: int) -> tuple:
    """STREAM_END's distinct timestamp/sequence rule (protocol-v0.1.md 8.1).

    "Its sequence is the next sequence that would have been used; its
    timestamp is the monotonic time at which the end was recognized."

    Unlike PCM data frames, this value is NOT derived from
    `expected_timestamp_us`/the session anchor -- it is a second,
    independent, caller-supplied clock read (the sender's monotonic clock
    at the moment it recognized end-of-stream), passed straight through.
    This function performs no anchor-formula arithmetic at all; it exists
    only to document and type-check the distinct rule, and to be the one
    place a session (pcm_session.py) calls instead of the PCM timing path.
    """

    if not isinstance(next_sequence, int) or isinstance(next_sequence, bool) or next_sequence < 0:
        raise ValueError("next_sequence must be a non-negative integer")
    if (
        not isinstance(recognized_timestamp_us, int)
        or isinstance(recognized_timestamp_us, bool)
        or recognized_timestamp_us < 0
    ):
        raise ValueError("recognized_timestamp_us must be a non-negative integer")
    return next_sequence, recognized_timestamp_us
