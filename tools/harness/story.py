#!/usr/bin/env python3
"""Story-state helpers: reach places of the game that need story progress, by playing there
with the port's own controls (no flag editing), and keep the result as a save state for
quick tests. First one: the Goron Temple with Gongoron joined.

    python3 tools/harness/story.py gongoron        # dungeon5.sav -> build/states/goron_b1_joined.phst

  join_gongoron(e)   Goron Temple B1 (dngn_power map 1): walk into Gongoron's call (power 115-123),
                     then beat the Hinox as a player does: wait until it looks at Link, an arrow in
                     the eye (item button held to aim, let go to shoot), the sword while it is dazed;
                     Link starts on its west side so a throw lands on the floor, not in the quicksand.
                     Link's health is topped up between blows (PlayerBase +0x0a is the record that
                     counts while Gongoron travels with him; PlayerManager +2 is not).
  after_hinox(e)     back to Gongoron: his thanks, and the switch button appears (power 119-122).
  keep_state / boot_state   a save state kept in build/states/ (PH_STATEFILES=1 is set for you;
                     a state only loads in the build that made it).
Facts used: the Hinox is HNKS, its health Actor +0x120 (50); Gongoron waiting is GRMG (cat 5).
"""
from __future__ import annotations
import math, os, struct, sys
from pathlib import Path
sys.path.insert(0, str(Path(__file__).resolve().parent))
from emu import Emu, ROOT          # noqa: E402
import actions, game               # noqa: E402
os.environ.setdefault("PH_STATEFILES", "1")
SAVES = ROOT / "build/saves"


def boot(save: str = "dungeon5.sav", slot: int = 1, canvas=(1600, 900)) -> Emu:
    e = Emu("port", SAVES / save, wide="16:9", single=True)
    actions.boot_to_file_select(e)
    actions.load_file(e, slot, wait=False)
    e.run(600)
    try:
        actions.wait_for_control(e, timeout=900)
    except Exception:
        pass
    if canvas:
        e.cmd("canvas %d %d" % canvas); e.run(2)
    return e


def st(e): return game.read(e).short()
def msg(e): return e.cmd("msgid")
def ui(e): return e.u32(0x027E077C)
def pos3(e): return [v / 4096 for v in struct.unpack("<iii", e.peek(0x027E0F94, 12))]
def press(e, name, after=30, hold=3):
    e.cmd(f"assist {name} 1"); e.run(hold); e.cmd(f"assist {name} 0"); e.run(after)
def actor_list(e):
    am = e.u32(0x027E0FE4); n = e.u16(am); tab = e.u32(am + 0x10); out = []
    for i in range(min(n, 512)):
        a = e.u32(tab + 4 * i)
        if not (0x02000000 <= a < 0x02400000):
            continue
        cc = e.u32(a + 4).to_bytes(4, "little").decode("latin1")
        out.append((a, cc, e.peek(a + 0x12C, 1)[0], struct.unpack("<iii", e.peek(a + 0x48, 12))))
    return out
def who(e) -> str:
    """'gongoron' or 'link': gPlayerControlData (027E0FCC) is Link's record (*(*027E0FD8)) or not"""
    return "gongoron" if e.u32(0x027E0FCC) != e.u32(e.u32(0x027E0FD8)) else "link"


def settle(e):
    for t in range(40):
        e.run(30); s = game.read(e)
        if s.mode == 'adventure' and s.has_player and not s.bright: return
def walk(e, tx, tz, n=60, stop_msg=True):
    for i in range(n):
        p = pos3(e); dx, dz = tx-p[0], tz-p[2]; d = math.hypot(dx, dz)
        if d < 0.5: break
        e.cmd('assist walk_x %.2f' % (dx/d)); e.cmd('assist walk_y %.2f' % (dz/d)); e.run(8)
        if stop_msg and msg(e) != 'ok none': break
    e.cmd('assist walk_x 0'); e.cmd('assist walk_y 0')
def talk_out(e, n=40, log=print):
    quiet = 0
    for i in range(n):
        e.run(20); m = msg(e)
        if m != 'ok none': press(e, 'action', after=10); quiet = 0; log('  msg', m)
        else:
            quiet += 1
            if quiet > 4 and not game.read(e).halted: break
def find(e, code):
    for a, cc, cat, p in actor_list(e):
        if cc[::-1] == code: return a
def apos(e, a): return [v/4096 for v in struct.unpack('<iii', e.peek(a+0x48, 12))]
def face(e, tx, tz, n=3):
    p = pos3(e); dx, dz = tx-p[0], tz-p[2]; d = math.hypot(dx, dz) or 1
    e.cmd('assist walk_x %.2f' % (dx/d)); e.cmd('assist walk_y %.2f' % (dz/d)); e.run(n)
    e.cmd('assist walk_x 0'); e.cmd('assist walk_y 0'); return d
def heal(e):
    """the Developer page's refill, plus Link's own health record (PlayerBase +0x0a), which is
    the one that counts while Gongoron travels with him"""
    e.cmd('dev refill')
    pl = e.u32(0x027E0FC8); pm = e.u32(0x027E0FBC)
    if 0x02000000 <= pl < 0x02400000 and 0x02000000 <= pm < 0x02400000:
        e.poke(pl + 0x0a, e.peek(pm, 2))
def hinox_facing_err(e, h):
    hp = apos(e, h); p = pos3(e)
    want = math.degrees(math.atan2(p[0]-hp[0], p[2]-hp[2])) % 360
    return (e.u16(h+0x78) * 360 / 65536 - want + 540) % 360 - 180
def fight_hinox(e, log=print, rounds=60, D=None, weak=False):
    """As a player would: wait until the Hinox looks at Link, an arrow in the eye (the item
    button held to aim, let go to shoot), then the sword while it is dazed. Link starts WEST of
    it so a throw lands on the floor, not in the quicksand. Actor +0x120 = health (50)."""
    e.cmd('dev equip 3')
    h = find(e, 'HNKS')
    e.cmd('teleport -1.5 0 -13.5'); e.run(20)
    for k in range(rounds):
        for w in range(60):
            if find(e, 'HNKS') != h: break
            heal(e); e.run(4)
            if abs(hinox_facing_err(e, h)) < 25: break
        if find(e, 'HNKS') != h: log('hinox gone after round', k); return True
        hp = apos(e, h); face(e, hp[0], hp[2], 2)
        # (held 30 frames: the bow is drawn while held and the arrow flies on release; with the shot ~30 frames after
        # release, as before 2026-12-21, 14 frames were enough)
        e.cmd('assist item 1'); e.run(30); e.cmd('assist item 0'); e.run(30)
        for i in range(16):
            if find(e, 'HNKS') != h: break
            hp = apos(e, h); q = pos3(e); d = math.hypot(hp[0]-q[0], hp[2]-q[2])
            face(e, hp[0], hp[2], 8 if d > 1.6 else 1)
            press(e, 'slash', after=10); heal(e)
        log('round', k, st(e), 'hinox health', e.s16(h+0x120) if find(e, 'HNKS') == h else 'gone')
        if D: e.shots(D/f'hinox{k}.png')
        if msg(e) != 'ok none': talk_out(e, log=log)
        hp = apos(e, h); q = pos3(e)   # step back west
        for j in range(8):
            q = pos3(e); dx, dz = max(-3.5, hp[0]-5)-q[0], hp[2]-q[2]; dd = math.hypot(dx, dz) or 1
            e.cmd('assist walk_x %.2f' % (dx/dd)); e.cmd('assist walk_y %.2f' % (dz/dd)); e.run(5)
        e.cmd('assist walk_x 0'); e.cmd('assist walk_y 0')
    return find(e, 'HNKS') != h
def join_gongoron(e, log=print, D=None, weak=False):
    e.cmd('goto 32 1 0'); settle(e); e.run(60)
    e.cmd('teleport 5.5 0 -12'); e.run(30)
    walk(e, 12.5, -13)
    talk_out(e, log=log)
    return fight_hinox(e, log=log, D=D, weak=weak)

def after_hinox(e, log=print):
    """back to Gongoron: his thanks and the swap button (messages power 119-122)"""
    for tx, tz in [(3.0, -14.0), (6.5, -14.5), (10.5, -13.5)]:
        walk(e, tx, tz, n=40)
        if msg(e) != 'ok none': break
    talk_out(e, n=60, log=log)

STATES = Path(os.environ.get('PH_STATES', ROOT / 'build/states'))   # (save states hold game memory: never committed)
def keep_state(e, name, slot=9):
    r = e.cmd(f'state save {slot}'); e.run(2)
    src = e.tmp / 'states' / f'slot-{slot}.phst'
    import shutil; shutil.copy(src, STATES / f'{name}.phst'); return r
def boot_state(name, save='dungeon5.sav', slot=9):
    """a fresh run of the port, then a kept save state (it holds game memory: build/states, never committed)"""
    e = boot(save)
    (e.tmp / 'states').mkdir(exist_ok=True)
    import shutil; shutil.copy(STATES / f'{name}.phst', e.tmp / 'states' / f'slot-{slot}.phst')
    r = e.cmd(f'state load {slot}'); e.run(30)
    if not r.startswith('ok'): raise RuntimeError(r)
    return e


if __name__ == "__main__":
    if sys.argv[1:] == ["gongoron"]:
        STATES.mkdir(parents=True, exist_ok=True)
        e = boot("dungeon5.sav")
        ok = join_gongoron(e, log=lambda *a: None)
        after_hinox(e, log=lambda *a: None); e.run(30)
        print("joined" if ok else "the Hinox fight didn't end", keep_state(e, "goron_b1_joined"), st(e))
        e.close()
    else:
        raise SystemExit(__doc__)
