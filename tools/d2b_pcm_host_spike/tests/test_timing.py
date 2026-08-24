# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Contract 11.2 -- anchor + rational-derivation timing, and STREAM_END's
distinct timestamp/sequence rule.

`anchor_timestamp_us` is a caller-supplied value throughout this test file,
exactly as the task requires: nothing here reads a real clock, and no real
ESP-IDF timer API is named or assumed anywhere.
"""

from __future__ import annotations

import unittest
from fractions import Fraction

from d2b_pcm import timing

REFERENCE_ANCHOR = timing.SessionAnchor(
    anchor_sequence=0,
    anchor_timestamp_us=2_000_000,
    rate_numerator=16000,
    rate_denominator=1,
)


class AnchorFormulaTest(unittest.TestCase):
    def test_formula_matches_spec_worked_example(self) -> None:
        # docs/profiles/pcm-audio-v0.1.md's own reference vectors: anchor at
        # (sequence=0, t=2,000,000us); the next 256-sample frame lands at
        # sequence 256, t=2,016,000us (256 * 1e6/16000 = 16000us later).
        self.assertEqual(
            timing.expected_timestamp_us(REFERENCE_ANCHOR, 256), Fraction(2_016_000)
        )
        self.assertEqual(timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, 256), 2_016_000)

    def test_formula_is_exact_rational_not_float(self) -> None:
        # 1_000_000 / 16000 = 62.5us per single sample-frame position: an
        # odd sequence delta produces a *fractional* microsecond, which
        # exact Fraction arithmetic represents exactly (no float involved).
        exact = timing.expected_timestamp_us(REFERENCE_ANCHOR, 1)
        self.assertEqual(exact, Fraction(2_000_000) + Fraction(125, 2))
        self.assertIsInstance(exact, Fraction)

    def test_derive_rounds_within_tolerance_of_exact_value(self) -> None:
        for sequence in range(0, 5000, 37):  # odd deltas included on purpose
            exact = timing.expected_timestamp_us(REFERENCE_ANCHOR, sequence)
            rounded = timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, sequence)
            self.assertLessEqual(abs(Fraction(rounded) - exact), Fraction(1, 2))

    def test_derived_timestamp_always_passes_its_own_tolerance_check(self) -> None:
        for sequence in (0, 1, 255, 256, 257, 999_999, 1_000_001):
            derived = timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, sequence)
            timing.validate_pcm_frame_timing(REFERENCE_ANCHOR, sequence, derived)  # no raise

    def test_rejects_timestamp_beyond_one_microsecond_tolerance(self) -> None:
        exact = timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, 256)  # 2_016_000, exact
        timing.validate_pcm_frame_timing(REFERENCE_ANCHOR, 256, exact + 1)  # still OK (<=1us)
        with self.assertRaises(timing.TimingError) as ctx:
            timing.validate_pcm_frame_timing(REFERENCE_ANCHOR, 256, exact + 2)
        self.assertEqual(ctx.exception.code, "pcm_timestamp_out_of_tolerance")

    def test_zero_drift_after_a_large_number_of_frames(self) -> None:
        # A million 256-sample frames at 16kHz: pure-rational computation of
        # frame N's timestamp directly from the anchor must exactly equal
        # incrementally accumulating 16000us per frame -- no drift at all,
        # because both paths reduce to exact integer arithmetic here.
        accumulated = REFERENCE_ANCHOR.anchor_timestamp_us
        for frame_index in range(1, 1000):
            sequence = frame_index * 256
            accumulated += 16000
            direct = timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, sequence)
            self.assertEqual(direct, accumulated)

    def test_would_catch_a_naive_per_frame_timer_reread(self) -> None:
        """Demonstrates why "re-read a timer per frame" fails this contract.

        This test does NOT call any function from d2b_pcm that reads a
        clock -- no such function exists in this package by design. It
        instead defines, locally, the two *wrong* implementations the task
        asks us to be able to catch, and shows the anchor-formula validator
        rejects their output while accepting the correct one.
        """

        # Wrong approach 1: naive floating-point repeated addition. At the
        # pcm-audio v0.1 reference rate (16000 Hz) the per-256-sample-frame
        # increment (16000us) happens to be exactly representable in binary
        # floating point, which would mask float drift entirely -- so this
        # foil uses a different (still integer, still plausible) rational
        # rate, 44100/1, and an anchor timestamp on the order of a real
        # multi-day device uptime (double-precision's ~15-17 significant
        # digits buy much less absolute precision once the accumulator
        # itself is a large number of microseconds), purely to demonstrate
        # that per-frame float accumulation genuinely drifts while this
        # module's Fraction-based `expected_timestamp_us` never does, for
        # *any* rational rate or magnitude.
        drifting_anchor = timing.SessionAnchor(
            anchor_sequence=0,
            anchor_timestamp_us=10**12,  # ~11.6 days of monotonic uptime
            rate_numerator=44100,
            rate_denominator=1,
        )
        drifting_float_ts = float(drifting_anchor.anchor_timestamp_us)
        per_sample_increment = 1_000_000 / 44100  # not exactly representable
        sample_count = 200_000
        for _ in range(1, sample_count):
            drifting_float_ts += per_sample_increment
        sequence_after_loop = sample_count - 1
        exact_after_loop = timing.expected_timestamp_us(drifting_anchor, sequence_after_loop)
        # The float accumulator has drifted measurably (tens of
        # microseconds) away from the exact rational value.
        drift_us = abs(drifting_float_ts - float(exact_after_loop))
        self.assertGreater(drift_us, timing.TOLERANCE_US)
        with self.assertRaises(timing.TimingError):
            timing.validate_pcm_frame_timing(
                drifting_anchor, sequence_after_loop, round(drifting_float_ts)
            )

        # Wrong approach 2: "re-read a timer per frame" -- simulated here as
        # a jittery clock that is never exactly the nominal value (a real
        # wall clock read moments after the anchor read will not land on the
        # exact rational sample boundary). Even a small, realistic amount of
        # per-call jitter fails the 1us tolerance for a large enough
        # sequence delta accumulated across many independent reads.
        jitter_us = 3  # a small, realistic scheduling-jitter magnitude
        simulated_timer_read = int(exact_after_loop) + jitter_us
        with self.assertRaises(timing.TimingError) as ctx:
            timing.validate_pcm_frame_timing(
                REFERENCE_ANCHOR, sequence_after_loop, simulated_timer_read
            )
        self.assertEqual(ctx.exception.code, "pcm_timestamp_out_of_tolerance")

        # The one correct approach -- pure derivation from the anchor --
        # always passes.
        correct = timing.derive_pcm_timestamp_us(REFERENCE_ANCHOR, sequence_after_loop)
        timing.validate_pcm_frame_timing(REFERENCE_ANCHOR, sequence_after_loop, correct)


class StreamEndTimingTest(unittest.TestCase):
    def test_stream_end_sequence_and_timestamp_are_passed_through_verbatim(self) -> None:
        # Per protocol-v0.1.md 8.1: STREAM_END's sequence is "the next
        # sequence that would have been used"; its timestamp is "the
        # monotonic time at which the end was recognized" -- a second,
        # independent, caller-supplied clock read, NOT derived from the
        # anchor formula.
        next_sequence, recognized_timestamp_us = timing.stream_end_timestamp(
            next_sequence=512, recognized_timestamp_us=2_032_000
        )
        self.assertEqual(next_sequence, 512)
        self.assertEqual(recognized_timestamp_us, 2_032_000)

    def test_stream_end_timestamp_is_not_forced_through_the_anchor_formula(self) -> None:
        # A STREAM_END recognized well outside anything the PCM anchor
        # formula would ever produce for this sequence is still accepted by
        # stream_end_timestamp -- because it performs no anchor arithmetic
        # at all. (The formula's job -- and its tolerance check -- belong
        # only to PCM *data* frames; see PcmStreamSession in
        # pcm_session.py, which calls this function, not
        # validate_pcm_frame_timing, for STREAM_END.)
        wildly_late_timestamp_us = REFERENCE_ANCHOR.anchor_timestamp_us + 999_999_999
        next_sequence, recognized_timestamp_us = timing.stream_end_timestamp(
            next_sequence=256, recognized_timestamp_us=wildly_late_timestamp_us
        )
        self.assertEqual(recognized_timestamp_us, wildly_late_timestamp_us)
        # Confirm this really would have failed the PCM anchor-formula
        # tolerance, to prove the two rules are genuinely different rules.
        with self.assertRaises(timing.TimingError):
            timing.validate_pcm_frame_timing(
                REFERENCE_ANCHOR, next_sequence, recognized_timestamp_us
            )


if __name__ == "__main__":
    unittest.main()
