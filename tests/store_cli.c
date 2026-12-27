/* SPDX-License-Identifier: GPL-3.0-or-later
 * Test tool: prints what is saved in DIR, decrypted. */
#include "../src/store.c"

int main(int argc, char **argv) {
  static settings s;
  static char text[MAX_TEXT];
  (void)argc;
  if (store_load(argv[1], &s) || !to_text(&s, text)) return 1;
  fputs(text, stdout);
}
