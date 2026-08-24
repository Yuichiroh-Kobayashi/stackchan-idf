# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Locate and load the read-only D2B oracle repository for cross-checks.

The oracle repository (`Yuichiroh-Kobayashi/Device-to-Browser-Data-
Streaming`) is never vendored into this repository -- it is read only via
the `D2B_ORACLE` environment variable, exactly as the task requires. This
module centralizes that lookup so every test file that needs the oracle's
docs/schemas/test-vectors goes through one place.
"""

from __future__ import annotations

import json
import os
from pathlib import Path

#: Falls back to the exact path this spike was developed and verified
#: against if `$D2B_ORACLE` is not exported in the current shell. Exporting
#: `D2B_ORACLE` always takes precedence.
_DEFAULT_ORACLE_ROOT = "/home/user/yuichiroh-kobayashi/device-to-browser-data-streaming"


def oracle_root() -> Path:
    root = Path(os.environ.get("D2B_ORACLE", _DEFAULT_ORACLE_ROOT))
    if not root.is_dir():
        raise RuntimeError(
            f"D2B oracle repository not found at {root} -- export D2B_ORACLE to point "
            "at a checkout of Yuichiroh-Kobayashi/Device-to-Browser-Data-Streaming"
        )
    return root


def load_schema(name: str) -> dict:
    """Load one `schemas/<name>.schema.json` document from the oracle repo."""

    path = oracle_root() / "schemas" / f"{name}.schema.json"
    with path.open(encoding="utf-8") as handle:
        return json.load(handle)


def load_test_vectors(name: str) -> dict:
    """Load one `test-vectors/<name>.json` document from the oracle repo."""

    path = oracle_root() / "test-vectors" / f"{name}.json"
    with path.open(encoding="utf-8") as handle:
        return json.load(handle)
