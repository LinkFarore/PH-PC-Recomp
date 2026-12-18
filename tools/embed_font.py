#!/usr/bin/env python3
"""Writes runtime/src/textfont_data.inc from runtime/data/fonts/RocknRollOne-Latin.ttf (the font the Text font
setting offers, built into the program so no extra file ships). The .ttf is RocknRoll One (SIL Open Font License
1.1, runtime/data/fonts/OFL-RocknRollOne.txt) cut down to Latin letters and punctuation with fontTools:
pyftsubset RocknRollOne-Regular.ttf --unicodes="U+0020-007E,U+00A0-00FF,U+0152-0153,U+2010-2027,U+2030-203A,
U+20AC,U+2122,U+2190-2193,U+2605-2606,U+266A" --layout-features=kern --name-IDs='*' --notdef-outline"""
import pathlib
root = pathlib.Path(__file__).resolve().parent.parent
data = (root / "runtime/data/fonts/RocknRollOne-Latin.ttf").read_bytes()
lines = ["/* RocknRoll One (Latin subset), SIL Open Font License 1.1: runtime/data/fonts/OFL-RocknRollOne.txt.",
         " * Made by tools/embed_font.py from runtime/data/fonts/RocknRollOne-Latin.ttf; don't edit. */",
         f"static const unsigned char k_tf_rocknroll[{len(data)}] = {{"]
for i in range(0, len(data), 24):
    lines.append("    " + ",".join(str(b) for b in data[i:i + 24]) + ",")
lines.append("};")
(root / "runtime/src/textfont_data.inc").write_text("\n".join(lines) + "\n")
print(len(data), "bytes")
