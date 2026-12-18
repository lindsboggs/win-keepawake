#!/usr/bin/env python3
"""Verify the Windows release executable using LLVM's COFF reader."""

import re
import subprocess
import sys
from pathlib import Path


WINDOWS_DLLS = {
    "advapi32.dll",
    "gdi32.dll",
    "kernel32.dll",
    "shell32.dll",
    "ucrtbase.dll",
    "user32.dll",
}


def require(condition, message):
    if not condition:
        raise SystemExit(f"Invalid release executable: {message}")


def verify(path):
    output = subprocess.run(
        ["llvm-readobj", "--file-headers", "--coff-imports", "--coff-resources", path],
        check=True,
        capture_output=True,
        text=True,
    ).stdout
    require("Machine: IMAGE_FILE_MACHINE_AMD64 (0x8664)" in output, "expected AMD64")
    require("Magic: 0x20B" in output, "expected PE32+")
    require("Subsystem: IMAGE_SUBSYSTEM_WINDOWS_GUI (0x2)" in output, "expected Windows GUI")
    require("IMAGE_FILE_EXECUTABLE_IMAGE" in output, "expected executable image")
    require("DelayImportDescriptorSize: 0x0" in output, "unexpected delay imports")

    imports = set(re.findall(r"^  Name: (\S+\.dll)$", output, re.IGNORECASE | re.MULTILINE))
    unexpected = {name.lower() for name in imports} - WINDOWS_DLLS
    require(imports and not unexpected, f"unexpected import table {sorted(unexpected)}")
    require("Symbol: SetThreadExecutionState " in output, "missing Win32 power import")
    user32 = re.search(r"^Import \{\n  Name: USER32\.dll\n([^}]+)\}", output, re.IGNORECASE | re.MULTILINE)
    require(user32 and re.search(r"^  Symbol: SendInput \(", user32[1], re.MULTILINE),
            "missing USER32 SendInput import")
    data = path.read_bytes()
    require(
        "keybd_event" not in output.lower()
        and b"keybd_event" not in data.lower()
        and "keybd_event".encode("utf-16le") not in data.lower(),
        "found legacy keybd_event",
    )
    require("Type: MANIFEST (ID 24)" in output, "missing application manifest")
    require(b'level="asInvoker" uiAccess="false"' in data, "expected asInvoker")
    require(b">PerMonitorV2<" in data, "expected PerMonitorV2")
    require("Type: VERSIONINFO (ID 16)" in output, "missing version info")

    print("PE verified: PE32+ AMD64, Windows GUI (2), asInvoker, PerMonitorV2, version info")
    print(f"Imports: {', '.join(sorted(imports, key=str.lower))}")
    print(f"USER32 SendInput present, legacy keybd_event absent. File size: {len(data):,} bytes")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {sys.argv[0]} <exe>")
    verify(Path(sys.argv[1]))
