#!/usr/bin/env python3
"""Is an extracted ROM the release this port's hook lists were made for? Japan and Korea have no decomp config with
per-module checksums (Europe and USA do: dsd check modules), so the code modules are checked here instead: the SHA-1
of the main ARM9 module, ITCM, DTCM and every overlay, in order, as dsd extracted them.

  release_check.py <decomp checkout> <jp|kr>      exit 0: the right code; 1: not

These are checksums of the game's code, not the code: nothing from the ROM is in this file."""
import hashlib, sys, yaml
from pathlib import Path
KNOWN = {
    "jp": "81ec1517f863a4dc7506b222659fc1588e9d9a5a",
    "kr": "d27d36d32726efd453a0d79514bac7d8a5fd130d",
}
def code_hash(ext: Path) -> str:
    h = hashlib.sha1()
    for f in ("arm9/arm9.bin", "arm9/itcm.bin", "arm9/dtcm.bin"):
        h.update((ext / f).read_bytes())
    for o in sorted(yaml.safe_load((ext / "arm9_overlays/overlays.yaml").read_text())["overlays"], key=lambda o: o["id"]):
        h.update((ext / "arm9_overlays" / o["file_name"]).read_bytes())
    return h.hexdigest()
if __name__ == "__main__":
    root, rel = Path(sys.argv[1]), sys.argv[2]
    got = code_hash(root / "extract" / rel)
    if len(sys.argv) > 3 and sys.argv[3] == "--print": print(got); sys.exit(0)
    sys.exit(0 if got == KNOWN.get(rel) else 1)
