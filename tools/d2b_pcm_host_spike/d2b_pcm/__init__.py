# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Host-only spike library that fixes the D2B `pcm-audio` v0.1 wire contract.

This package is deliberately independent of any ESP-IDF / firmware runtime
code. It exists so a *future* firmware implementation has an executable,
tested specification of:

- the 32-byte common binary envelope + PCM payload layout (`frame.py`),
- the anchor + rational-derivation timestamp formula, and the STREAM_END
  frame's distinct timestamp/sequence rule (`timing.py`),
- the discontinuity / cause-flag / sequence-gap policy, including the
  "unknown-duration pause must end the stream" rule (`gap_policy.py`),
- per-stream continuity across a sequence of binary frames (`pcm_session.py`),
- the control-plane state machine hello/welcome/.../stream_stopped
  (`control_session.py`).

Nothing in this package talks to real hardware, a real WebSocket, or a real
clock. `anchor_timestamp_us` and every other timestamp are caller-supplied
throughout -- this package fixes the *wire contract*, not the device clock
source a future firmware layer will use to obtain them.

Normative reference: the `Device-to-Browser-Data-Streaming` protocol
repository (`docs/protocol-v0.1.md`, `docs/profiles/pcm-audio-v0.1.md`,
`docs/error-and-gap-semantics.md`, `schemas/*.schema.json`). That repository
is read-only reference material and is never vendored here -- see this
directory's README.md for how tests locate it via `$D2B_ORACLE`.
"""
