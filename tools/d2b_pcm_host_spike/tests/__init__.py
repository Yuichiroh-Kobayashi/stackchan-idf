# SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
# SPDX-License-Identifier: BSL-1.0
"""Test package bootstrap: make `d2b_pcm` importable regardless of how the
test runner was invoked (``-t`` top-level dir, plain ``python3 -m unittest
discover``, or running one file directly)."""

import sys
from pathlib import Path

_TESTS_DIR = Path(__file__).resolve().parent
_PACKAGE_ROOT = _TESTS_DIR.parent
for _extra in (_PACKAGE_ROOT, _TESTS_DIR):
    if str(_extra) not in sys.path:
        sys.path.insert(0, str(_extra))
