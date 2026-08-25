// SPDX-FileCopyrightText: 2026 Kenta IDA <fuga@fugafuga.org>
// SPDX-License-Identifier: BSL-1.0

#pragma once

namespace stackchan::app {

// Test-only S2-B physical instrumentation. When mic_lip_mode is false this
// logs S2B_PROBE_NOT_APPLICABLE once and creates no task.
void start_pcm_tap_physical_probe(bool mic_lip_mode);

} // namespace stackchan::app
