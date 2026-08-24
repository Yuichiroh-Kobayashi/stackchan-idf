# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""One test method per bullet in the task's "Required negative tests" list.

Several of these bullets are already exercised, in context, by
test_frame_roundtrip.py, test_gap_policy.py, test_pcm_session.py, and
test_control_session.py; this file exists so every single named bullet has
one unambiguous, directly-named test here too, so the checklist itself is
traceable to one test apiece rather than only to incidental coverage
elsewhere. Frame-structural cases are re-derived independently here (fresh
byte manipulation) rather than importing the other files' helpers, so this
file also serves as an independent second check on frame.py's structural
validation.
"""

from __future__ import annotations

import struct
import unittest

from d2b_pcm import frame, gap_policy, pcm_session
from d2b_pcm.control_session import ControlError, ControlSession

SAMPLES = [((i * 991) % 65536) - 32768 for i in range(frame.PCM_SAMPLES_PER_FRAME)]


def _good_frame(**overrides):
    kwargs = dict(
        stream_id=21,
        sequence=0,
        timestamp_us=2_000_000,
        flags=frame.FLAG_STREAM_START,
        samples=SAMPLES,
    )
    kwargs.update(overrides)
    return frame.build_pcm_data_frame(**kwargs)


class FrameLengthChecklistTest(unittest.TestCase):
    def test_543_byte_frame_is_rejected(self) -> None:
        wire = _good_frame()[:-1]
        self.assertEqual(len(wire), 543)
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(wire)
        self.assertEqual(ctx.exception.code, "pcm_payload_length_mismatch")

    def test_545_byte_frame_is_rejected(self) -> None:
        wire = _good_frame() + b"\x00"
        self.assertEqual(len(wire), 545)
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(wire)
        self.assertEqual(ctx.exception.code, "pcm_payload_length_mismatch")

    def test_sample_count_not_256_is_rejected(self) -> None:
        wire = bytearray(_good_frame())
        wire[12:16] = (128).to_bytes(4, "little")  # header says 128, payload still 256-long
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(bytes(wire))
        self.assertEqual(ctx.exception.code, "pcm_sample_count_mismatch")


class EnvelopeChecklistTest(unittest.TestCase):
    def test_bad_magic_is_rejected(self) -> None:
        wire = bytearray(_good_frame())
        wire[0:4] = b"XXXX"
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(bytes(wire))
        self.assertEqual(ctx.exception.code, "bad_magic")

    def test_bad_protocol_version_is_rejected(self) -> None:
        for major, minor in ((1, 0), (0, 2), (9, 9)):
            with self.subTest(major=major, minor=minor):
                wire = bytearray(_good_frame())
                wire[4] = major
                wire[5] = minor
                with self.assertRaises(frame.FrameError) as ctx:
                    frame.parse_pcm_wire_frame(bytes(wire))
                self.assertEqual(ctx.exception.code, "version_mismatch")

    def test_bad_frame_type_is_rejected(self) -> None:
        wire = bytearray(_good_frame())
        wire[6] = 0x7F  # not FIXED_RATE_SAMPLES, TIMESTAMPED_SAMPLES, or STREAM_END
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(bytes(wire))
        self.assertEqual(ctx.exception.code, "unknown_frame_type")

    def test_reserved_flag_bit_is_rejected(self) -> None:
        wire = bytearray(_good_frame())
        wire[7] |= frame.FLAG_RESERVED
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(bytes(wire))
        self.assertEqual(ctx.exception.code, "reserved_flag_set")


class UnsupportedPcmParametersChecklistTest(unittest.TestCase):
    """"unsupported PCM parameters ... reject via schema/negotiation logic,
    not just 'well it would produce garbage'" -- exercised at the two real
    negotiation points: PcmStreamSession construction and
    ControlSession.start_stream, never by feeding a wrong-shaped payload
    through the byte parser and checking it merely looks wrong."""

    def _wrong_sets(self):
        base = frame.PCM_REFERENCE_PARAMETERS
        yield "wrong sample_rate", {**base, "sample_rate": {"numerator": 44100, "denominator": 1}}
        yield "wrong channel_count", {**base, "channel_count": 2, "channel_mask": 3}
        yield "wrong sample_format", {**base, "sample_format": "pcm-f32le"}
        yield "wrong samples_per_frame", {**base, "samples_per_frame": 512}

    def test_pcm_session_rejects_every_non_reference_parameter_set(self) -> None:
        for label, parameters in self._wrong_sets():
            with self.subTest(label=label):
                with self.assertRaises(pcm_session.SessionError) as ctx:
                    pcm_session.PcmStreamSession(
                        stream_id=1, maximum_binary_frame_size=65536, parameters=parameters
                    )
                self.assertEqual(ctx.exception.code, "unsupported_parameters")

    def test_control_session_rejects_every_non_reference_parameter_set(self) -> None:
        for label, parameters in self._wrong_sets():
            with self.subTest(label=label):
                session = ControlSession()
                session.process_client_message(
                    {"type": "hello", "protocol": "d2b-stream", "versions": ["0.1"]}
                )
                with self.assertRaises(ControlError) as ctx:
                    session.process_client_message(
                        {
                            "type": "start_stream",
                            "stream": "mic",
                            "profile": "pcm-audio",
                            "parameters": parameters,
                        }
                    )
                self.assertEqual(ctx.exception.code, "unsupported_parameters")
                self.assertEqual(session.state, "READY")


class StreamEndChecklistTest(unittest.TestCase):
    def test_stream_end_with_non_empty_payload_is_rejected(self) -> None:
        good = frame.build_stream_end_frame(stream_id=21, sequence=256, timestamp_us=2_016_000)
        wire = good + b"\x00\x00"
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(wire)
        self.assertEqual(ctx.exception.code, "invalid_stream_end")

    def test_stream_end_with_sample_count_nonzero_is_rejected(self) -> None:
        wire = bytearray(
            frame.build_stream_end_frame(stream_id=21, sequence=256, timestamp_us=2_016_000)
        )
        wire[12:16] = (1).to_bytes(4, "little")
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(bytes(wire))
        self.assertEqual(ctx.exception.code, "invalid_stream_end")

    def test_stream_end_with_extra_flags_beyond_stream_end_itself_is_rejected(self) -> None:
        # STREAM_START additionally trips the more specific
        # "STREAM_START and STREAM_END MUST NOT coexist" rule
        # (protocol-v0.1.md section 8.2); any other extra bit is caught by
        # the general "STREAM_END frame must carry only the STREAM_END
        # flag" rule. Either way, every one of these is rejected.
        cases = {
            frame.FLAG_DISCONTINUITY: "invalid_stream_end_flags",
            frame.FLAG_STREAM_START: "stream_start_end_conflict",
            frame.FLAG_SOURCE_PAUSED: "invalid_stream_end_flags",
        }
        for extra, expected_code in cases.items():
            with self.subTest(extra=extra):
                wire = bytearray(
                    frame.build_stream_end_frame(stream_id=21, sequence=256, timestamp_us=2_016_000)
                )
                wire[7] |= extra
                with self.assertRaises(frame.FrameError) as ctx:
                    frame.parse_pcm_wire_frame(bytes(wire))
                self.assertEqual(ctx.exception.code, expected_code)


class OtherChecklistTest(unittest.TestCase):
    def test_sample_count_zero_data_frame_is_rejected(self) -> None:
        # A FIXED_RATE_SAMPLES envelope claiming zero samples: structurally
        # invalid on its own, independent of any session context (this is
        # the 32-byte-only oracle vector shape: envelope claims frame type
        # FIXED_RATE_SAMPLES / sample_count 0, no payload at all).
        wire = struct.pack(
            "<4sBBBBIIQQ",
            frame.MAGIC,
            frame.PROTOCOL_MAJOR,
            frame.PROTOCOL_MINOR,
            frame.FRAME_FIXED_RATE_SAMPLES,
            frame.FLAG_STREAM_START,
            21,
            0,
            0,
            0,
        )
        with self.assertRaises(frame.FrameError) as ctx:
            frame.parse_pcm_wire_frame(wire)
        self.assertEqual(ctx.exception.code, "sample_count_zero")

    def test_attempted_client_close_message_is_schema_absent(self) -> None:
        from d2b_pcm.control_session import CLIENT_MESSAGE_FIELDS

        self.assertNotIn("close", CLIENT_MESSAGE_FIELDS)
        session = ControlSession()
        session.process_client_message(
            {"type": "hello", "protocol": "d2b-stream", "versions": ["0.1"]}
        )
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message({"type": "close"})
        self.assertEqual(ctx.exception.code, "invalid_message")


if __name__ == "__main__":
    unittest.main()
