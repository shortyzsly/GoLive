#!/usr/bin/env python3
"""Fail the build if an ELF needs more than the basic system libraries to start.

The SDK ends a payload without a word when one of these can't be loaded, before
main() runs. Anything else is loaded by main() itself, which can report it."""
import re
import subprocess
import sys

BASIC = {"libkernel_web.sprx", "libSceLibcInternal.sprx", "libSceNet.sprx"}
readelf, elf = sys.argv[1:]
out = subprocess.run([readelf, "-d", elf], capture_output=True, text=True, check=True).stdout
needed = set(re.findall(r"\(NEEDED\).*\[(.+)\]", out))
if not needed or needed - BASIC:
    sys.exit(f"{elf}: must start with only {sorted(BASIC)}, but needs {sorted(needed)}")
