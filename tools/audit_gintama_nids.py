#!/usr/bin/env python3
"""Audit PS4 eboot.bin + PRX NID imports against the bbport runtime."""
import base64
from collections import defaultdict
import glob
import hashlib
import os
from pathlib import Path
import re
import struct
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "scripts"))
import prepare  # noqa: E402


def ps4_nid(name: str) -> str:
    salt = bytes.fromhex("518d64a635ded8c1e6b039b1c3e55230")
    digest = hashlib.sha1(name.encode("ascii") + salt).digest()[:8][::-1]
    return base64.b64encode(digest).decode().rstrip("=").replace("/", "-")


def load_known_names() -> dict[str, str]:
    nid_to_name: dict[str, str] = {}
    for rel in ("src/import_names.inc", "src/import_names_extra.inc"):
        txt = (ROOT / rel).read_text(encoding="utf-8", errors="replace")
        for m in re.finditer(r'\{"([^"]+)"\s*,\s*"([^"]+)"\}', txt):
            nid_to_name[m.group(1).split("#")[0]] = m.group(2)
    return nid_to_name


def scan_bbport_handled() -> tuple[set[str], set[str]]:
    handled_nids: set[str] = set()
    handled_names: set[str] = set()
    patterns = [
        "src/*.c",
        "src/*.h",
        "src/*/*.c",
        "gpu/*.cpp",
        "gpu/*/*.cpp",
        "gpu/*/*/*.cpp",
    ]
    for pat in patterns:
        for fn in glob.glob(str(ROOT / pat)):
            txt = Path(fn).read_text(encoding="utf-8", errors="replace")
            for m in re.finditer(r'runtime_nid_is\s*\([^,]+,\s*"([A-Za-z0-9+\-]{11})"', txt):
                handled_nids.add(m.group(1))
            for m in re.finditer(r'\{\s*"([A-Za-z0-9_]+)"\s*,\s*(?:\([^)]+\)\s*)?[A-Za-z0-9_&]+', txt):
                sym = m.group(1)
                if (
                    sym.startswith(("sce", "pthread", "__", "_"))
                    or sym
                    in {
                        "open", "close", "read", "write", "lseek", "stat", "fstat",
                        "mkdir", "rmdir", "rename", "unlink", "usleep", "sleep",
                        "nanosleep", "clock_gettime", "gettimeofday", "mmap",
                        "munmap", "mprotect", "msync", "getpagesize", "sigaction",
                        "sigprocmask", "sigreturn", "malloc", "free", "realloc",
                        "calloc", "memset", "memcpy", "memmove", "memcmp", "strlen",
                    }
                ):
                    handled_names.add(sym)
                    handled_nids.add(ps4_nid(sym))
            for m in re.finditer(r'!strcmp\s*\([^,]+,\s*"([A-Za-z0-9_]+)"\)', txt):
                sym = m.group(1)
                handled_names.add(sym)
                handled_nids.add(ps4_nid(sym))
            if "resolve" in txt.lower() or "nid" in txt.lower():
                for m in re.finditer(r'"([A-Za-z0-9+\-]{11})"', txt):
                    handled_nids.add(m.group(1))
    return handled_nids, handled_names


def get_imports_exports(path: Path):
    elf, header, ph, _, _ = prepare.parse_self(path.read_bytes())
    dyn = next(p for p in ph if p["type"] == 2)
    dl = next(p for p in ph if p["type"] == 0x61000000)
    blob = elf[dl["offset"] : dl["offset"] + dl["filesz"]]
    tags = defaultdict(list)
    for pos in range(dyn["offset"], dyn["offset"] + dyn["filesz"], 16):
        k, v = struct.unpack_from("<QQ", elf, pos)
        if k == 0:
            break
        tags[k].append(v)
    str_off = tags[0x61000035][0]
    sym_off = tags[0x61000039][0]
    sym_sz = tags[0x6100003F][0]

    def gstr(o: int) -> str:
        s = str_off + o
        return blob[s : blob.index(0, s)].decode("ascii", "replace")

    mod_map = {(v >> 48) & 0xFFFF: gstr(v & 0xFFFFFFFF) for v in tags[0x6100000F]}
    lib_map = {(v >> 48) & 0xFFFF: gstr(v & 0xFFFFFFFF) for v in tags[0x61000019]}
    b64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+-"

    def did(s: str) -> int:
        v = 0
        for c in s:
            v = (v << 6) | b64.index(c)
        return v

    imports = []
    exports = set()
    for pos in range(sym_off, sym_off + sym_sz, 24):
        st_name, st_info, st_other, st_shndx, st_val, st_sz = struct.unpack_from("<IBBHQQ", blob, pos)
        sname = gstr(st_name)
        if "#" not in sname:
            continue
        parts = sname.split("#")
        n = parts[0]
        if st_shndx == 0:
            lid = did(parts[1]) if len(parts) == 3 else -1
            mid = did(parts[2]) if len(parts) == 3 else -1
            imports.append((n, mod_map.get(mid, "?"), lib_map.get(lid, "?")))
        else:
            exports.add(n)
    return imports, exports


def main():
    game_dir = Path(sys.argv[1] if len(sys.argv) > 1 else r"D:\ps4\gintama")
    nid_to_name = load_known_names()
    handled_nids, handled_names = scan_bbport_handled()
    print(
        f"bbport scan: {len(handled_nids)} handled NIDs, "
        f"{len(handled_names)} handled symbol names, {len(nid_to_name)} known names"
    )

    prx_exports: set[str] = set()
    sce_mod = game_dir / "sce_module"
    if sce_mod.is_dir():
        for prx in sorted(sce_mod.glob("*.prx")):
            _, exps = get_imports_exports(prx)
            prx_exports |= exps
            print(f"  PRX {prx.name}: {len(exps)} exports")

    eboot_imports, _ = get_imports_exports(game_dir / "eboot.bin")
    by_mod = defaultdict(lambda: {"bbport": 0, "prx": 0, "missing": []})
    for n, mod, lib in eboot_imports:
        if n in handled_nids:
            by_mod[mod]["bbport"] += 1
        elif n in prx_exports:
            by_mod[mod]["prx"] += 1
        else:
            by_mod[mod]["missing"].append((n, nid_to_name.get(n, "?")))

    tot_bb = sum(v["bbport"] for v in by_mod.values())
    tot_prx = sum(v["prx"] for v in by_mod.values())
    tot_miss = sum(len(v["missing"]) for v in by_mod.values())
    print(f"\n=== {game_dir.name} eboot.bin ({len(eboot_imports)} imports) ===")
    print(f"  Handled by bbport : {tot_bb}")
    print(f"  Exported by PRX   : {tot_prx}")
    print(f"  Missing           : {tot_miss}")
    print("\nBreakdown by module (sorted by missing desc):")
    for mod, v in sorted(by_mod.items(), key=lambda kv: (-len(kv[1]["missing"]), kv[0])):
        print(f"  {mod:28s} | bbport={v['bbport']:3d} | prx={v['prx']:3d} | missing={len(v['missing']):3d}")

    print("\n--- Missing Core Module NIDs (non-NP/network/dialog) ---")
    core_mods = {
        "libSceGnmDriver", "libkernel", "libSceVideoOut", "libScePad",
        "libSceAudioOut", "libSceNgs2", "libSceAvPlayer", "libSceSaveData",
        "libSceUlt", "libSceSystemService", "libSceUserService",
        "libSceRtc", "libSceSysmodule", "libScePlayGo", "libSceAppContentUtil",
    }
    for mod in sorted(core_mods):
        if mod in by_mod and by_mod[mod]["missing"]:
            print(f"\n[{mod}] ({len(by_mod[mod]['missing'])} missing):")
            for n, name in by_mod[mod]["missing"]:
                print(f"  {n}  {name}")


if __name__ == "__main__":
    main()
