"""Glyph advance widths from an NFTR font (the dialogue font, read from the ROM)."""
import struct
def load_bytes(d):
    assert d[:4]==b'RTFN', d[:4]
    hsz=struct.unpack_from('<H',d,0xC)[0]
    o=hsz; secs={}
    while o < len(d):
        tag=d[o:o+4]; sz=struct.unpack_from('<I',d,o+4)[0]
        secs.setdefault(tag,[]).append(o)
        if sz==0: break
        o+=sz
    # FINF
    f=secs[b'FNIF'][0]
    lh=d[f+9]; dflt_w=d[f+0xC:f+0xF]
    cglp,cwdh,cmap=struct.unpack_from('<III',d,f+0x10)
    # CWDH chain
    widths={}
    p=cwdh-8
    while p>0:
        first,last,nxt=struct.unpack_from('<HHI',d,p+8)
        for i in range(last-first+1):
            widths[first+i]=d[p+0x10+i*3:p+0x13+i*3]
        p=nxt-8 if nxt else 0
    cmapd={}
    p=cmap-8
    while p>0:
        a,b,typ,_,nxt=struct.unpack_from('<HHHHI',d,p+8)
        q=p+0x14
        if typ==0:
            off=struct.unpack_from('<H',d,q)[0]
            for c in range(a,b+1): cmapd[c]=off+c-a
        elif typ==1:
            for c in range(a,b+1):
                g=struct.unpack_from('<H',d,q+2*(c-a))[0]
                if g!=0xFFFF: cmapd[c]=g
        else:
            n=struct.unpack_from('<H',d,q)[0]
            for k in range(n):
                c,g=struct.unpack_from('<HH',d,q+2+4*k); cmapd[c]=g
        p=nxt-8 if nxt else 0
    adv={c:widths[g][2] if g in widths else dflt_w[2] for c,g in cmapd.items()}
    return adv
