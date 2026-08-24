# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Oracle cross-validation (required by the task).

Everything in this file reads the read-only D2B oracle repository located
at `$D2B_ORACLE` (see tests/oracle.py) -- it is never vendored into this
repository. Three checks:

1. Every vector in the oracle's own `test-vectors/pcm-audio-frames.json` is
   run through *this* package's frame parser / session logic, and the
   live-counted result is checked against that vector's own
   `expected_valid` / `expected_decoded` / `expected_error`.
2. Control messages this package's `ControlSession` sends and receives are
   structurally validated against the oracle's real
   `schemas/client-message.schema.json` and `schemas/server-message.schema.json`
   using `d2b_pcm.schema_check` (no `jsonschema` package is installed in
   this environment; see that module's docstring).
3. The oracle's own `tools/validate_test_vectors.py` is imported (from its
   location under `$D2B_ORACLE`, not copied) and, where its shape fits
   fixtures this package generates, used as one more independent check.
"""

from __future__ import annotations

import importlib.util
import sys
import unittest
from dataclasses import fields, is_dataclass
from pathlib import Path

import oracle

from d2b_pcm import control_session, frame, pcm_session, schema_check, timing


def _decoded_as_dict(result) -> dict:
    if is_dataclass(result):
        return {f.name: getattr(result, f.name) for f in fields(result)}
    return dict(vars(result))


# The oracle's own field names for a couple of values differ from this
# package's (independently chosen) field names; this table only translates
# names for the purpose of comparing against the oracle's vector file, it
# is not used anywhere in the library itself.
_ORACLE_FIELD_ALIASES = {
    "first_sample_sequence": "sequence",
}


def _session_from_context(context: dict) -> "pcm_session.PcmStreamSession":
    parameters = context["parameters"]
    session = pcm_session.PcmStreamSession(
        stream_id=context["stream_id"],
        maximum_binary_frame_size=context["maximum_binary_frame_size"],
        parameters=parameters,
        session_state=context["session_state"],
    )
    if "session_anchor_sequence" in context:
        session.anchor = timing.SessionAnchor(
            anchor_sequence=context["session_anchor_sequence"],
            anchor_timestamp_us=context["session_anchor_timestamp_us"],
            rate_numerator=parameters["sample_rate"]["numerator"],
            rate_denominator=parameters["sample_rate"]["denominator"],
        )
    if "previous_first_sample_sequence" in context:
        session._previous = pcm_session._PreviousFrame(  # test-only: inject fixture state
            first_sample_sequence=context["previous_first_sample_sequence"],
            sample_count=context["previous_sample_count"],
            first_timestamp_us=context["previous_first_timestamp_us"],
        )
    return session


class OraclePcmVectorTest(unittest.TestCase):
    """Runs the oracle's official PCM vectors through this package's code."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.document = oracle.load_test_vectors("pcm-audio-frames")
        cls.vectors = cls.document["vectors"]

    def test_vector_file_is_the_expected_pcm_audio_document(self) -> None:
        self.assertEqual(self.document["profile"], "pcm-audio")
        self.assertEqual(self.document["protocol"], "d2b-stream")
        self.assertIsInstance(self.vectors, list)
        self.assertGreater(len(self.vectors), 0)

    def test_every_oracle_pcm_vector_parses_and_matches_its_context(self) -> None:
        live_count = len(self.vectors)
        print(f"\n[oracle] live pcm-audio-frames.json vector count: {live_count}", file=sys.stderr)

        results = []
        for vector in self.vectors:
            name = vector["name"]
            data = bytes.fromhex(vector["frame_hex"])
            context = vector.get("context")

            error = None
            decoded = None
            try:
                if context is None:
                    decoded = frame.parse_pcm_wire_frame(data)
                else:
                    session = _session_from_context(context)
                    decoded = session.submit_frame(data)
            except (frame.FrameError, pcm_session.SessionError) as exc:
                error = exc

            with self.subTest(vector=name):
                if vector["expected_valid"]:
                    self.assertIsNone(
                        error, f"{name}: expected valid, got {getattr(error, 'code', error)}"
                    )
                    actual = _decoded_as_dict(decoded)
                    for key, expected_value in vector.get("expected_decoded", {}).items():
                        if key == "pcm_timestamp_within_1us":
                            # This package proves the same fact structurally:
                            # submit_frame() would have raised
                            # "pcm_timestamp_out_of_tolerance" (via
                            # timing.validate_pcm_frame_timing) had the
                            # timestamp been outside the 1us tolerance, so a
                            # successful decode of a PCM data frame already
                            # *is* "within 1us". There is deliberately no
                            # field of this exact name on DecodedPcmFrame.
                            self.assertTrue(expected_value)
                            self.assertIsInstance(decoded, pcm_session.DecodedPcmFrame)
                            continue
                        local_key = _ORACLE_FIELD_ALIASES.get(key, key)
                        self.assertIn(
                            local_key, actual, f"{name}: no local field for oracle key {key!r}"
                        )
                        self.assertEqual(
                            actual[local_key],
                            expected_value,
                            f"{name}.{key}: expected {expected_value!r}, got {actual[local_key]!r}",
                        )
                else:
                    self.assertIsNotNone(error, f"{name}: expected invalid, but parsing succeeded")
                    expected_error = vector.get("expected_error")
                    self.assertEqual(
                        error.code,
                        expected_error,
                        f"{name}: expected error {expected_error!r}, got {error.code!r}",
                    )
            results.append((name, error is None))

        parsed_ok = sum(1 for _, ok in results if ok)
        print(
            f"[oracle] {len(results)}/{live_count} vectors handled as their fixture expects "
            f"({parsed_ok} decoded as valid, {len(results) - parsed_ok} correctly rejected)",
            file=sys.stderr,
        )


class OracleControlSchemaTest(unittest.TestCase):
    """Structurally validates this package's control messages against the
    oracle's real client-message.schema.json / server-message.schema.json."""

    @classmethod
    def setUpClass(cls) -> None:
        cls.client_schema = oracle.load_schema("client-message")
        cls.server_schema = oracle.load_schema("server-message")

    def test_client_messages_this_package_sends_validate(self) -> None:
        session = control_session.ControlSession()
        hello = {"type": "hello", "protocol": "d2b-stream", "versions": ["0.1"]}
        schema_check.validate(self.client_schema, hello)
        session.process_client_message(hello)

        start_stream = {
            "type": "start_stream",
            "stream": "mic",
            "profile": "pcm-audio",
            "parameters": frame.PCM_REFERENCE_PARAMETERS,
        }
        schema_check.validate(self.client_schema, start_stream)
        started = session.process_client_message(start_stream)

        stop_stream = {"type": "stop_stream", "stream_id": started["stream_id"]}
        schema_check.validate(self.client_schema, stop_stream)
        session.process_client_message(stop_stream)

        ping = {"type": "ping", "correlation": "abc123"}
        schema_check.validate(self.client_schema, ping)

    def test_server_responses_this_package_produces_validate(self) -> None:
        session = control_session.ControlSession()
        welcome = session.process_client_message(
            {"type": "hello", "protocol": "d2b-stream", "versions": ["0.1"]}
        )
        schema_check.validate(self.server_schema, welcome)

        stream_started = session.process_client_message(
            {
                "type": "start_stream",
                "stream": "mic",
                "profile": "pcm-audio",
                "parameters": frame.PCM_REFERENCE_PARAMETERS,
            }
        )
        schema_check.validate(self.server_schema, stream_started)

        pong = session.process_client_message({"type": "ping", "correlation": "z"})
        schema_check.validate(self.server_schema, pong)

        stream_stopped = session.process_client_message(
            {"type": "stop_stream", "stream_id": stream_started["stream_id"]}
        )
        schema_check.validate(self.server_schema, stream_stopped)

        # A simulated error response (this package never fabricates a
        # message type the schema doesn't define -- construct it by hand
        # here purely to prove schema_check itself validates the `error`
        # branch correctly).
        error = {"type": "error", "code": "unsupported_parameters", "message": "no such set"}
        schema_check.validate(self.server_schema, error)

    def test_schema_rejects_a_close_shaped_message_on_both_sides(self) -> None:
        close_attempt = {"type": "close"}
        with self.assertRaises(schema_check.SchemaValidationError):
            schema_check.validate(self.client_schema, close_attempt)
        with self.assertRaises(schema_check.SchemaValidationError):
            schema_check.validate(self.server_schema, close_attempt)


class OracleValidatorToolTest(unittest.TestCase):
    """Attempts to use the oracle's own tools/validate_test_vectors.py as an
    additional check, per the task ("where usable ... use it")."""

    @classmethod
    def setUpClass(cls) -> None:
        tool_path = oracle.oracle_root() / "tools" / "validate_test_vectors.py"
        if not tool_path.is_file():
            raise unittest.SkipTest(f"oracle validator tool not found at {tool_path}")
        spec = importlib.util.spec_from_file_location("_d2b_oracle_validate_test_vectors", tool_path)
        module = importlib.util.module_from_spec(spec)
        assert spec.loader is not None
        spec.loader.exec_module(module)  # runs only in this test process, never imported by d2b_pcm
        cls.oracle_module = module

    def test_oracle_tool_decode_binary_frame_agrees_on_the_reference_frame(self) -> None:
        # The oracle tool's decode_binary_frame() is written against its own
        # fixture-shaped `context` dict, exactly the shape used in
        # pcm-audio-frames.json. Feed it one frame this package built with
        # build_pcm_data_frame(), using a context shape the oracle tool
        # documents, and confirm it agrees the frame is valid pcm-audio.
        # This *is* directly usable against a fixture generated by this
        # package, because the oracle tool's context shape is exactly what
        # `_session_from_context` above already builds from vector files.
        wire = frame.build_pcm_data_frame(
            stream_id=21,
            sequence=0,
            timestamp_us=2_000_000,
            flags=frame.FLAG_STREAM_START,
            samples=[0] * frame.PCM_SAMPLES_PER_FRAME,
        )
        context = {
            "negotiated_version": "0.1",
            "session_state": "STREAMING",
            "maximum_binary_frame_size": 65536,
            "stream_id": 21,
            "profile": "pcm-audio",
            "parameters": frame.PCM_REFERENCE_PARAMETERS,
            "session_anchor_sequence": 0,
            "session_anchor_timestamp_us": 2_000_000,
        }
        oracle_decoded = self.oracle_module.decode_binary_frame(wire, "pcm-audio", context)
        self.assertEqual(oracle_decoded["sample_count"], 256)
        self.assertEqual(oracle_decoded["stream_start"], True)

        # Cross-check: this package's own decode of the exact same bytes.
        our_session = _session_from_context(context)
        our_decoded = our_session.submit_frame(wire)
        self.assertEqual(our_decoded.sample_count, oracle_decoded["sample_count"])
        self.assertEqual(our_decoded.stream_start, oracle_decoded["stream_start"])
        self.assertEqual(our_decoded.sequence, oracle_decoded["first_sample_sequence"])

    def test_oracle_tool_rejects_a_frame_this_package_also_rejects(self) -> None:
        # A frame this package's own builder self-check would never emit
        # (built here by direct struct manipulation, bypassing
        # build_pcm_data_frame's self-check) -- confirm the oracle's own
        # reference decoder rejects it too, for the same underlying reason
        # (reserved bit set).
        good = frame.build_pcm_data_frame(
            stream_id=21,
            sequence=0,
            timestamp_us=2_000_000,
            flags=frame.FLAG_STREAM_START,
            samples=[0] * frame.PCM_SAMPLES_PER_FRAME,
        )
        mutated = bytearray(good)
        mutated[7] |= 0x80  # reserved bit
        context = {
            "negotiated_version": "0.1",
            "session_state": "STREAMING",
            "maximum_binary_frame_size": 65536,
            "stream_id": 21,
            "profile": "pcm-audio",
            "parameters": frame.PCM_REFERENCE_PARAMETERS,
            "session_anchor_sequence": 0,
            "session_anchor_timestamp_us": 2_000_000,
        }
        with self.assertRaises(self.oracle_module.ValidationError) as oracle_ctx:
            self.oracle_module.decode_binary_frame(bytes(mutated), "pcm-audio", context)
        self.assertEqual(oracle_ctx.exception.code, "reserved_flag_set")

        with self.assertRaises(frame.FrameError) as ours_ctx:
            frame.parse_pcm_wire_frame(bytes(mutated))
        self.assertEqual(ours_ctx.exception.code, "reserved_flag_set")


if __name__ == "__main__":
    unittest.main()
