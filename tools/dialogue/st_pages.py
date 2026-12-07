"""Spirit Tracks: list message pages with the CRC dialogue.c computes, to write rules.

    python3 st_pages.py <dir with the ROM's English/Message/*.bmg> [word ...]

Prints "@ st:<file> <msg> <page> <crc>" and the page (codes as {hex}) for every page whose
message contains one of the words (default: the DS-wording list). Reads the player's own
extracted files; nothing from them goes into the port."""
import glob, os, struct, sys, zlib

WORDS = ["stylus", "touch", "tap", "microphone", "mic ", "mic.", "game card", "nintendo ds", " ds", "power off",
         "close the", "blow", "slide", "screen", "l button", "r button", "draw", "icon", "wireless"]

def messages(path):
    d = open(path, 'rb').read()
    nsec = struct.unpack('<I', d[12:16])[0]; o = 0x20; secs = {}
    for _ in range(nsec):
        secs[d[o:o+4]] = o; o += struct.unpack('<I', d[o+4:o+8])[0]
    io = secs[b'INF1']; n, esz = struct.unpack('<HH', d[io+8:io+12]); dat = secs[b'DAT1'] + 8
    for i in range(n):
        p = dat + (struct.unpack('<I', d[io+16+i*esz:io+20+i*esz])[0] & ~1)
        units = []
        while True:
            v = struct.unpack('<H', d[p:p+2])[0]
            if v == 0: break
            if v == 0x1A:
                ln = max(d[p+2], 4); units.append(('code', d[p:p+ln])); p += (ln + 1) & ~1; continue
            units.append(('ch', v)); p += 2
        yield i, units

def lines(units):
    out = [[]]
    for u in units:
        if u == ('ch', 10): out.append([])
        else: out[-1].append(u)
    return out

def page_crc(lines3):
    b = b''
    for li, ln in enumerate(lines3):
        if li: b += struct.pack('<H', 10)
        for kind, v in ln:
            if kind == 'ch': b += struct.pack('<H', v)
            else: b += ('{' + v[2:].hex() + '}').encode('utf-16-le')
    return zlib.crc32(b) & 0xFFFFFFFF

def text(ln):
    return ''.join(chr(v) if k == 'ch' else '{' + v[2:].hex() + '}' for k, v in ln)

if __name__ == '__main__':
    words = [w.lower() for w in sys.argv[2:]] or WORDS
    for f in sorted(glob.glob(os.path.join(sys.argv[1], '*.bmg'))):
        name = os.path.basename(f)[:-4]
        for i, units in messages(f):
            ls = lines(units)
            full = ' '.join(text(l) for l in ls).lower()
            if not any(w in full for w in words): continue
            for pg in range((len(ls) + 2) // 3):
                l3 = ls[pg*3:pg*3+3]
                print(f"@ st:{name} {i} {pg} {page_crc(l3):08x}")
                for l in l3: print("   |" + text(l))
            print()
