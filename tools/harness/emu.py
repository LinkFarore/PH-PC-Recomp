"""Drive ph-native or the melonDS reference runner over the --control line protocol.

Both speak the same commands (see runtime/src/control.c). Every input change is
recorded with the frame it took effect on, so a session played on one emulator can
be replayed exactly on the other.
"""
from __future__ import annotations

import os
import struct
import subprocess
import tempfile
from dataclasses import dataclass, field
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# your own ROM and BIOS dumps: PH_ROM / PH_BIOS7 / PH_BIOS9, or these defaults
ROM = Path(os.environ.get("PH_ROM", ROOT / "build/rom.nds"))
BIOS7 = Path(os.environ.get("PH_BIOS7", ROOT / "build/bios7.bin"))
BIOS9 = Path(os.environ.get("PH_BIOS9", ROOT / "build/bios9.bin"))
PORT = Path(os.environ.get("PH_PORT", ROOT / "build/native/ph-native"))
REF = ROOT / "tools/ref/ref"
RTC = "2026-10-17 12:00:00"


class EmuDied(Exception):
    def __init__(self, name: str, frame: int, log: str):
        self.name, self.frame, self.log = name, frame, log
        tail = "\n".join(log.strip().splitlines()[-6:])
        super().__init__(f"{name} stopped at frame {frame}:\n{tail}")

    @property
    def fatal(self) -> str | None:
        for line in self.log.splitlines():
            if "FATAL" in line:
                return line.strip()
        return None


@dataclass
class Event:
    frame: int          # frame the command took effect on
    cmd: str            # "keys ..." / "touch x y" / "untouch"


@dataclass
class Emu:
    kind: str                       # "port" or "ref"
    save: Path | None = None        # a copy is used; the original is never written
    wide: str | None = None         # port only: --wide value
    single: bool = False            # port only: single-screen presentation
    extra: list[str] = field(default_factory=list)

    def __post_init__(self):
        self.tmp = Path(tempfile.mkdtemp(prefix=f"ph-{self.kind}-"))
        self.errpath = self.tmp / "stderr.txt"
        args: list[str]
        if self.kind == "port":
            args = [str(PORT), str(ROM), str(BIOS7), "--bios9", str(BIOS9), "--control", "--rtc", RTC]
            if self.wide:
                args += ["--wide", self.wide]
            if self.single:
                args += ["--single"]
        else:
            args = [str(REF), str(ROM), str(BIOS7), str(BIOS9), "--control", "--rtc", RTC]
        if self.save:
            work = self.tmp / "run.sav"
            work.write_bytes(Path(self.save).read_bytes())
            args += ["--save", str(work)]
        args += self.extra
        self.err = open(self.errpath, "w")
        self.p = subprocess.Popen(args, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.err,
                                  text=True, bufsize=1)
        self.frame = self._frame_of(self._read())
        self.events: list[Event] = []
        self._keys: tuple[str, ...] = ()
        self._touch: tuple[int, int] | None = None

    # ------------------------------------------------------------ protocol
    def _read(self) -> str:
        line = self.p.stdout.readline()
        if not line:
            self.p.wait()
            self.err.flush()
            raise EmuDied(self.kind, getattr(self, "frame", 0), self.errpath.read_text(errors="replace"))
        return line.strip()

    def cmd(self, c: str) -> str:
        try:
            self.p.stdin.write(c + "\n")
            self.p.stdin.flush()
        except BrokenPipeError:
            pass
        return self._read()

    @staticmethod
    def _frame_of(r: str) -> int:
        return int(r.split()[1]) if r.startswith("ok ") else 0

    def close(self):
        if self.p.poll() is None:
            try:
                self.cmd("quit")
            except Exception:
                pass
            try:
                self.p.wait(timeout=5)
            except Exception:
                self.p.kill()
        self.err.close()

    def __enter__(self):
        return self

    def __exit__(self, *a):
        self.close()

    # ------------------------------------------------------------ input
    def keys(self, *names: str):
        names = tuple(sorted(names))
        if names != self._keys:
            self._keys = names
            c = "keys " + ",".join(names) if names else "keys"
            self.cmd(c)
            self.events.append(Event(self.frame, c))

    def touch(self, x: int, y: int):
        x, y = max(0, min(255, int(x))), max(0, min(191, int(y)))
        if self._touch != (x, y):
            self._touch = (x, y)
            c = f"touch {x} {y}"
            self.cmd(c)
            self.events.append(Event(self.frame, c))

    def untouch(self):
        if self._touch is not None:
            self._touch = None
            self.cmd("untouch")
            self.events.append(Event(self.frame, "untouch"))

    def run(self, n: int = 1) -> int:
        if n <= 0:
            return self.frame
        self.frame = self._frame_of(self.cmd(f"run {n}"))
        return self.frame

    def run_to(self, frame: int) -> int:
        return self.run(frame - self.frame)

    # ------------------------------------------------------------ helpers
    def tap(self, x: int, y: int, hold: int = 6, after: int = 20):
        self.touch(x, y); self.run(hold); self.untouch(); self.run(after)

    def ctap(self, cx: float, cy: float, hold: int = 6, after: int = 20) -> tuple[int, int] | None:
        """Tap a point of the single-screen canvas (through the port's own input mapping)."""
        r = self.cmd(f"ctouch {cx} {cy}")
        if not r.startswith("ok"):
            return None
        self.run(hold); self.cmd("untouch"); self.run(after)
        _, x, y = r.split()
        return int(x), int(y)

    def press(self, *names: str, hold: int = 6, after: int = 20):
        self.keys(*names); self.run(hold); self.keys(); self.run(after)

    # ------------------------------------------------------------ memory
    def peek(self, addr: int, n: int) -> bytes:
        r = self.cmd(f"peek {addr:08x} {n}")
        return bytes.fromhex(r.split()[1]) if r.startswith("hex ") and len(r.split()) > 1 else b""

    def u32(self, addr: int) -> int:
        return struct.unpack("<I", self.peek(addr, 4))[0]

    def s32(self, addr: int) -> int:
        return struct.unpack("<i", self.peek(addr, 4))[0]

    def u16(self, addr: int) -> int:
        return struct.unpack("<H", self.peek(addr, 2))[0]

    def s16(self, addr: int) -> int:
        return struct.unpack("<h", self.peek(addr, 2))[0]

    def poke(self, addr: int, data: bytes):
        self.cmd(f"poke {addr:08x} {data.hex()}")

    def ram(self, path: Path | str) -> bytes:
        path = Path(path)
        self.cmd(f"ram {path}")
        return path.read_bytes()

    def shots(self, path: Path | str) -> str:
        """The single-screen picture (port with single=True); returns the layout name."""
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        r = self.cmd(f"shots {path}")
        return r[3:] if r.startswith("ok ") else r

    def shot(self, path: Path | str, wide: bool = False) -> Path:
        path = Path(path)
        path.parent.mkdir(parents=True, exist_ok=True)
        self.cmd(("shotw " if wide else "shot ") + str(path))
        return path


def replay(events: list[Event], end_frame: int, emu: Emu, checkpoints: dict[int, callable] | None = None):
    """Feed a recorded input log to another emulator; call checkpoints[f](emu) at frame f."""
    checkpoints = dict(checkpoints or {})
    marks = sorted(set([e.frame for e in events] + list(checkpoints) + [end_frame]))
    ev = sorted(events, key=lambda e: e.frame)
    i = 0
    for f in marks:
        emu.run_to(f)
        while i < len(ev) and ev[i].frame <= f:
            emu.cmd(ev[i].cmd)
            i += 1
        if f in checkpoints:
            checkpoints[f](emu)
