"""Original 16x16 HUD icons for the port (drawn here, not taken from the game).
Run: python3 tools/hud/icons.py  -> runtime/src/hud_icons.h (+ a preview PNG with --preview PATH)."""
import sys, pathlib

PAL = {
    '.': None,
    'k': 0x2A1E14, 'p': 0xEAD9A6, 's': 0xC4AA70, 'r': 0xC8392E, 'g': 0x6FA54A,
    'w': 0x9A6234, 'W': 0x6B4020, 'y': 0xF0C040, 'Y': 0xB8862A,
    'm': 0x8E99A8, 'l': 0xDCE3EC, 'd': 0x4A5260,
    'b': 0x3A8AD8, 'B': 0x1F5FA8, 'c': 0xBEE6FF, 'o': 0xFF8A30, 'e': 0xFFFFFF, 'n': 0x101418,
}

ICONS = {
# a ship's wheel: rim, eight spokes with handles, gold hub
'wheel': [
".......WW.......",
"...W...ww...W...",
"....WWwwwwWW....",
"...WwwkwwkwwW...",
"...wwk.ww.kww...",
"..Wwk..ww..kwW..",
"WWwwwwwyywwwwwWW",
"WWwwwwyYYywwwwWW",
"..Wwk..ww..kwW..",
"...wwk.ww.kww...",
"...WwwkwwkwwW...",
"....WWwwwwWW....",
"...W...ww...W...",
".......WW.......",
"................",
"................"],
# an anchor: ring, stock, shank, curved arms with flukes
'anchor': [
"......kkkk......",
".....kllllk.....",
".....kl..lk.....",
"......kmmk......",
"...kkkkmmkkkk...",
"...klllmmlllk...",
"...kkkkmmkkkk...",
"......kmmk......",
"......kmmk......",
".kk...kmmk...kk.",
"klmk..kmmk..kmlk",
".kmmk.kmmk.kmmk.",
"..kmmkkmmkkmmk..",
"...kmmmmmmmmk...",
"....kkkkkkkk....",
"................"],
# a cannon on a wheel, a ball leaving with a flash
'cannon': [
"................",
"...........oy...",
"..........oyyo..",
"......nnnn.yo...",
".....nddddnn....",
"....nddddddn....",
"...nddddddn.....",
"..nddddddn......",
".nddddddn.......",
".nddddWWWW......",
"..nddWwwwwW.....",
"...nWwkkkwW.....",
"...Wwk.y.kwW....",
"...Wwk...kwW....",
"....WwkkkwW.....",
".....WWWWW......"],
# a jump: an arrow arcing up out of the waves
'jump': [
"......kkk.......",
".....kyyyk......",
"....kyyyyyk.....",
"...kyyyyyyyk....",
"..kkkkyyykkkk...",
".....kyyyk......",
".....kyyyk......",
".....kyyyk......",
".....kyyyk......",
"......kkk.......",
"................",
".cc....cc....cc.",
"cbbc..cbbc..cbbc",
"bbbbccbbbbccbbbb",
"BBbbbbBBbbbbBBbb",
"BBBBBBBBBBBBBBBB"],
# the camera turning round: an eye between two curved arrows
'camera': [
"................",
"....kkkkkkk.....",
"...k.......kk...",
"..k..........k..",
".kk...........k.",
"kkkk.........kkk",
".kk...kkkk....k.",
"....kkeeeekk....",
"...keeennneek...",
"....kkeeeekk....",
".k....kkkk...kk.",
"kkk.........kkkk",
".k...........kk.",
"..k..........k..",
"...kk.......k...",
".....kkkkkkk....",],
# the stick: a thumbstick seen from above, arrows round it
'stick': [
"................",
".......k........",
"......kyk.......",
".....kkkkk......",
"................",
"..k..kkkkk..k...",
".kk.kmmmmmk.kk..",
"kyk.kmlllmk.kyk.",
".kk.kmlllmk.kk..",
"..k.kmmmmmk.k...",
".....kkkkk......",
"................",
".....kkkkk......",
"......kyk.......",
".......k........",
"................"],
}

def _map_icon():
    # a tri-fold map: three panels (light, shaded, light), a green island, a dotted
    # route from the bottom-left to a red X
    g = [['.'] * 16 for _ in range(16)]
    for y in range(2, 14):
        for x in range(1, 15):
            edge = y in (2, 13) or x in (1, 14)
            g[y][x] = 'k' if edge else ('s' if 6 <= x <= 9 else 'p')
    for x in (5, 10):
        for y in range(3, 13): g[y][x] = 'Y'
    for (x, y) in [(3,4),(4,4),(2,5),(3,5),(4,5),(3,6),(7,4),(8,4),(8,5)]: g[y][x] = 'g'
    for (x, y) in [(3,11),(5,10),(7,10),(8,8),(10,7)]: g[y][x] = 'r'
    for (x, y) in [(11,4),(13,4),(12,5),(11,6),(13,6)]: g[y][x] = 'r'
    return ["".join(r) for r in g]

ICONS = {'map': _map_icon(), **ICONS}

def rgba(c):
    return 0 if c is None else (0xFF000000 | c)

def emit(out):
    lines = ["/* Original 16x16 HUD icons (tools/hud/icons.py; drawn for the port). ARGB, 0 = clear. */", "#pragma once", ""]
    names = list(ICONS)
    for n, rows in ICONS.items():
        assert len(rows) == 16 and all(len(r) == 16 for r in rows), n
        px = [rgba(PAL[ch]) for r in rows for ch in r]
        lines.append(f"static const unsigned int k_icon_{n}[256] = {{")
        for i in range(0, 256, 8): lines.append("    " + ", ".join(f"0x{v:08X}u" for v in px[i:i + 8]) + ",")
        lines.append("};")
    lines.append("enum { " + ", ".join(f"ICON_{n.upper()}" for n in names) + ", ICON_COUNT };")
    lines.append("static const unsigned int *const k_icons[ICON_COUNT] = { " + ", ".join(f"k_icon_{n}" for n in names) + " };")
    pathlib.Path(out).write_text("\n".join(lines) + "\n")

def preview(path):
    from PIL import Image
    n = len(ICONS); sc = 8
    im = Image.new('RGBA', (n * 18 * sc, 18 * sc), (60, 70, 90, 255))
    for k, rows in enumerate(ICONS.values()):
        for y, r in enumerate(rows):
            for x, ch in enumerate(r):
                c = PAL[ch]
                if c is None: continue
                for dy in range(sc):
                    for dx in range(sc):
                        im.putpixel(((k * 18 + 1 + x) * sc + dx, (1 + y) * sc + dy), ((c >> 16) & 255, (c >> 8) & 255, c & 255, 255))
    im.save(path)

if __name__ == "__main__":
    root = pathlib.Path(__file__).resolve().parents[2]
    emit(root / "runtime/src/hud_icons.h")
    if "--preview" in sys.argv: preview(sys.argv[sys.argv.index("--preview") + 1])
