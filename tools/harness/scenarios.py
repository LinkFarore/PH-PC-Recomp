"""Playtest scenarios. Each is a function (emu, ck) -> None that plays part of the
game; ck(name) records a checkpoint (state + screenshot) that the runner compares
between the port and the reference."""
from __future__ import annotations

import math
import random

import actions
import game
from emu import Emu


def explore(e: Emu, ck, seed: int = 1, steps: int = 6):
    """Load, look around in a few directions, open the menu, the map and the items."""
    s = game.read(e)
    ck("loaded")
    rnd = random.Random(seed)
    dirs = [(1, 0), (0, 1), (-1, 0), (0, -1)]
    for i in range(steps):
        dx, dy = dirs[i % 4] if i < 4 else (rnd.uniform(-1, 1), rnd.uniform(-1, 1))
        actions.walk(e, dx, dy, frames=50)
        if not actions.in_control(game.read(e)):
            actions.wait_for_control(e, timeout=900)
        ck(f"walk{i}")
    # sword: quick tap just in front of Link
    t = game.touch_info(e)
    lx, ly = t.link_screen if t else (128, 96)
    e.tap(lx + 24, ly, hold=2, after=30)
    ck("sword")
    actions.wait_for_control(e, timeout=600)
    # menu (bottom-left), then back with the bar's arrow
    actions.open_menu(e)
    ck("menu")
    actions.close_menu(e)
    # items (bottom-right)
    e.tap(232, 184, after=40)
    ck("items")
    e.tap(232, 184, after=40)
    actions.wait_for_control(e, timeout=600)
    ck("end")


def menu_tour(e: Emu, ck):
    """Open the menu and visit Collection and Map (the screens the HUD work touched)."""
    ck("loaded")
    actions.open_menu(e); ck("menu")
    e.tap(128, 178, after=90); ck("collection")
    e.tap(14, 182, after=60)          # back (bottom-left arrow)
    actions.close_menu(e)
    actions.open_menu(e)
    e.tap(215, 178, after=90); ck("map")
    e.tap(14, 182, after=60)
    actions.close_menu(e)
    ck("end")


def wander(e: Emu, ck, frames: int = 2400, seed: int = 7):
    """Random walking with periodic sword taps: a crash/hang hunt."""
    rnd = random.Random(seed)
    ck("loaded")
    end = e.frame + frames
    k = 0
    while e.frame < end:
        s = game.read(e)
        if not actions.in_control(s):
            actions.wait_for_control(e, timeout=1200)
            continue
        a = rnd.uniform(0, 2 * math.pi)
        actions.walk(e, math.cos(a), math.sin(a), frames=rnd.randint(30, 90))
        if rnd.random() < 0.3:
            t = game.touch_info(e)
            lx, ly = t.link_screen if t else (128, 96)
            e.tap(lx + rnd.choice((-24, 24)), ly, hold=2, after=20)
        k += 1
        if k % 6 == 0:
            ck(f"w{k}")
    ck("end")


def arena(e: Emu, ck, frames: int = 1500, seed: int = 3):
    """For a warp into a boss room or other set piece: walk in, sit through the
    intro (tapping dialogue), then fight a little, checkpointing every ~2 s."""
    rnd = random.Random(seed)
    ck("arrive")
    actions.walk(e, 0, -1, frames=90)
    ck("walked-in")
    end = e.frame + frames
    k = 0
    while e.frame < end:
        s = game.read(e)
        if s.halted:
            e.tap(128, 170, hold=3, after=20)
        elif not actions.in_control(s):
            e.run(20)
        else:
            a = rnd.uniform(0, 2 * math.pi)
            actions.walk(e, math.cos(a), math.sin(a), frames=rnd.randint(20, 50))
            t = game.touch_info(e)
            lx, ly = t.link_screen if t else (128, 96)
            e.tap(lx + rnd.choice((-24, 24)), ly + rnd.choice((-16, 0, 16)), hold=2, after=10)
        if e.frame // 120 > k:
            k = e.frame // 120
            ck(f"t{k}")
    ck("end")


def tour(e: Emu, ck, frames: int = 900):
    """Look around a place: checkpoints every 3 s while walking a little and tapping
    through dialogue. Used to inventory what both screens show (single-screen design)."""
    ck("arrive")
    end = e.frame + frames
    k = 0
    dirs = [(0, -1), (1, 0), (0, 1), (-1, 0)]
    while e.frame < end:
        s = game.read(e)
        if s.halted:
            e.tap(128, 170, hold=3, after=30)
        elif actions.in_control(s):
            dx, dy = dirs[k % 4]
            actions.walk(e, dx, dy, frames=40)
        else:
            e.run(30)
        if e.frame // 180 > k:
            k = e.frame // 180
            ck(f"t{k}")
    ck("end")


def nopointer(e: Emu, ck):
    """Play without touching: stick walking in four directions, talk to the nearest
    person with the action button and read to the end, open the menu and step through
    it with the D-pad, back out, roll, slash, spin attack."""
    ck("loaded")
    for i, (dx, dy) in enumerate([(1, 0), (0, 1), (-1, 0), (0, -1)]):
        e.cmd(f"assist walk_x {dx}"); e.cmd(f"assist walk_y {dy}"); e.run(40)
        e.cmd("assist walk_x 0"); e.cmd("assist walk_y 0"); e.run(10)
        ck(f"walk{i}")
    s = game.read(e)
    people = [a for a in actions.actors(e) if a[0] not in ("NAVI", "FCNV", "WSNV", "RMTG")]
    if people:
        t = min(people, key=lambda a: (a[1] - s.pos[0]) ** 2 + (a[2] - s.pos[2]) ** 2)
        if (t[1] - s.pos[0]) ** 2 + (t[2] - s.pos[2]) ** 2 < 15 ** 2:
            actions.assist_walk_to(e, t[1], t[2], near=1.6)
            actions.assist_press(e, "action", after=60)
            ck("talk")
            for _ in range(40):
                if not game.read(e).halted:
                    break
                actions.assist_press(e, "action", after=35)
            ck("talked")
    actions.assist_press(e, "menu", after=70); ck("menu")
    e.press("RIGHT", hold=3, after=15); ck("menu-right")
    actions.assist_press(e, "roll", after=60)   # back
    try:
        actions.wait_for_control(e, timeout=300)
    except actions.Stuck:
        pass
    for g in ("roll", "slash", "spin"):
        actions.assist_press(e, g, after=40)
        ck(g)
    ck("end")


SCENARIOS = {"nopointer": nopointer, "tour": tour, "arena": arena, "explore": explore, "menus": menu_tour, "wander": wander}
