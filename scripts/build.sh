#!/usr/bin/env bash
set -euo pipefail

if (( $# > 1 )) || [[ $# == 1 && $1 != --test-only ]]; then
    printf 'Usage: %s [--test-only]\n' "$0" >&2
    exit 2
fi

root=$(cd -- "$(dirname -- "$0")/.." && pwd)
cd -- "$root"

# Keyboard injection rule: one INPUT_KEYBOARD site in src/, and it sends Left Ctrl only.
python3 -I - src <<'PY'
import re
import sys
from pathlib import Path

TOKEN = re.compile(r'//[^\n]*|/\*.*?\*/|"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', re.S)


def code_only(text):
    # Blank out comments and string/char literals, keeping newlines for line numbers.
    return TOKEN.sub(lambda match: re.sub(r"[^\n]", " ", match[0]), text)


def fail(message):
    sys.exit(f"Source check failed: {message}\n"
             "Keyboard injection must stay a single INPUT_KEYBOARD site sending VK_LCONTROL only.")


sources = sorted(p for p in Path(sys.argv[1]).iterdir() if p.suffix in {".c", ".h"})
sites = []
keys = []
for path in sources:
    code = code_only(path.read_text(encoding="utf-8"))
    def line_of(match):
        return code.count("\n", 0, match.start()) + 1
    for match in re.finditer(r"\bVK_F(?:1[3-9]|2[0-4])\b|\bkeybd_event\b", code):
        fail(f"{path}:{line_of(match)}: forbidden {match[0]}")
    sites += [(path, line_of(match)) for match in re.finditer(r"\bINPUT_KEYBOARD\b", code)]
    # Every wVk member access anywhere in src/, with its right-hand side up to , } or ;.
    keys += [(path, line_of(match), " ".join(match[1].split()))
             for match in re.finditer(r"(?:\.|->)\s*wVk\b([^,};]*)", code)]

if len(sites) != 1:
    where = ", ".join(f"{path}:{line}" for path, line in sites) or "none"
    fail(f"expected exactly 1 INPUT_KEYBOARD site in src/, found {len(sites)} ({where})")
if len(keys) != 1 or not re.fullmatch(r"=\s*VK_LCONTROL", keys[0][2]):
    where = ", ".join(f"{path}:{line}: wVk {rhs}" for path, line, rhs in keys) or "none"
    fail(f"expected exactly 1 wVk assignment in src/, '= VK_LCONTROL', found {len(keys)} ({where})")
print("Source check passed: 1 INPUT_KEYBOARD site in src/ (VK_LCONTROL only)")
PY

mkdir -p build
stage=$(mktemp -d "$root/build/win-keepawake.XXXXXX")
trap 'rm -rf -- "$stage"' EXIT

"${CC:-cc}" -std=c11 -Wall -Wextra -Werror -g -O1 \
    -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer \
    -fno-pie -no-pie -Isrc src/core.c src/config.c tests/test_core.c -o "$stage/test_core"
"$stage/test_core"

if [[ "${1:-}" == --test-only ]]; then
    exit 0
fi

export LC_ALL=C SOURCE_DATE_EPOCH=0
zig=(mise exec zig@0.15.2 -- zig)
objects=()
for source in src/*.c; do
    name=${source##*/}
    object="$stage/${name%.c}.obj"
    "${zig[@]}" cc -target x86_64-windows-gnu -std=c11 -Wall -Wextra -Werror \
        -DUNICODE -D_UNICODE -O2 -c "$source" -o "$object"
    objects+=("$object")
done

llvm-rc /FO "$stage/app.res" resources/app.rc
"${zig[@]}" cc -target x86_64-windows-gnu -static -s -municode \
    -Wl,--subsystem,windows "${objects[@]}" "$stage/app.res" \
    -luser32 -lshell32 -ladvapi32 -lgdi32 -lucrtbase -o "$stage/win-keepawake.exe"
python3 scripts/verify_pe.py "$stage/win-keepawake.exe"

(
    cd -- "$stage"
    sha256sum win-keepawake.exe > win-keepawake.exe.sha256
)
mkdir -p dist
mv -- "$stage/win-keepawake.exe" "$stage/win-keepawake.exe.sha256" dist/
file dist/win-keepawake.exe
(
    cd dist
    sha256sum -c win-keepawake.exe.sha256
    cat win-keepawake.exe.sha256
)
