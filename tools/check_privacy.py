#!/usr/bin/env python3
"""Fail the build if source code could read or leak console information."""
import re
import sys
from pathlib import Path

IDENTIFIERS = re.compile(
    r"sceNetGetMacAddress|SIOCG\w*HWADDR|SIOCGIFMAC|AF_LINK|sockaddr_dl|sceKernelGetOpenPsId|"
    r"\w*SystemSwVersion|\w*SerialNumber|\w*ConsoleId|getIdps|kern\.sdk_version|kern\.version|"
    r"kern\.osrelease|kern\.hostname|hw\.model|hw\.serial|\buname\s*\(|gethostname", re.I)
VERSION = re.compile(r"kernel_get_fw_version|KERN_SDK_VERSION|sdk_ps5_ver")
OUTPUT = re.compile(r"\bLOG\s*\(|printf|\bputs\s*\(|\bfopen\s*\(|\bwrite\s*\(|\bsend\s*\(")

files = [p for p in sorted(Path(sys.argv[1]).rglob("*")) if p.suffix in (".c", ".h", ".cpp", ".hpp")]
if not files:
    print("privacy check: no source files found", file=sys.stderr)
    sys.exit(2)

bad = 0
for path in files:
    layout = path.name in ("layout.c", "firmware.cpp")
    for number, line in enumerate(path.read_text().splitlines(), 1):
        if IDENTIFIERS.search(line):
            why = "reads a console identifier"
        elif VERSION.search(line) and not layout:
            why = "uses the firmware version outside its own file"
        elif layout and OUTPUT.search(line):
            why = "could output the firmware version"
        else:
            continue
        print(f"{path}:{number}: {why}: {line.strip()}")
        bad = 1
sys.exit(bad)
