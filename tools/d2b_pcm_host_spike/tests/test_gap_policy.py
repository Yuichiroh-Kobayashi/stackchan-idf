# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Contract 11.3 -- cause-flag + DISCONTINUITY + positive-gap policy, and
confirmation there is no API for guessing an unknown-duration gap."""

from __future__ import annotations

import inspect
import unittest

from d2b_pcm import frame, gap_policy


class GapPolicyValidatorTest(unittest.TestCase):
    def test_contiguous_frame_with_no_flags_is_accepted(self) -> None:
        gap_policy.validate_gap_policy(flags=0, sequence_gap=0, is_new_stream=False)

    def test_cause_flag_without_discontinuity_and_zero_gap_is_rejected(self) -> None:
        # A cause flag alone, no gap, no DISCONTINUITY: definitely invalid.
        with self.assertRaises(gap_policy.GapPolicyError) as ctx:
            gap_policy.validate_gap_policy(
                flags=frame.FLAG_PRODUCER_OVERFLOW, sequence_gap=0, is_new_stream=False
            )
        self.assertEqual(ctx.exception.code, "cause_flag_without_gap")

    def test_cause_flag_with_discontinuity_but_zero_gap_is_rejected(self) -> None:
        # This is the one the task calls out explicitly: "a cause flag
        # without a positive sequence gap" -- DISCONTINUITY is set, the
        # cause flag is set, but the sequence didn't actually jump.
        for cause in (
            frame.FLAG_PRODUCER_OVERFLOW,
            frame.FLAG_OUTPUT_QUEUE_DROP,
            frame.FLAG_SOURCE_PAUSED,
        ):
            with self.subTest(cause=cause):
                with self.assertRaises(gap_policy.GapPolicyError) as ctx:
                    gap_policy.validate_gap_policy(
                        flags=frame.FLAG_DISCONTINUITY | cause,
                        sequence_gap=0,
                        is_new_stream=False,
                    )
                self.assertEqual(ctx.exception.code, "cause_flag_without_gap")

    def test_cause_flag_with_discontinuity_and_positive_gap_is_accepted(self) -> None:
        for cause in (
            frame.FLAG_PRODUCER_OVERFLOW,
            frame.FLAG_OUTPUT_QUEUE_DROP,
            frame.FLAG_SOURCE_PAUSED,
        ):
            with self.subTest(cause=cause):
                gap_policy.validate_gap_policy(
                    flags=frame.FLAG_DISCONTINUITY | cause, sequence_gap=256, is_new_stream=False
                )

    def test_positive_gap_without_any_discontinuity_or_cause_is_rejected(self) -> None:
        # "a positive sequence gap without any discontinuity/cause policy
        # applied" -- an unexplained gap must still carry DISCONTINUITY.
        with self.assertRaises(gap_policy.GapPolicyError) as ctx:
            gap_policy.validate_gap_policy(flags=0, sequence_gap=256, is_new_stream=False)
        self.assertEqual(ctx.exception.code, "missing_discontinuity_flag")

    def test_positive_gap_with_bare_discontinuity_and_no_cause_is_accepted(self) -> None:
        # An unexplained gap (no cause flag available) is still legal as
        # long as DISCONTINUITY is set (docs/error-and-gap-semantics.md
        # section 4: "An unexplained sequence gap MUST still set
        # DISCONTINUITY... even when no cause flag is available.")
        gap_policy.validate_gap_policy(
            flags=frame.FLAG_DISCONTINUITY, sequence_gap=256, is_new_stream=False
        )

    def test_timebase_reset_without_new_stream_is_rejected(self) -> None:
        with self.assertRaises(gap_policy.GapPolicyError) as ctx:
            gap_policy.validate_gap_policy(
                flags=frame.FLAG_TIMEBASE_RESET | frame.FLAG_DISCONTINUITY | frame.FLAG_STREAM_START,
                sequence_gap=0,
                is_new_stream=False,
            )
        self.assertEqual(ctx.exception.code, "timebase_reset_requires_new_session")

    def test_timebase_reset_with_new_stream_is_accepted(self) -> None:
        gap_policy.validate_gap_policy(
            flags=frame.FLAG_TIMEBASE_RESET | frame.FLAG_DISCONTINUITY | frame.FLAG_STREAM_START,
            sequence_gap=0,
            is_new_stream=True,
        )

    def test_timebase_reset_is_not_treated_as_an_ordinary_gap_cause(self) -> None:
        # TIMEBASE_RESET on a *new* stream with sequence_gap == 0 must be
        # accepted even though it is not one of the three drop causes and
        # carries no in-stream sequence jump -- a fresh stream_id typically
        # restarts its own sequence numbering. This is the "TIMEBASE_RESET
        # is for when the timebase itself resets, not just for any gap"
        # distinction: it is governed only by the new-stream-id rule, never
        # by the positive-gap-required rule that governs the three drop
        # causes.
        gap_policy.validate_gap_policy(
            flags=frame.FLAG_TIMEBASE_RESET | frame.FLAG_DISCONTINUITY | frame.FLAG_STREAM_START,
            sequence_gap=0,
            is_new_stream=True,
        )
        self.assertEqual(frame.FLAG_TIMEBASE_RESET & frame.CAUSE_FLAGS, 0)


class KnownGapHelperTest(unittest.TestCase):
    def test_known_gap_cause_flags_requires_a_positive_known_count(self) -> None:
        flags = gap_policy.known_gap_cause_flags("source_paused", 256)
        self.assertEqual(flags, frame.FLAG_DISCONTINUITY | frame.FLAG_SOURCE_PAUSED)
        with self.assertRaises(ValueError):
            gap_policy.known_gap_cause_flags("source_paused", 0)
        with self.assertRaises(ValueError):
            gap_policy.known_gap_cause_flags("source_paused", -1)

    def test_timebase_reset_flags_always_bundles_stream_start_and_discontinuity(self) -> None:
        flags = gap_policy.timebase_reset_flags()
        self.assertTrue(flags & frame.FLAG_STREAM_START)
        self.assertTrue(flags & frame.FLAG_DISCONTINUITY)
        self.assertTrue(flags & frame.FLAG_TIMEBASE_RESET)


class NoGuessedGapApiTest(unittest.TestCase):
    """"An attempt to represent an unknown-duration pause via a guessed gap"
    must be structurally impossible: confirm no such function exists.

    Per the task: "the 'test' here is confirming there's no code path that
    allows it" -- this is exactly that confirmation, not a runtime check of
    behavior (there is no behavior to check; the function does not exist).
    """

    def test_gap_policy_module_exposes_no_gap_estimation_function(self) -> None:
        public_function_names = {
            name for name, _ in inspect.getmembers(gap_policy, inspect.isfunction)
        }
        self.assertEqual(
            public_function_names, {"known_gap_cause_flags", "timebase_reset_flags", "validate_gap_policy"}
        )
        forbidden_substrings = ("estimate", "guess", "assume", "approx")
        for name in public_function_names:
            for substring in forbidden_substrings:
                self.assertNotIn(substring, name.lower())

    def test_known_gap_cause_flags_signature_has_no_guessed_or_optional_gap_parameter(self) -> None:
        signature = inspect.signature(gap_policy.known_gap_cause_flags)
        gap_parameter = signature.parameters["gap_samples"]
        # No default value: a caller cannot omit the count and let the
        # function pick/estimate one for them.
        self.assertIs(gap_parameter.default, inspect.Parameter.empty)

    def test_the_only_documented_path_for_an_unknown_gap_is_ending_the_stream(self) -> None:
        # Building a STREAM_END frame + starting a fresh stream_id is the
        # only way this package can represent "the exact missing count is
        # unknown" -- exercised end-to-end in test_pcm_session.py's
        # `test_unknown_duration_pause_has_no_resume_path_only_stream_end`.
        self.assertIn("build_stream_end_frame", dir(frame))


if __name__ == "__main__":
    unittest.main()
