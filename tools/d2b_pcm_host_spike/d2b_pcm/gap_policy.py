# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Session-relative gap / discontinuity / cause-flag policy for pcm-audio.

`frame.py` already enforces the *structural*, single-frame rule that any
cause flag (PRODUCER_OVERFLOW / OUTPUT_QUEUE_DROP / SOURCE_PAUSED /
TIMEBASE_RESET) must be accompanied by DISCONTINUITY, and that
TIMEBASE_RESET requires STREAM_START on that same frame -- both decidable
from one frame's bytes alone.

This module enforces the rules that require comparing a frame against the
*previous* frame in its stream (docs/error-and-gap-semantics.md,
docs/protocol-v0.1.md section 9):

  * a later frame carrying PRODUCER_OVERFLOW, OUTPUT_QUEUE_DROP, or
    SOURCE_PAUSED MUST have a positive sequence gap;
  * a positive sequence gap MUST be accompanied by DISCONTINUITY, with or
    without a specific cause flag ("unexplained gap" is still a gap);
  * TIMEBASE_RESET additionally requires that this frame starts a *new*
    stream_id (a new session), not merely a gap within the current one.

It also fixes the "unknown-duration pause" rule as an *API design*
decision, not just documentation: there is no function anywhere in this
package that accepts a caller-guessed missing-sample count for an unknown
gap. The only two gap-representing entry points are:

  * `known_gap_cause_flags(cause, gap_samples)` -- gap_samples must be the
    caller's own exact count of missing logical sample positions (a real
    sender only calls this when it *knows* the count -- producer/queue
    drop counters, or a paused duration measured against the sample
    clock);
  * ending the stream (`frame.build_stream_end_frame`) and starting a
    fresh `stream_id` with TIMEBASE_RESET, when the count is unknown.

There is no third option, and this module does not import, wrap, or
otherwise expose the oracle's own gap/drop-count estimation from anywhere.
"""

from __future__ import annotations

from .frame import (
    CAUSE_FLAGS,
    FLAG_DISCONTINUITY,
    FLAG_OUTPUT_QUEUE_DROP,
    FLAG_PRODUCER_OVERFLOW,
    FLAG_SOURCE_PAUSED,
    FLAG_STREAM_START,
    FLAG_TIMEBASE_RESET,
)


class GapPolicyError(Exception):
    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(detail or code)
        self.code = code


_CAUSE_FLAG_BY_NAME = {
    "producer_overflow": FLAG_PRODUCER_OVERFLOW,
    "output_queue_drop": FLAG_OUTPUT_QUEUE_DROP,
    "source_paused": FLAG_SOURCE_PAUSED,
}


def known_gap_cause_flags(cause: str, gap_samples: int) -> int:
    """Flags for a data frame that reports a *known*-size gap and its cause.

    `gap_samples` MUST be a positive count the caller already knows exactly
    (e.g. a hardware drop counter's delta, or a pause duration the caller
    measured in sample-frame units) -- there is deliberately no "estimate"
    or "guess" parameter anywhere in this module. If the exact count is not
    known, do not call this function at all: end the stream instead (see
    module docstring).
    """

    if cause not in _CAUSE_FLAG_BY_NAME:
        raise ValueError(f"unknown cause {cause!r}, expected one of {sorted(_CAUSE_FLAG_BY_NAME)}")
    if not isinstance(gap_samples, int) or isinstance(gap_samples, bool) or gap_samples <= 0:
        raise ValueError("gap_samples must be a known, positive integer")
    return FLAG_DISCONTINUITY | _CAUSE_FLAG_BY_NAME[cause]


def timebase_reset_flags() -> int:
    """Flags for the first data frame of a stream following a timebase reset.

    Always paired with STREAM_START (this is only ever legal on the first
    frame of a brand-new `stream_id`) and DISCONTINUITY, per
    docs/error-and-gap-semantics.md section 5: "A reconnect or reset MUST
    use a new `stream_id` and its first data frame MUST set STREAM_START;
    when signaling the reset it MUST also set TIMEBASE_RESET |
    DISCONTINUITY."
    """

    return FLAG_STREAM_START | FLAG_DISCONTINUITY | FLAG_TIMEBASE_RESET


def validate_gap_policy(*, flags: int, sequence_gap: int, is_new_stream: bool) -> None:
    """Session-relative gap/cause/timebase-reset checks for one data frame.

    `sequence_gap` is `this_frame.sequence - expected_next_sequence`
    (i.e. 0 for a perfectly contiguous frame, computed by the caller from
    the previous frame's `sequence + sample_count`). `is_new_stream` is
    True only for the very first frame of a stream (a new `stream_id`);
    within one stream it is always False. Assumes `frame.py`'s structural
    checks already passed (reserved bit clear, cause-flags-need-
    DISCONTINUITY already enforced there).
    """

    if sequence_gap < 0:
        raise GapPolicyError("sequence_regression", str(sequence_gap))

    if sequence_gap > 0 and not flags & FLAG_DISCONTINUITY:
        raise GapPolicyError("missing_discontinuity_flag", "positive gap without DISCONTINUITY")

    if flags & CAUSE_FLAGS and sequence_gap == 0:
        raise GapPolicyError("cause_flag_without_gap")

    if flags & FLAG_TIMEBASE_RESET and not is_new_stream:
        raise GapPolicyError("timebase_reset_requires_new_session")
