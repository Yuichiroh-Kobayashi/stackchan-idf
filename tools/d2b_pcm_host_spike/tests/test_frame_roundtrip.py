# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Contract 11.1 -- exact 544-byte frame layout and lossless round-trip."""

from __future__ import annotations

import struct
import unittest

from d2b_pcm import frame


def _samples(n: int = frame.PCM_SAMPLES_PER_FRAME):
    # A non-trivial, easily distinguishable waveform: not all-zero, not
    # monotonic, uses both int16 extremes.
    return [((i * 733) % 65536) - 32768 for i in range(n)]


class FrameRoundTripTest(unittest.TestCase):
    def test_data_frame_is_exactly_544_bytes(self) -> None:
        wire = frame.build_pcm_data_frame(
            stream_id=21,
            sequence=0,
            timestamp_us=2_000_000,
            flags=frame.FLAG_STREAM_START,
            samples=_samples(),
        )
        self.assertEqual(len(wire), 544)
        self.assertEqual(len(wire), frame.PCM_DATA_FRAME_BYTES)

    def test_stream_end_is_exactly_32_bytes(self) -> None:
        wire = frame.build_stream_end_frame(stream_id=21, sequence=256, timestamp_us=2_016_000)
        self.assertEqual(len(wire), 32)
        self.assertEqual(len(wire), frame.ENVELOPE_SIZE)

    def test_envelope_byte_layout_matches_spec(self) -> None:
        samples = _samples()
        wire = frame.build_pcm_data_frame(
            stream_id=0xDEADBEEF & 0x7FFFFFFF,
            sequence=0x1122334455,
            timestamp_us=0x0102030405,
            flags=frame.FLAG_STREAM_START | frame.FLAG_DISCONTINUITY,
            samples=samples,
        )
        # Manually unpack the raw bytes at their documented offsets, bypassing
        # this package's own parser entirely, to prove the *bytes themselves*
        # -- not just our own decoder's opinion of them -- match the spec.
        self.assertEqual(wire[0:4], b"D2BS")
        self.assertEqual(wire[4], 0)  # protocol major
        self.assertEqual(wire[5], 1)  # protocol minor
        self.assertEqual(wire[6], frame.FRAME_FIXED_RATE_SAMPLES)
        self.assertEqual(wire[7], frame.FLAG_STREAM_START | frame.FLAG_DISCONTINUITY)
        (stream_id,) = struct.unpack_from("<I", wire, 8)
        (sample_count,) = struct.unpack_from("<I", wire, 12)
        (sequence,) = struct.unpack_from("<Q", wire, 16)
        (timestamp_us,) = struct.unpack_from("<Q", wire, 24)
        self.assertEqual(stream_id, 0xDEADBEEF & 0x7FFFFFFF)
        self.assertEqual(sample_count, 256)
        self.assertEqual(sequence, 0x1122334455)
        self.assertEqual(timestamp_us, 0x0102030405)
        self.assertEqual(len(wire) - frame.ENVELOPE_SIZE, 512)
        payload_samples = struct.unpack("<256h", wire[32:])
        self.assertEqual(list(payload_samples), samples)

    def test_round_trip_data_frame_is_lossless(self) -> None:
        samples = _samples()
        wire = frame.build_pcm_data_frame(
            stream_id=7,
            sequence=123456,
            timestamp_us=987654321,
            flags=frame.FLAG_DISCONTINUITY | frame.FLAG_PRODUCER_OVERFLOW,
            samples=samples,
        )
        parsed = frame.parse_pcm_wire_frame(wire)
        self.assertIsInstance(parsed, frame.PcmDataFrame)
        self.assertEqual(parsed.stream_id, 7)
        self.assertEqual(parsed.sequence, 123456)
        self.assertEqual(parsed.timestamp_us, 987654321)
        self.assertEqual(parsed.flags, frame.FLAG_DISCONTINUITY | frame.FLAG_PRODUCER_OVERFLOW)
        self.assertEqual(list(parsed.samples), samples)
        self.assertEqual(parsed.sample_count, 256)
        self.assertEqual(parsed.payload_length, 512)
        self.assertTrue(parsed.discontinuity)
        self.assertTrue(parsed.producer_overflow)
        self.assertFalse(parsed.stream_start)

    def test_round_trip_stream_end_is_lossless(self) -> None:
        wire = frame.build_stream_end_frame(stream_id=99, sequence=4096, timestamp_us=42)
        parsed = frame.parse_pcm_wire_frame(wire)
        self.assertIsInstance(parsed, frame.StreamEndFrame)
        self.assertEqual(parsed.stream_id, 99)
        self.assertEqual(parsed.sequence, 4096)
        self.assertEqual(parsed.timestamp_us, 42)
        self.assertEqual(parsed.sample_count, 0)
        self.assertEqual(parsed.payload_length, 0)

    def test_round_trip_preserves_flag_bit_pattern_exactly(self) -> None:
        for flags in (
            frame.FLAG_STREAM_START,
            frame.FLAG_DISCONTINUITY | frame.FLAG_OUTPUT_QUEUE_DROP,
            frame.FLAG_DISCONTINUITY | frame.FLAG_SOURCE_PAUSED,
            frame.FLAG_STREAM_START | frame.FLAG_DISCONTINUITY | frame.FLAG_TIMEBASE_RESET,
            0,
        ):
            with self.subTest(flags=flags):
                wire = frame.build_pcm_data_frame(
                    stream_id=1, sequence=0, timestamp_us=0, flags=flags, samples=_samples()
                )
                parsed = frame.parse_pcm_wire_frame(wire)
                self.assertEqual(parsed.flags, flags)


if __name__ == "__main__":
    unittest.main()
