# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Public Status R1 (task section "Public Status R1 (optional, SHOULD-level
only)"). Not required for S1-F completion; included because the required
work above was completed with time to spare.

Builds one minimal valid public-status fixture, validates it against the
oracle's real `schemas/public-status.schema.json`, confirms the schema
rejects an unknown extra field (`additionalProperties: false`), and
confirms the fixture carries no secret/private runtime field (no token, no
authentication object, no client identity, no stream ID, no session
parameters, no raw data -- per docs/protocol-v0.1.md section 12).
"""

from __future__ import annotations

import unittest

import oracle

from d2b_pcm import schema_check

#: What docs/protocol-v0.1.md section 12 explicitly forbids exposing on the
#: public, unauthenticated `/d2b/v0/status` endpoint.
_FORBIDDEN_FIELD_NAMES = {
    "token",
    "authentication",
    "pairing_token",
    "client_name",
    "client_identity",
    "stream_id",
    "active_stream_id",
    "parameters",
    "session_parameters",
    "data",
    "raw_data",
    "samples",
}


def build_minimal_public_status() -> dict:
    """The smallest R1-conforming public-status document.

    Only the four fields `schemas/public-status.schema.json` marks
    `required` (`protocol`, `version`, `state`, `uptime_us`); every optional
    aggregate metric is omitted, which is exactly what "redacted" means
    here.
    """

    return {
        "protocol": "d2b-stream",
        "version": "0.1",
        "state": "idle",
        "uptime_us": 12_345_678,
    }


class PublicStatusR1Test(unittest.TestCase):
    def test_minimal_fixture_validates_against_the_oracle_schema(self) -> None:
        schema = oracle.load_schema("public-status")
        fixture = build_minimal_public_status()
        schema_check.validate(schema, fixture)  # must not raise

    def test_schema_rejects_an_unknown_extra_field(self) -> None:
        schema = oracle.load_schema("public-status")
        fixture = build_minimal_public_status()
        fixture["totally_unexpected_field"] = "should not be allowed"
        with self.assertRaises(schema_check.SchemaValidationError):
            schema_check.validate(schema, fixture)

    def test_fixture_carries_no_secret_or_private_runtime_field(self) -> None:
        fixture = build_minimal_public_status()
        leaked = _FORBIDDEN_FIELD_NAMES & fixture.keys()
        self.assertEqual(leaked, set(), f"public-status fixture leaks forbidden fields: {leaked}")

    def test_streaming_state_fixture_also_carries_no_stream_id(self) -> None:
        # section 12: the public endpoint "MUST NOT expose ... stream ID"
        # even while a stream is active -- unlike the authenticated
        # WebSocket `status` message, which MAY include it.
        fixture = build_minimal_public_status()
        fixture["state"] = "streaming"
        schema = oracle.load_schema("public-status")
        schema_check.validate(schema, fixture)
        self.assertNotIn("stream_id", fixture)
        self.assertNotIn("active_stream_id", fixture)


if __name__ == "__main__":
    unittest.main()
