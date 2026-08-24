# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Contract 11.4 -- the control-plane state machine, and confirmation that
there is no client-sent "Close" message anywhere in it."""

from __future__ import annotations

import unittest

from d2b_pcm import frame
from d2b_pcm.control_session import CLIENT_MESSAGE_FIELDS, ControlError, ControlSession


def _hello(versions=("0.1",)):
    return {"type": "hello", "protocol": "d2b-stream", "versions": list(versions)}


def _start_stream(stream_id_field="mic", parameters=None):
    return {
        "type": "start_stream",
        "stream": stream_id_field,
        "profile": "pcm-audio",
        "parameters": parameters if parameters is not None else frame.PCM_REFERENCE_PARAMETERS,
    }


class ControlSessionLifecycleTest(unittest.TestCase):
    def test_full_lifecycle_hello_through_stream_stopped(self) -> None:
        session = ControlSession()
        self.assertEqual(session.state, "CONNECTED")

        welcome = session.process_client_message(_hello())
        self.assertEqual(welcome["type"], "welcome")
        self.assertEqual(welcome["session_state"], "ready")
        self.assertEqual(session.state, "READY")

        started = session.process_client_message(_start_stream())
        self.assertEqual(started["type"], "stream_started")
        self.assertEqual(started["parameters"], frame.PCM_REFERENCE_PARAMETERS)
        self.assertGreaterEqual(started["stream_id"], 1)
        self.assertEqual(session.state, "STREAMING")
        stream_id = started["stream_id"]

        # Binary data frames + binary STREAM_END are out of the control
        # channel entirely (see pcm_session.PcmStreamSession) -- the control
        # state machine's job here is only to have transitioned to
        # STREAMING and stay there while they are sent.
        self.assertEqual(session.state, "STREAMING")

        stopped = session.process_client_message({"type": "stop_stream", "stream_id": stream_id})
        self.assertEqual(stopped["type"], "stream_stopped")
        self.assertEqual(stopped["stream_id"], stream_id)
        self.assertEqual(session.state, "READY")

        session.transport_close()
        self.assertEqual(session.state, "CLOSED")

    def test_ping_pong_is_accepted_in_ready_and_streaming(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        pong = session.process_client_message({"type": "ping", "correlation": "abc"})
        self.assertEqual(pong, {"type": "pong", "correlation": "abc"})

        session.process_client_message(_start_stream())
        pong2 = session.process_client_message({"type": "ping", "correlation": "xyz"})
        self.assertEqual(pong2, {"type": "pong", "correlation": "xyz"})


class ControlSessionRequiredNegativeTest(unittest.TestCase):
    def test_duplicate_start_stream_while_already_streaming_is_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        session.process_client_message(_start_stream())
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(_start_stream())
        self.assertEqual(ctx.exception.code, "invalid_state")

    def test_stop_stream_while_not_streaming_is_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())  # now READY, not STREAMING
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message({"type": "stop_stream"})
        self.assertEqual(ctx.exception.code, "invalid_state")

        fresh = ControlSession()  # CONNECTED
        with self.assertRaises(ControlError) as ctx:
            fresh.process_client_message({"type": "stop_stream"})
        self.assertEqual(ctx.exception.code, "invalid_state")

    def test_wrong_stream_id_in_stop_stream_is_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        started = session.process_client_message(_start_stream())
        wrong_id = started["stream_id"] + 12345
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message({"type": "stop_stream", "stream_id": wrong_id})
        self.assertEqual(ctx.exception.code, "unknown_stream")
        # The session must still be streaming/owning its real stream after
        # the rejected request.
        self.assertEqual(session.state, "STREAMING")
        self.assertEqual(session.active_stream_id, started["stream_id"])

    def test_second_hello_is_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(_hello())
        self.assertEqual(ctx.exception.code, "invalid_state")

    def test_start_stream_before_hello_is_rejected(self) -> None:
        session = ControlSession()
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(_start_stream())
        self.assertEqual(ctx.exception.code, "invalid_state")

    def test_closed_session_accepts_nothing(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        session.transport_close()
        for message in (_hello(), _start_stream(), {"type": "ping", "correlation": "x"}):
            with self.assertRaises(ControlError) as ctx:
                session.process_client_message(message)
            self.assertEqual(ctx.exception.code, "invalid_state")

    def test_unsupported_pcm_parameters_are_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        bad_parameters = dict(frame.PCM_REFERENCE_PARAMETERS)
        bad_parameters["sample_rate"] = {"numerator": 8000, "denominator": 1}
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(_start_stream(parameters=bad_parameters))
        self.assertEqual(ctx.exception.code, "unsupported_parameters")
        self.assertEqual(session.state, "READY")  # rejected request does not transition

    def test_unknown_profile_is_rejected(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        message = _start_stream()
        message["profile"] = "com.example.not-a-real-profile"
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(message)
        self.assertEqual(ctx.exception.code, "unsupported_profile")

    def test_unsupported_protocol_version_is_rejected(self) -> None:
        session = ControlSession()
        with self.assertRaises(ControlError) as ctx:
            session.process_client_message(_hello(versions=("9.9",)))
        self.assertEqual(ctx.exception.code, "unsupported_version")


class NoClientCloseMessageTest(unittest.TestCase):
    """Confirm the "Close" control message the task warns against inventing
    genuinely does not exist -- schema-absent, not merely untested."""

    def test_client_message_type_table_has_exactly_the_four_schema_types(self) -> None:
        # docs/protocol-v0.1.md section 6 / schemas/client-message.schema.json
        # `oneOf`: hello, start_stream, stop_stream, ping. No "close".
        self.assertEqual(
            set(CLIENT_MESSAGE_FIELDS.keys()), {"hello", "start_stream", "stop_stream", "ping"}
        )
        self.assertNotIn("close", CLIENT_MESSAGE_FIELDS)

    def test_an_attempted_close_message_is_rejected_as_unknown(self) -> None:
        session = ControlSession()
        session.process_client_message(_hello())
        for attempted_close in (
            {"type": "close"},
            {"type": "close", "reason": "client leaving"},
            {"type": "disconnect"},
        ):
            with self.subTest(message=attempted_close):
                with self.assertRaises(ControlError) as ctx:
                    session.process_client_message(attempted_close)
                self.assertEqual(ctx.exception.code, "invalid_message")
        # The (rejected) attempt must not have changed session state.
        self.assertEqual(session.state, "READY")

    def test_ending_a_connection_is_a_transport_event_not_a_message(self) -> None:
        # transport_close() takes no message argument at all, and is a
        # different method entirely from process_client_message -- ending a
        # connection is modeled as transport behavior, never as something
        # that could be mistaken for a control message the client sent.
        session = ControlSession()
        session.process_client_message(_hello())
        session.process_client_message(_start_stream())
        self.assertEqual(session.state, "STREAMING")
        session.transport_close()
        self.assertEqual(session.state, "CLOSED")
        self.assertFalse(session.owns_stream)
        self.assertIsNone(session.active_stream_id)


if __name__ == "__main__":
    unittest.main()
