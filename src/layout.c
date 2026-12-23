/* SPDX-License-Identifier: GPL-3.0-or-later
 * The only file allowed to look at the firmware version. It turns it into a
 * capture layout straight away and keeps no copy. */
#include "layout.h"
#include "layout_tables.h"

uint32_t kernel_get_fw_version(void); /* payload SDK */

const capture_layout *layout_for(uint32_t version) {
  /* Builds that were measured themselves. [0]: opens only without the
   * firmware's own starting values. */
  switch (version) {
    case 0x03200004: return &layout_218[1];
    case 0x04030000: case 0x04500005: return &layout_230[0];
    case 0x04000042: case 0x04510001: return &layout_230[1];
    case 0x05500008: return &layout_298[0];
    case 0x05000040: case 0x05100023: return &layout_298[1];
    case 0x06020004: case 0x07200005: case 0x08400005: return &layout_2a8[1];
    case 0x09400008: return &layout_2b0[0];
    case 0x09200005: case 0x09600004: return &layout_2b0[1];
    case 0x10010000: case 0x10600006: return &layout_2b8[1];
    case 0x11000043: return &layout_2e0[0];
    case 0x11200005: case 0x11400005: case 0x11600005: case 0x12000043:
    case 0x12400009: case 0x12700001: case 0x13000040: case 0x13200006:
      return &layout_2e0[1];
    case 0x13420000: case 0x13600007: case 0x14230000: return &layout_2e8[1];
  }
  /* Releases known to share a measured family's layout. */
  switch (version >> 16) {
    case 0x0602: case 0x0650: case 0x0700: case 0x0701: case 0x0720: case 0x0740:
    case 0x0760: case 0x0761: case 0x0800: case 0x0820: case 0x0840:
      return &layout_2a8[0];
    case 0x0920: case 0x0940: return &layout_2b0[0];
    case 0x1001: case 0x1020: case 0x1040: case 0x1060: return &layout_2b8[0];
    case 0x1140: case 0x1160: case 0x1200: case 0x1202: case 0x1220: case 0x1240:
    case 0x1260: case 0x1270: return &layout_2e0[0];
    case 0x1340: case 0x1342: case 0x1360: return &layout_2e8[0];
  }
  return NULL;
}

const capture_layout *layout_current(void) { return layout_for(kernel_get_fw_version()); }
