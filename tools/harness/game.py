"""Game-state readers for Phantom Hourglass (USA), from the zeldaret/ph decomp."""
from __future__ import annotations

import math
import struct
from dataclasses import dataclass

from emu import Emu

G_GAME = 0x027E0618            # Game: +0 mode id, +0xcc fade control
G_OVERLAYS = 0x027E0900        # OverlayManager: 13 loaded overlay ids
G_MESSAGE = 0x027E0C68         # MessageManager (inline): +4 halts actors / hides item menu
G_MAPMANAGER = 0x027E0E60      # MapManager*: +0 Course*, +4 MapBase*
G_PLAYER = 0x027E0F90          # PlayerBase*
G_PLAYERPOS = 0x027E0F94       # Vec3p (q20.12)
G_PLAYERANGLE = 0x027E0FAC
G_PLAYERCONTROL = 0x027E0FB8   # PlayerControl*
G_PLAYERMANAGER = 0x027E0FBC   # PlayerManager*: +0 max health, +2 health (quarter hearts)

MODES = {0: "load", 1: "startup", 2: "adventure", 3: "fileselect", 4: "wfc", 5: "download", 6: "battle", 7: "contact"}
COURSE_TYPES = {0: "normal", 1: "dungeon", 2: "sea", 3: "ocean-king", 4: "battle"}
# The game's course table (index = destination record course number), read from
# **0x027e0f7c at runtime. boss_pluck is Crayk, boss_ghost the Cubus Sisters,
# boss_last1-3 Bellum.
COURSES = {n: i for i, n in enumerate(['sea', 'sea_minigame', 'sea_fishing', 'sea_salvage', 'ship', 'ship_terry', 'ship_wonder', 'ship_flink', 'ship_fisher', 'ship_hoho', 'ship_guard', 'isle_main', 'isle_pluck', 'isle_flame', 'isle_wind', 'isle_water', 'isle_power', 'isle_wisdom', 'isle_wisdom2', 'isle_torii', 'isle_hidari', 'isle_myou', 'isle_wizard', 'isle_shrine', 'isle_small1', 'isle_small2', 'isle_small3', 'isle_small5', 'dngn_flame', 'dngn_wind', 'dngn_pluck', 'dngn_water', 'dngn_power', 'dngn_wisdom', 'dngn_wisdom2', 'dngn_wisdom3', 'dngn_wisdom4', 'dngn_main', 'dngn_main_f', 'dngn_first', 'dngn_torii', 'dngn_ghost', 'boss_wind', 'boss_flame', 'boss_pluck', 'boss_water', 'boss_power', 'boss_wisdom', 'boss_ghost', 'boss_last1', 'boss_last2', 'boss_last3', 'demo_op', 'demo_title', 'demo_end', 'demo_chase', 'seatest', 'wmtest2', 'player_dngn', 'enemytest', 'eventtest', 'roomtest', 'battle00', 'battle01', 'battle02', 'battle03', 'battle04', 'battle05', 'battle06', 'battle07', 'battle11'])}

OVERLAY_NAMES = {4: "load", 8: "gamestart", 9: "adventure", 10: "fileselect", 11: "wfc", 12: "battle",
                 13: "contact", 14: "land", 15: "sea", 16: "startup", 17: "dungeon", 18: "overworld"}


def in_ram(a: int) -> bool:
    return 0x02000000 <= a < 0x02400000


@dataclass
class State:
    frame: int
    mode: str
    overlays: list[int]
    course: str
    course_type: str
    map_xy: tuple[int, int]
    pos: tuple[float, float, float]        # world units (q20 / 4096)
    angle: int
    health: int
    max_health: int
    halted: bool                           # a message/cutscene halts actors
    has_player: bool
    bright: int                            # screen fade: 0 = none, +-16 = white/black

    def short(self) -> str:
        return (f"f{self.frame} {self.mode} {self.course or '-'}({self.course_type}) map{self.map_xy} "
                f"pos=({self.pos[0]:.1f},{self.pos[1]:.1f},{self.pos[2]:.1f}) hp={self.health}/{self.max_health}"
                f"{' halted' if self.halted else ''}{f' fade={self.bright}' if self.bright else ''}")


def read(e: Emu) -> State:
    mode = e.u32(G_GAME)
    ov = list(struct.unpack("<13i", e.peek(G_OVERLAYS, 52)))
    course, ctype, mxy = "", "", (0, 0)
    mm = e.u32(G_MAPMANAGER)
    if in_ram(mm):
        c = e.u32(mm)
        if in_ram(c):
            raw = e.peek(c, 0x20)
            ctype = COURSE_TYPES.get(struct.unpack_from("<i", raw, 4)[0], "?")
            course = raw[0xC:0x1C].split(b"\0")[0].decode("latin1", "replace")
            mxy = (raw[0x1C], raw[0x1D])
    player = e.u32(G_PLAYER)
    x, y, z = struct.unpack("<3i", e.peek(G_PLAYERPOS, 12))
    hp, mhp = 0, 0
    pm = e.u32(G_PLAYERMANAGER)
    if in_ram(pm):
        mhp, hp = struct.unpack("<HH", e.peek(pm, 4))
    halted = e.peek(G_MESSAGE + 4, 1) not in (b"\0", b"")
    bright = e.s32(G_GAME + 0xCC + 8)
    if course and not all(ch.isalnum() or ch == "_" for ch in course):
        course, ctype = "", ""
    return State(e.frame, MODES.get(mode, f"?{mode}"), ov, course, ctype, mxy,
                 (x / 4096, y / 4096, z / 4096), e.u16(G_PLAYERANGLE), hp, mhp, halted, in_ram(player), bright)


@dataclass
class Touch:
    x: int
    y: int
    dist: float      # pixels from the touch point to Link
    angle: int       # direction from Link to the touch point: 0 = down, 0x4000 = right

    @property
    def link_screen(self) -> tuple[float, float]:
        a = self.angle / 65536 * 2 * math.pi
        return self.x - self.dist * math.sin(a), self.y - self.dist * math.cos(a)


def touch_info(e: Emu) -> Touch | None:
    pc = e.u32(G_PLAYERCONTROL)
    if not in_ram(pc):
        return None
    raw = e.peek(pc, 0x70)
    tx, ty = struct.unpack_from("<ii", raw, 0x10)
    dist = struct.unpack_from("<i", raw, 0x58)[0] / 4096
    ang = struct.unpack_from("<H", raw, 0x6A)[0]
    return Touch(tx, ty, dist, ang)
