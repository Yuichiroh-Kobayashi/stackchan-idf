# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Per-stream binary-frame continuity (PcmStreamSession), and the required
negative cases that are inherently cross-frame / session-relative."""

from __future__ import annotations

import unittest

from d2b_pcm import frame, gap_policy, pcm_session

SAMPLES = [((i * 733) % 65536) - 32768 for i in range(frame.PCM_SAMPLES_PER_FRAME)]


def _first_frame(stream_id=21, sequence=0, timestamp_us=2_000_000, extra_flags=0):
    return frame.build_pcm_data_frame(
        stream_id=stream_id,
        sequence=sequence,
        timestamp_us=timestamp_us,
        flags=frame.FLAG_STREAM_START | extra_flags,
        samples=SAMPLES,
    )


def _next_frame(stream_id=21, sequence=256, timestamp_us=2_016_000, flags=0):
    return frame.build_pcm_data_frame(
        stream_id=stream_id, sequence=sequence, timestamp_us=timestamp_us, flags=flags, samples=SAMPLES
    )


class PcmStreamSessionHappyPathTest(unittest.TestCase):
    def test_two_contiguous_frames_then_stream_end(self) -> None:
        session = pcm_session.PcmStreamSession(stream_id=21, maximum_binary_frame_size=65536)
        first = session.submit_frame(_first_frame())
        self.assertTrue(first.stream_start)
        self.assertEqual(first.gap_samples, 0)
        second = session.submit_frame(_next_frame())
        self.assertEqual(second.sequence, 256)
        self.assertEqual(second.gap_samples, 0)
        self.assertEqual(second.pcm_expected_timestamp_floor_us, 2_016_000)
        end = session.submit_frame(
            frame.build_stream_end_frame(stream_id=21, sequence=512, timestamp_us=2_032_000)
        )
        self.assertTrue(end.stream_end)
        self.assertEqual(end.sequence, 512)


class PcmStreamSessionRequiredNegativeTest(unittest.TestCase):
    """Every session-relative negative case named in the task."""

    def _streaming_session(self, **kwargs):
        defaults = dict(stream_id=21, maximum_binary_frame_size=65536)
        defaults.update(kwargs)
        return pcm_session.PcmStreamSession(**defaults)

    def test_sample_count_not_256_is_rejected(self) -> None:
        # 542 total bytes = 32-byte envelope + 510-byte payload (255
        # samples) declared with sample_count=255.
        bad = bytearray(_first_frame())
        bad[12:16] = (255).to_bytes(4, "little")
        del bad[-2:]  # drop one sample's worth of payload bytes to match
        session = self._streaming_session()
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(bytes(bad))
        self.assertEqual(ctx.exception.code, "pcm_sample_count_mismatch")

    def test_sequence_regression_is_rejected(self) -> None:
        session = self._streaming_session()
        session.submit_frame(_first_frame(sequence=1000, timestamp_us=2_000_000))
        earlier = frame.build_pcm_data_frame(
            stream_id=21, sequence=500, timestamp_us=2_100_000, flags=0, samples=SAMPLES
        )
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(earlier)
        self.assertEqual(ctx.exception.code, "sequence_regression")

    def test_timestamp_regression_is_rejected(self) -> None:
        session = self._streaming_session()
        session.submit_frame(_first_frame())
        earlier_ts = frame.build_pcm_data_frame(
            stream_id=21,
            sequence=256,
            timestamp_us=1_000,  # far earlier than the previous frame's timestamp
            flags=frame.FLAG_DISCONTINUITY,
            samples=SAMPLES,
        )
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(earlier_ts)
        self.assertEqual(ctx.exception.code, "timestamp_regression")

    def test_timestamp_violating_anchor_formula_beyond_tolerance_is_rejected(self) -> None:
        session = self._streaming_session()
        session.submit_frame(_first_frame())
        # Exact anchor-derived value for sequence 256 is 2_016_000; 2us off
        # exceeds the 1us tolerance from docs/profiles/pcm-audio-v0.1.md.
        off_by_two = _next_frame(timestamp_us=2_016_002)
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(off_by_two)
        self.assertEqual(ctx.exception.code, "pcm_timestamp_out_of_tolerance")

    def test_cause_flag_without_positive_gap_is_rejected(self) -> None:
        session = self._streaming_session()
        session.submit_frame(_first_frame())
        no_gap_but_paused = _next_frame(flags=frame.FLAG_DISCONTINUITY | frame.FLAG_SOURCE_PAUSED)
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(no_gap_but_paused)
        self.assertEqual(ctx.exception.code, "cause_flag_without_gap")

    def test_positive_gap_without_discontinuity_policy_is_rejected(self) -> None:
        session = self._streaming_session()
        session.submit_frame(_first_frame())
        jumped_no_flag = frame.build_pcm_data_frame(
            stream_id=21, sequence=512, timestamp_us=2_032_000, flags=0, samples=SAMPLES
        )
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(jumped_no_flag)
        self.assertEqual(ctx.exception.code, "missing_discontinuity_flag")

    def test_wrong_stream_id_referenced_is_rejected(self) -> None:
        session = self._streaming_session(stream_id=21)
        wrong_stream = _first_frame(stream_id=99)
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(wrong_stream)
        self.assertEqual(ctx.exception.code, "stream_id_mismatch")

    def test_timebase_reset_without_new_stream_id_is_rejected(self) -> None:
        # A TIMEBASE_RESET frame arriving mid-stream (same stream_id) is
        # invalid: it did not start a new stream_id / new PcmStreamSession.
        # Because TIMEBASE_RESET structurally requires STREAM_START (see
        # frame.py), and STREAM_START on a non-first frame is *already*
        # rejected as "unexpected_stream_start" before gap_policy is even
        # consulted, that is the concrete error this scenario produces here
        # -- a stronger, earlier rejection of the same underlying violation
        # (this frame does not belong to a new stream). The
        # `gap_policy.validate_gap_policy(is_new_stream=False)` case in
        # test_gap_policy.py is the direct, isolated unit test for the
        # "timebase_reset_requires_new_session" code path itself.
        session = self._streaming_session()
        session.submit_frame(_first_frame())
        reset_flags = gap_policy.timebase_reset_flags()
        mid_stream_reset = frame.build_pcm_data_frame(
            stream_id=21, sequence=256, timestamp_us=2_016_000, flags=reset_flags, samples=SAMPLES
        )
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(mid_stream_reset)
        self.assertIn(
            ctx.exception.code, ("unexpected_stream_start", "timebase_reset_requires_new_session")
        )

    def test_timebase_reset_without_stream_start_is_rejected(self) -> None:
        # Structural: caught by frame.py before pcm_session even sees it.
        with self.assertRaises(frame.FrameError) as ctx:
            frame.build_pcm_data_frame(
                stream_id=21,
                sequence=0,
                timestamp_us=2_000_000,
                flags=frame.FLAG_TIMEBASE_RESET | frame.FLAG_DISCONTINUITY,  # no STREAM_START
                samples=SAMPLES,
            )
        self.assertEqual(ctx.exception.code, "timebase_reset_requires_stream_start")

    def test_timebase_reset_on_a_genuinely_new_stream_is_accepted(self) -> None:
        # The positive counterpart: a fresh PcmStreamSession (new stream_id)
        # whose first frame legitimately signals a timebase reset.
        session = self._streaming_session(stream_id=22)
        reset_frame = frame.build_pcm_data_frame(
            stream_id=22,
            sequence=0,
            timestamp_us=5_000_000,
            flags=gap_policy.timebase_reset_flags(),
            samples=SAMPLES,
        )
        decoded = session.submit_frame(reset_frame)
        self.assertTrue(decoded.timebase_reset)
        self.assertTrue(decoded.stream_start)

    def test_binary_frame_while_not_streaming_is_rejected(self) -> None:
        session = self._streaming_session(session_state="READY")
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(_first_frame())
        self.assertEqual(ctx.exception.code, "invalid_state")

    def test_frame_exceeding_negotiated_maximum_size_is_rejected(self) -> None:
        session = self._streaming_session(maximum_binary_frame_size=32)
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(_first_frame())  # 544 bytes > 32
        self.assertEqual(ctx.exception.code, "frame_too_large")

    def test_unsupported_pcm_parameters_are_rejected_at_session_construction(self) -> None:
        wrong_rate = dict(frame.PCM_REFERENCE_PARAMETERS)
        wrong_rate["sample_rate"] = {"numerator": 8000, "denominator": 1}
        with self.assertRaises(pcm_session.SessionError) as ctx:
            pcm_session.PcmStreamSession(
                stream_id=21, maximum_binary_frame_size=65536, parameters=wrong_rate
            )
        self.assertEqual(ctx.exception.code, "unsupported_parameters")

        wrong_channels = dict(frame.PCM_REFERENCE_PARAMETERS)
        wrong_channels["channel_count"] = 2
        wrong_channels["channel_mask"] = 3
        with self.assertRaises(pcm_session.SessionError) as ctx:
            pcm_session.PcmStreamSession(
                stream_id=21, maximum_binary_frame_size=65536, parameters=wrong_channels
            )
        self.assertEqual(ctx.exception.code, "unsupported_parameters")

    def test_unknown_duration_pause_has_no_resume_path_only_stream_end(self) -> None:
        """The structural confirmation for "no guessed-gap resume path".

        A session that pauses without knowing the exact missing sample
        count cannot continue on the same stream_id -- the only session
        method that ends a stream at all is reached via submitting a
        STREAM_END frame, which flips `_ended` and makes any further
        `submit_frame` call fail closed. There is no
        `resume_with_unknown_gap`-shaped method anywhere on this class.
        """

        session = self._streaming_session()
        session.submit_frame(_first_frame())
        session.submit_frame(
            frame.build_stream_end_frame(stream_id=21, sequence=256, timestamp_us=2_016_000)
        )
        with self.assertRaises(pcm_session.SessionError) as ctx:
            session.submit_frame(_next_frame(sequence=99999, flags=frame.FLAG_DISCONTINUITY))
        self.assertEqual(ctx.exception.code, "invalid_state")

        public_methods = {
            name
            for name in dir(pcm_session.PcmStreamSession)
            if not name.startswith("_") and callable(getattr(pcm_session.PcmStreamSession, name))
        }
        self.assertEqual(public_methods, {"submit_frame"})
        # A genuinely new stream_id (a new PcmStreamSession instance) is the
        # only way forward -- and it must carry TIMEBASE_RESET only if the
        # timebase itself reset, or nothing special otherwise; either way
        # its gap relative to the old stream is simply never represented,
        # by construction.
        new_session = pcm_session.PcmStreamSession(stream_id=22, maximum_binary_frame_size=65536)
        new_session.submit_frame(_first_frame(stream_id=22, sequence=0, timestamp_us=9_000_000))


if __name__ == "__main__":
    unittest.main()
