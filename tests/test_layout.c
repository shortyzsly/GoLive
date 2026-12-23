/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../src/layout.h"
#include <assert.h>
#include <stdio.h>

static uint32_t fake_version;
uint32_t kernel_get_fw_version(void) { return fake_version; }

static unsigned size_of(uint32_t v) { const capture_layout *l = layout_for(v); return l ? l->request_size : 0; }

int main(void) {
  assert(size_of(0x03200004) == 0x218);
  assert(size_of(0x04510001) == 0x230);
  assert(size_of(0x05500008) == 0x298);
  assert(size_of(0x06020004) == 0x2a8);
  assert(size_of(0x09200005) == 0x2b0);
  assert(size_of(0x10010000) == 0x2b8);
  assert(size_of(0x11600005) == 0x2e0);
  assert(size_of(0x13200006) == 0x2e0);
  assert(size_of(0x14230000) == 0x2e8);
  /* Same family, not measured themselves. */
  assert(size_of(0x07610001) == 0x2a8);
  assert(size_of(0x12020003) == 0x2e0);
  assert(!layout_for(0x12020003)->init);
  /* Unknown versions and other builds of exact-only versions are refused. */
  assert(!layout_for(0) && !layout_for(0x09000000) && !layout_for(0x14000000));
  assert(!layout_for(0x05500009) && !layout_for(0x13200007) && !layout_for(0x14230001));
  /* These open only without the firmware's own starting values. */
  assert(!layout_for(0x09400008)->init && !layout_for(0x05500008)->init);
  assert(!layout_for(0x04030000)->init && !layout_for(0x04500005)->init && !layout_for(0x11000043)->init);
  assert(layout_for(0x11600005)->init);

  unsigned found = 0;
  for (uint32_t major = 1; major < 0x20; major++)
    for (uint32_t rest = 0; rest < 0x1000000; rest += (rest & 0xffff) == 0x50 ? 0xffb0 : 1) {
      const capture_layout *l = layout_for(major << 24 | rest);
      if (!l) continue;
      found++;
      assert(l->request_size <= LAYOUT_MAX_REQUEST);
      assert(l->rate + l->rate_size <= l->image && l->image + l->image_size <= l->request_size);
      assert(l->paste + 0x88 == l->mode && l->mode + 4 == l->color);
      assert(l->color + (l->long_tail ? 0x24 : 0x14) <= l->request_size);
      for (size_t i = 0; i < l->init_count; i++)
        assert(l->init[i].size <= 16 && l->init[i].offset + l->init[i].size <= l->request_size);
    }
  assert(found > 28);

  fake_version = 0x11600005;
  assert(layout_current() == layout_for(0x11600005));
  fake_version = 0;
  assert(!layout_current());
  puts("layout: ok");
}
