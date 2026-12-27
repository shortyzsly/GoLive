#!/usr/bin/env python3
"""Download one file and keep it only if its SHA-256 matches."""
import hashlib
import os
import subprocess
import sys

url, want, target = sys.argv[1:]
part = target + ".part"
os.makedirs(os.path.dirname(target) or ".", exist_ok=True)
# curl, because the macOS system Python has no certificate store of its own.
subprocess.run(["curl", "-fsSL", "--proto", "=https", "--retry", "3", "-o", part, url], check=True)
with open(part, "rb") as f:
    got = hashlib.sha256(f.read()).hexdigest()
if got != want:
    os.remove(part)
    sys.exit(f"{url}: checksum is {got}, expected {want}")
os.replace(part, target)
