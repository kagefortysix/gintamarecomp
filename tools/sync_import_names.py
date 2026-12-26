#!/usr/bin/env python3
"""Ensure every symbol implemented in src/runtime*.c has its NID in src/import_names_extra.inc."""
import base64
import glob
import hashlib
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parent.parent


def nid(name: str) -> str:
    salt = bytes.fromhex("518d64a635ded8c1e6b039b1c3e55230")
    return base64.b64encode(hashlib.sha1(name.encode("ascii") + salt).digest()[:8][::-1]).decode().rstrip("=").replace("/", "-")


known: set[str] = set()
for rel in ("src/import_names.inc", "src/import_names_extra.inc"):
    txt = (ROOT / rel).read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r'\{"([^"]+)"\s*,\s*"([^"]+)"\}', txt):
        known.add(m.group(1).split("#")[0])

missing: list[tuple[str, str]] = []
seen: set[str] = set()
for fn in sorted(glob.glob(str(ROOT / "src/runtime*.c"))):
    txt = Path(fn).read_text(encoding="utf-8", errors="replace")
    for m in re.finditer(r'\{"([A-Za-z0-9_]+)"\s*,\s*[A-Za-z0-9_]+\}', txt):
        sym = m.group(1)
        if sym in seen:
            continue
        seen.add(sym)
        h = nid(sym)
        if h not in known:
            missing.append((h, sym))

print(f"Found {len(missing)} implemented runtime symbols missing from import_names_extra.inc")
if missing:
    extra = ROOT / "src/import_names_extra.inc"
    lines = [f'{{"{h}","{sym}"}},\n' for h, sym in missing]
    with extra.open("a", encoding="utf-8") as f:
        f.write("/* Auto-synced implemented runtime symbols */\n")
        f.writelines(lines)
    for h, sym in missing:
        print(f"  + {h}  {sym}")
