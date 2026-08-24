# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""The d2b-stream v0.1 control-plane state machine, as a pure library object.

docs/protocol-v0.1.md section 5:

    CONNECTED --hello/welcome--> READY
    READY --start_stream/stream_started--> STREAMING
    STREAMING --stop, end, or disconnect--> READY or CLOSED
    READY --disconnect--> CLOSED

    In CONNECTED, only `hello` is accepted. In READY, `start_stream` and
    `ping` are accepted; a second `hello` and `stop_stream` are invalid.
    In STREAMING, only the owner may send `stop_stream`; another
    `start_stream` is invalid. `CLOSED` accepts no messages.

This is not a WebSocket server: `process_client_message` takes one already
decoded client message (a `dict`) and returns either the server's response
`dict` or raises `ControlError`. Nothing here opens a socket, and nothing
here is wired to any transport.

Per the real `schemas/client-message.schema.json`
(`urn:d2b-stream:0.1:client-message`), the client can send exactly four
message types: `hello`, `start_stream`, `stop_stream`, `ping`. There is no
client-sent "Close" message anywhere in that schema. Ending a connection is
therefore modeled here as `transport_close()` -- an ordinary transport-layer
event, structurally distinct from `process_client_message` -- not as a
message type this state machine could ever be asked to "accept".
"""

from __future__ import annotations

from typing import Optional

from .frame import PCM_REFERENCE_PARAMETERS

PROTOCOL_NAME = "d2b-stream"
PROTOCOL_VERSION = "0.1"
MAX_CONTROL_MESSAGE_SIZE = 2048

#: (required fields, optional fields) per message `type`, taken from the
#: normative table in docs/protocol-v0.1.md section 6 / the client message
#: schema's `oneOf` branches. This is the complete set of client-sendable
#: types -- there is intentionally no "close" entry.
CLIENT_MESSAGE_FIELDS = {
    "hello": ({"type", "protocol", "versions"}, {"client_name", "authentication"}),
    "start_stream": ({"type", "stream", "profile", "parameters"}, {"options"}),
    "stop_stream": ({"type"}, {"stream_id", "reason"}),
    "ping": ({"type", "correlation"}, set()),
}

#: Which client message types are accepted in which control state.
_ALLOWED_IN_STATE = {
    "CONNECTED": {"hello"},
    "READY": {"start_stream", "ping"},
    "STREAMING": {"stop_stream", "ping"},
    "CLOSED": set(),
}

#: Standard profile identifiers this host spike's session logic recognizes
#: at all (docs/protocol-v0.1.md section 7 names exactly these two).
_KNOWN_PROFILES = {"vi-measurement", "pcm-audio"}


class ControlError(Exception):
    """A control-plane rejection, carrying one of the v0.1 error codes."""

    def __init__(self, code: str, detail: str = "") -> None:
        super().__init__(detail or code)
        self.code = code


class ControlSession:
    """One d2b-stream v0.1 control connection's state machine."""

    def __init__(self, *, max_binary_frame_size: int = 65536, server_name: Optional[str] = None) -> None:
        self.state = "CONNECTED"
        self.owns_stream = False
        self.active_stream_id: Optional[int] = None
        self.negotiated_version: Optional[str] = None
        self.max_binary_frame_size = max_binary_frame_size
        self.server_name = server_name
        self._next_stream_id = 1

    def process_client_message(self, message: dict) -> dict:
        """Process one client message; return the server's response dict.

        Raises `ControlError` for anything schema-invalid, state-invalid,
        or semantically unsupported. Never raises for a "close" message,
        because there is no such client message type to dispatch on --
        `message.get("type") not in CLIENT_MESSAGE_FIELDS` catches it as
        `invalid_message`, same as any other unknown type.
        """

        if not isinstance(message, dict):
            raise ControlError("invalid_message", "message is not an object")

        message_type = message.get("type")
        if message_type not in CLIENT_MESSAGE_FIELDS:
            raise ControlError("invalid_message", f"unknown message type {message_type!r}")

        required, optional = CLIENT_MESSAGE_FIELDS[message_type]
        keys = set(message.keys())
        if not required <= keys or not keys <= required | optional:
            raise ControlError("invalid_message", f"wrong fields for {message_type}")

        if message_type not in _ALLOWED_IN_STATE[self.state]:
            raise ControlError("invalid_state", f"{message_type} invalid in {self.state}")

        return getattr(self, f"_handle_{message_type}")(message)

    # -- per-message-type handlers -----------------------------------

    def _handle_hello(self, message: dict) -> dict:
        if message["protocol"] != PROTOCOL_NAME:
            raise ControlError("invalid_message", "protocol must be d2b-stream")
        versions = message["versions"]
        if not isinstance(versions, list) or not versions:
            raise ControlError("invalid_message", "versions must be a non-empty array")
        if PROTOCOL_VERSION not in versions:
            raise ControlError("unsupported_version", repr(versions))

        self.negotiated_version = PROTOCOL_VERSION
        self.state = "READY"
        response = {
            "type": "welcome",
            "protocol": PROTOCOL_NAME,
            "version": PROTOCOL_VERSION,
            "max_control_message_size": MAX_CONTROL_MESSAGE_SIZE,
            "max_binary_frame_size": self.max_binary_frame_size,
            "session_state": "ready",
        }
        if self.server_name is not None:
            response["server_name"] = self.server_name
        return response

    def _handle_start_stream(self, message: dict) -> dict:
        profile = message["profile"]
        parameters = message["parameters"]
        if profile not in _KNOWN_PROFILES:
            raise ControlError("unsupported_profile", repr(profile))
        if profile != "pcm-audio":
            # This host spike only fixes the pcm-audio contract.
            raise ControlError("unsupported_profile", "only pcm-audio is implemented here")
        if parameters != PCM_REFERENCE_PARAMETERS:
            raise ControlError("unsupported_parameters", repr(parameters))

        stream_id = self._next_stream_id
        self._next_stream_id += 1
        self.active_stream_id = stream_id
        self.owns_stream = True
        self.state = "STREAMING"
        return {
            "type": "stream_started",
            "stream": message["stream"],
            "profile": profile,
            "parameters": parameters,
            "stream_id": stream_id,
        }

    def _handle_stop_stream(self, message: dict) -> dict:
        if not self.owns_stream:
            raise ControlError("invalid_state", "connection does not own the active stream")
        if "stream_id" in message and message["stream_id"] != self.active_stream_id:
            raise ControlError(
                "unknown_stream", f"{message['stream_id']} != {self.active_stream_id}"
            )
        ended_stream_id = self.active_stream_id
        self.active_stream_id = None
        self.owns_stream = False
        self.state = "READY"
        return {
            "type": "stream_stopped",
            "stream_id": ended_stream_id,
            "reason": message.get("reason", "client_requested"),
        }

    def _handle_ping(self, message: dict) -> dict:
        return {"type": "pong", "correlation": message["correlation"]}

    # -- transport ------------------------------------------------------

    def transport_close(self) -> None:
        """An ordinary WebSocket close -- a transport event, not a message.

        There is no client-sent "Close" control message in the v0.1 schema
        (see `CLIENT_MESSAGE_FIELDS` above, which is exhaustive); a real
        transport layer calls this directly instead of routing anything
        through `process_client_message`.
        """

        self.state = "CLOSED"
        self.owns_stream = False
        self.active_stream_id = None
