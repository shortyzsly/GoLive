/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
namespace common_fps {
/* Written by the renderer, read by the helper that loads it. The marker holds
 * the process and FX_VERSION: a different version needs a restarted console. */
inline constexpr const char* kStagePath = "/system_tmp/golive_effects.stage";
inline constexpr const char* kMarkerPath = "/system_tmp/golive_effects.pid";
}
namespace common_fps::ps5::shellui {
void record_stage(const char* stage) noexcept;
bool initialize_runtime();
void start_threads();
[[noreturn]] void run_forever();
#ifdef GOLIVE_TEST
void test_tick();
#endif
}
