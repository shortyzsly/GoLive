/* SPDX-License-Identifier: GPL-3.0-or-later
 * The only file here allowed to look at the firmware version. It chooses how
 * the system interface may be patched and is never kept, logged or sent. */
#include "firmware.hpp"
extern "C" std::uint32_t kernel_get_fw_version(void); /* payload SDK */
std::uint32_t common_fps::ps5::firmware_version() noexcept { return kernel_get_fw_version(); }
