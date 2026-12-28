# Phantom Hourglass PC Recomp: technical notes

Static recompilation of the game's ARM9 code into C, plus a native runtime
that replaces the DS hardware. Built on the
[zeldaret/ph](https://github.com/zeldaret/ph) decompilation project's
function and relocation data. You need your own legally obtained ROM; no game
code or assets are stored here. The `gen/` folder is generated from your ROM
and should never be shared.

## Status

| Piece | State |
|---|---|
| Recompiler: all 24,608 ARM9 functions, ARM + Thumb → C | done, verified against an ARM946 CPU emulator (Unicorn) on 5,000 random functions |
| Boot: crt0, decompression, autoload, ITCM/DTCM | working |
| Guest threads (NitroSDK OS) as host coroutines, IRQ preemption | working (ucontext on Linux, Fibers on Windows) |
| ARM7 (sound/touch/power/RTC/firmware) | the real ARM7 code runs on the port's own ARM interpreter (`armcore.c`), the code it runs most compiled ahead of time into blocks (`recomp/arm7_aze.txt`); peripherals emulated |
| Card ROM reads, DMA, timers, IPC | working |
| Save memory (512 KiB flash) | working, persisted to a file with `--save` |
| 2D engines (both screens) | working: text/affine/bitmap BGs, sprites, windows, blending, brightness |
| 3D engine | working: geometry, lighting, all texture formats, toon/highlight, alpha, edge marking, fog, shadow volumes, anti-aliasing |
| Display capture (3D on both screens) | working |
| Window, keyboard/mouse, layouts (Single screen, Focus + picture-in-picture, Stacked, Side by side) | working (SDL2) |
| Single-screen presentation (both DS screens composed into one 16:9 picture) | working: field, sea, dungeons, menus, maps, file select, title, stitched boss fights, Crayk's view |
| Game controllers (Xbox/XInput, Steam Controller, PlayStation 4/5, Switch Pro, Joy-Cons) | working (SDL GameController, buttons by place): stick walks, right stick + A taps |
| Widescreen 3D (16:10, 16:9, 21:9) | working in gameplay: the 3D view is rendered wider, the DS 2D layers stay centred |
| Sound unit (16 channels, PCM/ADPCM/PSG/noise, capture with the channel and capture FIFOs, mixer) + audio output | working; cave echo matches melonDS |
| Microphone | the game's sampling works; "blow" input (key B / L3); the player's own microphone as an option (Settings > Sound > Blowing and shouting, default Buttons), device chosen by name (Microphone device: System default or any capture device SDL lists; kept in settings.ini as `microphone_device`, the default used when it's missing) |
| Playing without a pointer (contextual action with on-screen prompts, holding on, menu focus, gestures, map pen) | working (`runtime/src/assist.c`, `mapobj.c`, `font.c`) |
| In-game text for the PC controls (stylus / touch / microphone / lid instructions rewritten for keyboard and mouse, Xbox, PlayStation or Switch pads) | working (`runtime/src/dialogue.c`, rules in `runtime/data/dialogue.txt`) |
| Playtest harness (scripted play on the port and on melonDS, compared) | working (`tools/harness/`) |

Reached so far: Nintendo/ESRB screens → opening cutscene → title → file
creation → Niko's picture-story prologue → waking up on Tetra's ship, with
saves persisting between runs. Checked frame-by-frame against melonDS.

## Layout

```
recomp/            the recompiler (Python)
  db.py            loads binaries, symbols and relocations from the decomp checkout
  translate.py     ARMv5TE/Thumb decoder + C emitter, control-flow walk, switch tables
  recomp.py        driver: emits gen/*.c and the function table
  hle.txt          guest functions replaced or wrapped by native code (Phantom Hourglass)
  hle_st.txt       the same for Spirit Tracks Rev 0 (hle_st_usa1.txt: Rev 1). The recompiler and runtime are
                   shared with that port; a build with -DGAME_ST is Spirit Tracks (launcher.c, *_orig_stubs.c).
                   The hook list is picked from the ROM header's game code; every wrapped function's
                   translation is also callable as <hook>_orig. gen/functable.c records the game code and
                   header version it was made from, and the exe refuses any other ROM.
runtime/           native runtime (C)
  data/dialogue.txt  replacement pages for the dialogue that explains DS controls
  include/arm.h    CPU state, flag/shift helpers used by generated code
  src/mem9.c       ARM9 memory map, VRAM bank mapping, extended palettes
  src/io9.c        ARM9 I/O registers, divider/sqrt, IRQ registers
  src/dmatimer.c   DMA + timers for both CPUs
  src/ipc_card.c   IPC sync/FIFO, game card protocol, save EEPROM
  src/armcore.c    the ARM / Thumb interpreter (ARM7, and the ARM9 fallback); its instructions in include/armcore_impl.h
  src/arm7.c       ARM7 on armcore + its compiled blocks + its peripherals (SPI, RTC, firmware, power)
  src/hle9.c       BIOS SWIs, CP15, PSR access, IRQ entry
  src/threads.c    guest threads as setjmp coroutines
  src/sched.c      timing: scanlines, VBlank, timers, ARM7 time slices
  src/dispatch.c   address -> function lookup, overlay disambiguation
  src/gpu2d.c      both 2D engines
  src/gpu3d.c      3D engine: geometry, rasteriser, display capture
  src/spu.c        sound unit: channels, capture, mixer, WAV dump
  src/gamestate.c  what the compositor needs to know about the game (course, mode, menus), per game
  src/frontend_sdl.c     window, keyboard/mouse/controller input, audio, screen layouts
  src/frontend_headless.c  frame rendering hook + PNG dumps
  src/single.c           single-screen compositor (docs/single-screen-design.md)
  src/assist.c           playing without a pointer (buttons to stylus gestures)
  src/dialogue.c         in-game text for the PC controls, applied to your ROM's message files
  src/mapobj.c           what each map object is (its map-file type, read from your ROM)
  src/romfs.c            reading files from your ROM (NitroFS, LZ10, NARC) at run time
  src/font.c             the game's dialogue font, for the port's own prompts
  src/control.c          --control: stdin/stdout protocol the playtest harness drives
  src/hle_debug.c        logging hooks (load destinations, file loads)
tools/
  dialogue/        dlgtool.py: checks data/dialogue.txt against your ROM (CRCs, codes, widths)
  ref/             melonDS-based reference runner with the same scripted-input flags
                   (development only; links melonDS, GPLv3)
  harness/         playtest harness: run.py (port vs melonDS), single_tour.py
                   (single-screen picture of every save and boss), sweep_bosses.sh
  montage.py       side-by-side PNG strips of dumped frames
  armdis.py        disassemble guest code from the extracted binaries
tests/
  difftest.py      differential tester: recompiled C vs. Unicorn ARM946
  tracecmp.py      finds the first diverging instruction between the two
  testrt.c         runtime used by the tests
build.sh           build on Linux / WSL
build_win.sh       cross-compile the Windows .exe with MinGW-w64
```

## Building and running (Linux or WSL)

1. Clone and build the decomp once for USA (it extracts your ROM):
   `python tools/configure.py usa && ninja` inside the zeldaret/ph checkout,
   with `extract/baserom_ph_usa.nds` in place.
2. `pip install pyyaml` (the developer tests in `tests/` also need `unicorn capstone numpy`).
3. `./build.sh /path/to/ph`
4. Run headless and dump frames:
   ```
   build/native/ph-native rom.nds bios7.bin --bios9 bios9.bin --frames 900 \
       --dump frames/ --dump-every 30 --log 1
   ```
   Scripted input: `--press START@400-405`, `--press TOUCH=128,96@200-210`.
   Audio to a file: `--wav out.wav`.
   Play in a window: add `--window --save game.sav` (drop `--frames`). Controls are
   listed at the top of `runtime/src/frontend_sdl.c`.

## How it works, briefly

* Every guest function becomes `void f_<module>_<addr>(Cpu *c)`. Registers live
  in `c->r[]`; branches inside a function become `goto`; `BL` becomes a C call;
  returns become `return`. Computed jumps check the return address first, then
  in-function targets, then continue wherever LR pointed.
* Overlays share addresses; the dispatcher picks the overlay whose code is
  resident in RAM (function signature, then whole-overlay fingerprint).
* Emulated time advances when the ARM9 waits (halt, IntrWait), polls hardware,
  or spins in loops; the ARM7 and display timing run from the scheduler.

## Widescreen

`--wide 16:9` (or `16:10`, `21:9`, or a number of extra columns per side; the settings menu's Display page
changes it in the window) renders the 3D scene wider than the DS screen:

* The game's camera is untouched. The 3D engine just stops clipping at the old
  left/right edges (the x clip planes and the hardware box test are widened), so
  the centre 256 columns are the normal picture and the sides are real geometry.
* Both 2D engines are rendered at the wide width too (`runtime/src/gpu2d.c`). Each
  background is cut 9-slice style: the picture is split at a seam near each edge
  and the strip next to the seam is repeated outward. The seam is picked per screen
  by looking for a strip that tiles cleanly with an 8, 16 or 32 pixel period;
  painted artwork that doesn't tile gets a per-row fill with the backdrop colour.
  The analysis runs on the DS-width picture recovered from the previous wide frame,
  so in widescreen there is no extra normal-width render.
* HUD sprites are grouped into clusters. Small clusters against the left or right
  edge (hearts, rupees, the Menu button, item buttons) move out to the new edges.
  Full-width bars at the top or bottom (the Menu and item bars) are cut once, at
  the column nearest the middle that no piece straddles; the left part slides left,
  the right part right, and the opening is filled, row by row, with copies of each
  piece that repeats across a good part of the bar (40% of its width or more), at
  that piece's own spacing (the item bar's body repeats every 25 px with 32 px
  pieces), each counting only its own copies as cover. (Moving pieces one by one
  tore the item bar apart, and filling every row with whatever repeated there
  stamped its bottles and digits into the gap.) Dialogue
  boxes, centred menus and tall side panels stay centred.
* Touches are mapped back: a tap on a moved HUD element reaches the game where it
  expects it, and a tap in the side fill clamps to the DS column it was copied from.
* The overworld map draws only the tiles inside the screen corners unprojected onto
  the ground (ov000:0208a404). A hook in `runtime/src/hle_wide.c` moves those corners
  outward so objects in the extension don't pop in late.
* Scenes that use display capture to put 3D on both screens stay at normal width.
* Cost: about 1.5x the 2D render time of normal width (4.5 ms vs 2.8 ms per frame on
  the build machine, both screens).

## Single screen

The default window layout (`--single` headless; F1 in the window cycles to the
two-screen layouts). The question it answers for every scene is "how would this
look if the game had been made for one screen?", not "where do we put the second
screen". `runtime/src/single.c` decides from the game state each frame:

* Field, sea and dungeons: the 3D view widescreen with the HUD at the edges; the
  top screen's map becomes a framed minimap in the top-right corner (hidden in
  dialogue and letterboxed cutscenes, faded with the picture; faded further
  while Link is under it). M (or R3) held shows it large; a tap hides or shows it.
* The opening at sea is one full-screen view from the lower screen's camera,
  pulled back a little; the unused top-screen renders are skipped.
* A message on the top screen (Ciela's hints, the Bellumbeck fight) is drawn as a
  message box at the top of the picture.
* Maps on the touch screen (memo drawing, sea route): the map full height, the live
  game view framed beside it.
* Two-screen menus (Collection, ...): one board the width of the screen, rebuilt
  from both screens' panels; the top screen's content on the left, what you touch
  on the right, the Back / exit buttons in the board's corners.
* File select: one wooden board with the logo on the left and the file list on the
  right.
* Scenes with 3D on both screens (title, cutscenes, Cyclok, Eox, ...): the two views
  are stitched into one tall picture, each half rendered wide enough for the whole
  to be 16:9, with the HUD at full size at the edges. Crayk's fight is the
  exception: two cameras, so Crayk's view becomes a round picture-in-picture.
  While the top screen tells his entrance (its camera, the camera manager's +8,
  high over the arena; the name card) the top screen is the whole picture; the
  bubble comes when that camera drops to his eye (under 5 units up) or the
  player has Link (PlayerControl +0x7C), and stays through losses of control
  under 4 seconds. The main picture is composed on the graphics card from the
  card's own 3D picture (`pov_card`: every pixel marked 3D for
  `glshow_hd_compose`); reading it back and converting it every frame cost ~25 ms
  at 8x. With 3D on both screens in turn, the picture a screen shows this frame
  is in the front buffer and its one before in the back buffer (`place_view_at`
  with `pov`); the field's choice showed each screen in the other's place. The
  bubble is the DS-sized eye view, scaled smoothly.
* Mouse clicks and the controller pointer are mapped back to the DS touch screen
  through the same layout, so you click what you see.

Composed at 3x the DS pixel scale (1026x576 at 16:9) and scaled to the window.

## Playing without a pointer

`runtime/src/assist.c` turns buttons into the stylus gestures Phantom Hourglass
expects, measured against the game's own state instead of the screen centre:

* Walking: Link's position on the touch screen comes from the player controller
  (distance and angle from Link to the stylus), and the screen-to-ground scale is
  fitted continuously from the ground points the game computes for each touch. The
  stylus is held where the wanted ground point is, so speed depends only on how far
  the stick is pushed, in every direction and on every camera. Upward the pen may
  go right to the top edge (only the Menu / Items corners are kept clear): Link
  stands ~94 px down and runs from ~82 px, and holding the pen 30 px clear of the
  top (as before) made a run north start as a walk for over a second. A flick of
  the stick never reads as a tap: the game answers a touch released within 21 of
  its frames (PlayerControl `IsTappedNow` and its kin) with a sword thrust, a throw,
  a pick-up or a talk, so a walk that stops sooner keeps the pen down on Link (he
  stops in his dead zone) until the game's touch timer (+0x60) is past it.
* Action button: one list of things Action can act on, from the game's own data:
  actors by the category the game gives them (people → Speak, liftable creatures →
  Lift, push blocks → Grab, enemies) and map objects by their map-file type
  (`runtime/src/mapobj.c` reads `Map/<course>/mapNN.bin` from the ROM at run time
  and matches the live objects by tile: signs → Read, pots/rocks/bushes/barrels →
  Lift, chests → Open). The target is the best one in the direction the stick is
  pushed (else the way Link faces) and is held while it stays reasonable, so it
  doesn't flicker between neighbours. A prompt above it shows the control and what
  it does ("[A] Speak", "[Space] Lift", "[×] Read"), drawn in the game's own font
  (read from the ROM). Signs are read from the front: from behind or the side Link
  walks round first. With no known target, short probing taps ahead still find
  doors and other map objects. In dialogue it taps the text box: the message code
  ignores short taps and taps at the very start of a page or box, so each press is
  a 6-frame tap, repeated until the page's typing flag (MsgProc +0x122) changes.
  For questions the answer bubbles are found from their sprites, up/down selects
  (a gold ring shows which) and the action button picks it.
* Shops: the wares on the counter are actors (category 0, "IT.." names) projected
  through the counter camera to targets; the stick moves between them and the
  Buy/Quit buttons, Action picks (or completes the shopkeeper's line first), Roll
  presses Quit. The close-up has 3D on both screens, so targets are cached across
  the alternating frames. Counter places holding no ware (ShopItem id -1) are
  skipped. In single-screen mode the shop is drawn as a ledger (single.c
  place_ledger): the shopkeeper cut from the upper view, the game's own message
  box, and the wares as a list in shelf order with their names (ShopItem enum,
  ActorShopItem +0x158) and prices. The prices are the game's own: each frame
  hle_adv_update calls every ware's price function (vtable +0xC0, the seller's
  prices with any discount) in the game's context. Each ware's picture is the
  ware itself, cut out of the counter view by its polygon ID: the game gives every
  ware an ID of its own (46.. on Mercay; the mat is 0), the card's picture carries
  the ID in its alpha byte (a translucent polygon's over an opaque one's, so
  potion glass and the treasure's stone are kept), `gpu3d_grab` brings back only
  the counter's rectangle, and `ware_icon` scales each cut once to the size it is
  drawn at. The cut is taken when the counter is seen from above with every ware
  in its place (each found near its target, one ID each), and once more a moment
  later. A ware with nothing at its middle (Beedle's treasure necklace, a ring of
  beads round bare cloth) is looked for 22 px out once 9 px finds no ID. When five
  counter views in a row still leave a ware unfound, the ones found are kept and the
  rest are shown as framed pieces of the counter view round their places (soft edges),
  so no row stays empty. The board itself is drawn once and kept (`g_lkeep`): later frames put
  back what they drew over (`canvas_restore`) and draw only the shopkeeper and
  her words, until something the board shows changes (`ledger_key`). The blurred
  counter behind it is a 32x24 picture the graphics card spreads (the main layer).
  The list's focus, Buy / Put back and the clicks all become the game's own
  touches (assist.c assist_shop_view / assist_shop_click). The wares are the
  shop's only while the game's touch-screen mode (0x027E077C) is 25-27 and the
  counter camera looks down on them: Beedle greets the player in the room first,
  with the wares already on show through the room's camera, and a picked ship
  part is shown on a camera of its own (its line stays in the ledger meanwhile).
* The shipyard. The shipwright's menu is a panel the game holds the field for;
  panels like it now take the stick (assist.c nav_on, `panel_talk`). Customize is
  touch-screen mode 21: the part list's three lines are part of the panel's
  picture, so they become targets read off the touch picture (lavender, the
  chosen one pale yellow; `shipyard_targets`), the scroll bar gives way to its two
  arrows, and stepping past the first or last line taps the arrow so the list
  scrolls under the focus. A second Action on the chosen line taps Attach. In
  single-screen mode (single.c place_shipyard) the ship - the upper screen's 3D,
  at its high resolution - is the big picture and the panel stands beside it,
  with a line counting the ship's matching parts (ItemManager +0x28, the set of
  each of the eight parts). View Ship (mode 31) turns the ship by a held touch
  that walks with the stick and zooms by tapping + / - (assist.c
  ship_view_frame; single.c place_shipview).
* The shipyard board (single.c `shipboard.inc`, assist.c `assist_yard_view` /
  `sb_step`). In single-screen mode Customize is one board: the upper screen's 3D
  in the game's gold frame in the middle (as wide as the frame's shape takes, so
  the game's own camera, which turns to the kind chosen, does the showing), the
  eight kinds round it, the chosen kind's parts in a drawer under it. The game's
  screen stays underneath and the port taps it, one tap at a time once the game
  has taken the last. What that screen is doing is read from its object, a block
  of 0x1EC bytes in an NNS expanded heap inside ov002's .bss (0x020F7100 ..
  0x02100120; found by its "UD" header and size, USA): +0x20C the screen's step
  (ov009 Thumb functions: 0x02116FC9 the eight kinds, 0x021173FD a kind's list,
  others between), +0x214 the kind open (its place on the DS panel: prow, anchor,
  hull, cannon / handrail, bridge, chimney, wheel; -1 none), +0x218 the part tried
  on, +0x21C.. the ShipTypes on the list's three lines. The list holds the parts
  with a count over 0, in ShipType order; a kind with none (the cannon early on)
  shows an empty tile and can't be opened. Attaching puts the part on at once,
  then the game goes back to the kinds by itself (~50 frames); the blue back puts
  a part tried on back. The art: `cltShipD.bin` (the kinds' tiles and silhouettes,
  the list's strips and header, the "on your ship" mark, the green digits and
  their cross), `shipbuildM.bin` cell 0 (the gold frame), `cltComBgD.bin`'s
  screens collectShipbuildBg (the cork) and collectShipTreasureBg (the grey cloth
  panel); the pieces are repeated mirrored, so the cloth and cork show no seams.
  The parts' pictures are their display models `Ship/sp_<kind><NN>g.bin` with
  `..._t.bin` textures (itemicons.c "ship:"; kinds anc, bow, hul, can, dco, pdl,
  fnl, brg in ShipPart order; NN 01..09 by ShipType). Words: names in
  system.bmg (anchor 32, prow 69, hull 60, cannon 23, handrail 50, wheel 14,
  chimney 5, bridge 41, + ShipType), descriptions in collect.bmg (anchor 46, prow
  113, hull 104, cannon 37, handrail 64, wheel 18, chimney 9, bridge 55), kinds
  collect.bmg 27-34; from the game's language folder. `PH_NOSHIPBOARD=1` shows
  the older layout (the panel beside the ship).
* Blowing. The game's breath detector (main 02015740, 5.8 KB of code) reads the
  last 1024 microphone samples (8 kHz, 8 bits) and wants what a breath does to
  the DS's microphone: a peak of at least 126 of 127 and many samples at the
  rails, with fast zero crossings whose spacing fits one of its tables (three
  sensitivity tables, chosen by the byte at 0205729C); three passing frames in a
  row, then it answers with a strength that grows with the crossing rate (255
  from about 1,900 crossings a second). The port's Blow button used to send noise
  with a peak of 120, so nothing ever blew; it now sends full-scale noise with a
  random sign (arm7.c), which reads as 255 every frame. What listens checks Link's
  place and facing itself: a candle (map-object type 6, class vtable 0x02178D9C,
  state at +8: 1 burning) goes out from about two units away in front of him.
  A burning candle is also an Action target ("Blow"; `V_BLOW` in assist.c): the
  button held is the breath. So is a windmill (map-object type 18, ov019 vtable
  0x021768EC): its update (ov019 02172e38) spins it up (+0x60, s16) while the
  breath reaches it (02173148: Link's height within 0.9 units, then ov000
  020bc4c0 = the breath's strength at that point, in range and in front of him,
  must be >= 10) and at 0x4B0 sets +8 to 2 (turning for good, when +0x24 is 1) or
  1 (slowing back to 0). A windmill not at state 2 is a "Blow" target. During
  "Mash to shout" a steady mash (meter >= 150 of 255) sends the full-scale signal
  too, so the breath detector hears it (the dusty chart asks for a mash). The harness can play other signals as the
  microphone (`micwave MODE PERIOD AMP JITTER`).
* Drawing panels (assist.c `draw_scene_now`, single.c `draw_surface_pen`): the
  game's touch-screen mode word (DTCM 027E077C) is 59 while the Cyclone Slate
  waits for a symbol (60 once read; taken as the Slate only with ov003, the symbol reader, loaded: the Slate's own
  overlays differ through the game, ov059 late, ov050 / ov054 early) and 54 while the field and dungeon overlays'
  drawing panel is up (ov026 02172f28, ov014 0212e85c and ov032 02181c60 open it
  with the same calls and go 54 -> 55 -> 1, as the Slate goes 59 -> 60; the number
  sign and crested doors are expected to be these, not yet seen in play). There the
  stick moves a ring pen (from the middle), Action held draws, Roll presses the
  panel's Back (bottom-left), with a legend at the bottom.
* The Cyclone Slate by the chart (assist.c `frog_keys` / `frog_play`, single.c `draw_frog_chooser`): the Slate's
  symbols are read by NitroSDK's pattern recognition (PRC, in ov003: PRC_InitInputPattern 020eed9c and
  PRC_GetRecognizedEntries 020ef6d8, called from ov009 0211a584) against a prototype list in ov003's data (020fc3d8:
  200 entries at 020fc3ec of 24 bytes {enabled, kind, code, correction, data, point index, point count, stroke
  count}, points at 020fd6ac as s16 x / y in a 64 x 64 box, (-1, -1) lifting the pen). Found with a call-trace build
  (`-DST_CALLTRACE`, `ctrace on` / `ctrace dump`: the functions that ran only while a stroke was drawn) and a search
  of RAM for the list's shape. The six frogs' symbols are kind 64, codes 126..131 (two ways of drawing each); frog i
  is code 126 + i. Each frog is a GFIS actor in its quadrant's sea map (`Map/sea/map0N.bin`, LZ10; NPCA list
  entries of 32 bytes: x and z at +4 / +6 in 1/16 chart pixels, the frog's index at +9; quadrants 0 SW, 1 NW, 2
  SE, 3 NE). Found: adventure flag (9, 23 + i) (`*027E0F74` +0, the decomp's `AdventureFlag_FrogGlyph_*`); a
  quadrant's chart: flag (0, 9 + q); islands from `Map/sea/island.ilb` (24-byte entries from 0x1C: name, id,
  quadrant, x, y). The chooser covers the stone while the Slate is up (mode 59); Action plays the chosen frog's
  prototype as one stroke, 80 DS px across in the stone's middle, 6 px a frame, the pen lifted 3 frames at each
  (-1, -1): the game reads it and its own cyclone warps the ship (110 px across was too big: the W and Z symbols
  then weren't read or were read as another frog's). Checked: all six frogs by keys, one by a click, Action on a grey
  frog does nothing, Roll leaves, the pen and the mouse still draw. `PH_FROGLOG=1` logs the frogs read from the ROM.
* The title (single.c `title_view`): the logo, "Touch the screen!" and the
  copyright line are all 3D (both engines show only the 3D layer and engine B's
  capture of it). The two screens' cameras don't continue each other, so the
  stacked halves showed a seam; now the upper camera's shot alone is the picture,
  rendered as wide as the canvas and pulled back (clip x/y scaled by 1/1.5, as the
  opening at sea), only the upper screen's renders are made (`g_3d_skip_parity`),
  and it is shown at the high resolution (`place_view`, also used for the opening
  now). The port letters "Press [action] to start" (the action button: Start
  alone doesn't pass the title) and the copyright line in the title's style
  (`styled_text`: the game's font, a grown outline, a top-to-bottom shaded fill).
  `PH_TITLESTITCH=1` restores the old stacked view, `PH_TITLEZOOM` the pull-back.
* The end of the game (verified on complete100): boss_last2 is the battle with the
  Ghost Ship at sea (its map has an island.ilb and one entrance; `goto 50 0 0`
  works from the open sea, not from a dungeon). Its course name isn't "sea", so the
  sailing controls didn't apply there; `course_sea()` now includes it (steer, fire
  at the eyes on the hull, jump). Sailing into the Ghost Ship (actor GOC2; on
  complete100 at about (-8.5, -55.5) in the south-west sea, east of the reef)
  starts boss_last3 (record: course 51, +8 1, +0xC 0x18), Linebeck possessed:
  Bellumbeck. Its last phase turns his back to the upper screen; the presentation
  shows it as the stitched view (the two cameras don't fit one camera).
  Harness: `playthrough.py --only finale`.
* Bellum's hourglass, measured on Bellumbeck: touching the icon puts up a frame
  (four 32x32 corner sprites at 16,34 / 207,34 / 16,127 / 207,127); a figure eight
  drawn inside it in one stroke over 40-60 frames stops time (21 of 21 trials; an
  eight that leaves the frame (y 30..162) failed half the time). Early in the fight
  the game can ignore the first eights, so the port draws again while the frame is
  still up (up to 8 times, 30 frames apart): time stopped within 200 frames in
  every trial. The port's taps and stroke are played one step every frame from
  `hourglass_frame` itself (other branches skipped frames, and the grab logic took
  a half-drawn stroke for holding on). With no sphere left the icon is greyed
  (its 32x32 sprite on palette 1): no prompt then, nor while a message is up.
* Bellum's hourglass (assist.c `hourglass_frame`, boss_last1): a sprite group in
  the bottom band of the touch screen, away from the Menu / Items corners, is
  taken as the hourglass icon; "Stop time" shows above it. The Map button (D-pad
  down, swallowed while the icon shows) taps it and, 20 frames after the pen is up,
  draws a figure eight in one stroke (top, down the left, through the middle,
  round the bottom, back up: x = 128 + 42 sin 2t, y = 96 - 66 sin t). A mouse or
  pointer touch on the icon gets the eight the same way. Not yet seen in play:
  the icon only appears once Ciela hands Link a Phantom Sphere.
* Molida's shooting range (assist.c `range_frame`, isle_pluck map 11, Romanos =
  actor PNTM, brave 77/81): ghost cut-outs are actors HGTM (10 points), girls RGTM
  (-50); waiting ones sit at x -230. +0x204 is a cut-out's state (1 sliding in
  edge-on, 2 turning to face, 3 standing, 4 sliding facing, 5/6 turning away and
  leaving, 9 hit), +0x78 its turn (0 = facing). The stage is on the upper screen;
  a tap on the lower one fires an arrow along the line from Link to the tap. The
  port keeps a sight on the stage (stick: left/right), snaps it to an open ghost
  within 0.11 rad of its line, and Action taps toward it (5 frames down, then up),
  ahead of a moving ghost by its speed times 13 frames (28 when the bow is not up
  yet: the arrow lands ~12 frames after a tap with the bow raised, ~33 without).
  A girl within 0.07 rad in front of the sight turns it red. Harness: a bot by
  buttons hit 36 ghosts in one game (`playthrough.py --only minigames`).
* The selection highlight (single.c `focus_ring`): a rounded gold border with a dark
  edge, a soft glow and a faint warm tint inside, and gold corner brackets that
  breathe out and in (about two seconds a breath); drawn by `rr_band`, an
  anti-aliased rounded-rectangle band by signed distance, straight into the canvas.
  Used for menu buttons, answer bubbles and the settings menu's rows.
* Menu navigation (assist.c): a direction prefers the nearest button lined up with
  the current one (their spans across the move overlap), others by along + 2.5 x
  across. The file list: each file is one target (all pieces in line with its
  number tab, 12x24 at the left edge), the "File Selection" sign is none, and once
  a file is chosen the files drop out and the ring starts on Start. WFC Setup is
  hidden while it slides in too (matched by size and height). B on the name
  keyboard deletes a letter. The pause screen's targets carry the widescreen shift.
* Free camera (assist.c `hle_camera_update`, Settings > Gameplay, off by default):
  ov000 02087040, the camera's update, runs its active controller (+0x160), which
  places the camera (+0x260), its look-at point (+0x26c) and its matrix (+0x1c:
  columns right, up, back; the fourth row the position in camera space,
  -axisᵀ·pos). It is wrapped (recomp/hle.txt) and, on land in plain play, the
  result is swung round the look-at point by the player's yaw and raised (up to
  +30°, 80° at most, 130% distance) or lowered (down to 13° less, 78% distance),
  the matrix rebuilt the same way; the game's culling, the stick's pen (walking
  follows the view) and the port's projections all go through it. It applies only
  to the controller that ran in play, keeps its angle through dialogue and eases
  out (weight, 0.18 a frame) for scenes, the pause screen, menus, the title and
  the sea. Right stick (pad) or I J K L.
* "RUB!" bubble (texpack.c `builtin`): the bubble when ice or gels stick to Link is
  three 3D textures; two are replaced by port-drawn ones (by their hash, ahead of
  any texture pack): the arrows with "SHAKE!" instead of "RUB!", and a thumbstick
  (controller prompts) or a left / right key (keyboard prompts) in place of the
  stylus. Drawn at 4x; nothing from the game's files.
* The pause screen is found by its stripes (twelve 64x64 sprites of one tile over
  the screen) with 0x02058EFC = 0: the flag tried first, 0x02060B9E, stayed 0 when
  Start came with the Menu bar or the map open. Over the Salvage Arm the pause has
  only Continue, a sprite button in the stripes' palette, found among the sprites
  (`pause_sprite_buttons`); at sea the stripes are left alone (that screen is built
  through the display capture: hiding them cut its button in half). The Salvage
  Arm and fishing hand the stick to the pause screen meanwhile.
* Widescreen bars (gpu2d.c `obj_layout`): a sprite bar across the screen is split
  and its gaps filled with copies of its most repeated piece. That was done for one
  row only, and a button over the bar counted as covering it, so the Menu bar's top
  edge had holes beside Collection and Sea Chart. Now every row of the bar is filled,
  and only the row's own pieces count as covering it. The cut goes where no piece
  straddles and, among those, where the pieces either side have different palettes
  (a seam inside one panel or button costs 1 a pair, a piece cut 100): the sea's
  Menu bar early in the game is two panels, green (Save .. Sea Chart, to x 143) and
  blue (the Slate, empty slots), and the cut at 134 had sent Sea Chart's last letters
  right. When two panels meet at the cut (each side's commonest palette differs), the
  left panel's end cap goes right with the other panel and the opening is filled with
  the left panel's surface, so each keeps its frame. Fill copies overlap the piece
  before them as the game's own pieces do (copies are drawn under the OAM's sprites,
  so a piece's edge column stays covered).
* The Menu bar's buttons (assist.c targets): the bar is open when a bottom panel is 150+ wide, or (at sea before
  the Salvage Arm and the rod) a 100+ wide panel from the left edge with Save at its start (x 16..32): there the
  green half (Save, Collection, Sea Chart) and the blue half (the Slate, empty slots) are separate panels and only
  three buttons stand along the bottom. With the bar open its panels are not buttons (the blue half had swallowed
  the Slate), the empty slots' 16 px swirls are left out, and a 64..100 px button is two (Collection and Sea Chart
  share a palette and touch). Those two rules hold for the Menu bar only (`g_bar_bx == 6`): the Items bar's icons
  are 16 px too (the boomerang). Later in the game the blue half also holds Fish: inside a blue panel (x0 > 8)
  each 24..40 px wide, 20+ px tall piece is a button, with the narrow strips touching it.
* At sea the Collection is touch-screen mode 21 too, like the shipwright's Customize: the shipyard board and its
  targets are kept to land (`!course_is("sea")`), or the Collection opened as "Customize your ship". On land the
  field's 3D can stay on under the Collection too, so the board also wants the upper screen to be mostly 3D (2D
  over under 70% of it: Customize's ship leaves 15%, the Collection's panel covers all of it).
* The pause screen (Start): two flags change together only there (0x02060B9E = 1,
  0x02058EFC = 0, in play). Its buttons share their palette with twelve 64x64
  stripe sprites that dim the field (every other line dark: a dim on the DS's own
  screen, broken lines scaled up), so the button finder saw one screen-sized panel
  and nothing to focus. Continue and Save and Quit are given as targets (stick /
  D-pad, Action; B is Continue), the stripes are hidden and the field (its captured
  picture, the lowest background) darkened instead (gpu2d.c `g_dim3d`), and the
  corner map and HUD stay off. "Save your progress?" is answered like dialogue.
* The title: the title object (pointer at 027E0E20) stays set after the title, and
  lives through the opening replayed after Save and Quit or when the title idles;
  the title layout is used only with its type's table at +0 (0x021897D8) and the
  logo up (+0x14 not 0), else the opening's view. The port's title lettering
  (outline grown by a disc search) is made once per text and size and kept: built
  every frame it held the title to ~15 fps at 1440p.
* Effects made for 4:3 (single.c `edge_cover`): in a letterboxed scene (window 0
  with a top and bottom band), a sharp break in one column of the widened sides on
  70% of the rows, on both sides at mirrored columns (the edge of a model in front
  of the camera; a break on one side only is the scene's own and is left alone)
  counts (3 frames to start, 20 to end; `PH_NOEDGECOVER=1` turns it off). A model
  that ends just short of the wide picture's edge (the flashback's swirl: 3 px) has
  only that strip filled, with its own colour row by row; one that ends near the DS
  screen (the opening's paper story: 40 px in) has the sides closed with the
  letterbox black. (Closing the sides for the swirl was the "4:3 now and then" of a
  playtest.) Houses and floors close and open with an iris that is a black 3D model
  with a round hole, as big as the DS screen: outside cutscenes, when on both sides
  the rows where the widened side shows something have black just inside the DS
  screen's edge (80% of them), the iris is on (1 frame to start, 12 to end). Its
  hole is measured on the rows where both of its edges are inside the DS screen
  (`iris_fit`: chord c on row y gives c² + y² = 2·y·cy + (r² − cy²), a line fitted
  over those rows, rows shortened by dark scenery dropped) and carried across the
  sides, black outside the circle and the world inside it, instead of a 4:3 frame;
  the corner map and the port's HUD step aside meanwhile. While the iris is on and the
  hole is wider than the DS screen (the last frames of an opening iris) no row has both
  edges inside it: then the hole is found over the whole wide picture (`iris_fit_wide`:
  on each row, from each side inward, where 3+ pixels of the model's black give way to
  the lit scene; a circle x² + y² + Dx + Ey + F = 0 by least squares, points more than
  3 px off dropped twice; a third of the points or more on it over 96+ rows, its centre
  near the DS screen's; 3 px outside it 60%+ black, 6 px inside it half lit). The same fit
  starts a closing iris from its first frame, on trial: when one widened side shows the
  model's edge (a break in one column) and a circle of radius 90+ fits (black only 40%
  round it, since past the model's edge the scene still shows) with its centre within 48 px
  of the DS screen's, the cover goes on, and the circle must shrink by 6 px within 8 frames
  or the cover goes off and this start rests for 2 seconds (a house's dark void round its
  lit floor fits such circles too, but doesn't shrink). Stairs and doors in dungeons and
  the spyglass view of an uncharted island close this way.
  The game moves the hole every other frame; its rate of growth (taken from one change
  to the next) carries an opening hole past the picture's corners, where the cover ends
  instead of falling back to a 4:3 frame. `PH_EDGELOG=1` logs the decisions (`[iris]` lines per frame).
  No trigger in normal play on four saves (walking 1,200 frames each).
* Tetra's call at the start of the game (single.c `tetra_vision`: Mercay loading
  after `demo_op`, then demo messages 40 / 41 until 42 or the fade to black after
  41): a swirl that fills the DS screen and no more. Widened, its edges showed, so
  the 3D zoom (`g_3d_zoom` below 1) enlarges the picture to the window's width
  (at most 1.34×), its top and bottom cut.
* Top-screen message boxes (single.c `message_box`): the box is the biggest lit
  patch of the upper screen's 2D picture when other things share it (in
  Bellumbeck's fight a black backdrop and a chart's markers came along before);
  the black behind its rounded corners is cleared.
* The Collection with its screens swapped (touch-screen mode 31) uses the same one
  board as the Collection (it fell to the field's "panel" before and showed only the
  lower screen).
* Rumble (frontend_sdl.c `rumble_frame`, Settings > Controls, off by default):
  Link's health (PlayerManager 027E0FBC +2) dropping shakes every open controller
  (harder for more damage, 0.6 s when it reaches 0); the ship's cannon (assist.c
  `sea_cannon`) sends a short pulse.
* Importing a save (ipc_card.c `save_import`, Settings > Game; control `import
  PATH`): 512 KiB raw, Action Replay .duc ("ARDS" header first: the last 512 KiB
  are taken) or anything 512 KiB plus a footer (.dsv). A 256 KiB file and an empty
  one are refused. The profile's save becomes `<save>.bak`, the data replaces
  g_save (marked dirty), the resume state is forgotten and the program restarts
  (the save is written on the way out).
* The real microphone (`runtime/src/hostmic.c`, Settings > Sound, off by default):
  SDL captures the default microphone at 8 kHz mono; each sample the game asks
  for (touch-screen controller channel 6, about 134 a frame) is the next one from
  a ring buffer, multiplied by the sensitivity (x2 / x6 / x18: the DS amplifies
  its microphone far more than a PC does) and clipped to 12 bits. The game's own
  detector decides. While a button blows or shouts, the button's signal is used.
  `PH_MICWAV=file.wav` (16-bit mono 8 kHz, looped) plays a recording as the
  microphone, also headless, for tests.
* Marking a picture (the torch painting in Astrid's basement on the Isle of Ember;
  assist.c `assist_mark_scene`, single.c `place_mark`): the painting is a map
  object of its own class (overlay 20, vtable 0x02178884; state at +8, marks made
  at +0x64, their places from +0x70). Action in front of it is "Check"; while the
  game waits for marks (state 4) the scene is drawn as two framed pictures side by
  side - your map, with the notes you took, and the painting - with a ring cursor
  on the painting. The stick moves the cursor, Action puts a mark where it is (the
  game places a mark when the pen lifts, so each press is a short tap), and the
  three pips fill. The mouse clicks the painting directly.
* Sailing: the stick steers in real time. The ship's own route (the list of points
  it sails along, which the chart's pen writes; pointer at ov015 bss 0218EE9C) is
  rewritten every frame as a short line from the ship toward the stick's direction
  (relative to the camera), so the ship turns and sails as it would along a drawn
  route, and docking at an island's harbour still happens by sailing into it. With
  the stick released the line follows the ship's heading; Slash clears the route
  (the ship coasts to a stop) or starts it again; a route drawn on the chart is
  followed until the stick moves. From a standstill the game only sets off along a
  route that starts roughly ahead (pushed sideways or back the ship sat still), so
  until it has way on (+0x78 < 0.02) the line turns at most 0.5 rad from the bow.
  Sailing speed (settings: 1.5x, 2x): at sea the ship's position is gPlayerPos
  itself (0x027E0F94; poking it moves the ship, the ship actor's copies follow), so
  each frame the player sails, part of the game's own step is added again; steps of
  a unit or more (warps, docking) are left alone. Not in the Northwestern Sea's foggy
  strip (issue #8; the fog actor 'FGGN' is there, and the ship is inside the box round
  rail 3 of `Map/sea/map01.bin`, x -120 .. -45, z -82 .. 50): the game tests the
  passage as it is sailed, and a sped-up ship was sent back at the strip's end even on
  Romanos's route (Fast and Faster failed, drawn on the chart or steered by stick; the
  DS speed passed). The fog actor stays after the passage, so the box is what limits it.
  The strip's checkpoints look like rail 6 (points marked 0..6 in order). Action fires the cannon (a tap on the enemy
  nearest the middle of the view, else ahead); Roll presses the jump button. The
  The game never turns its sea camera by itself (camera +0x226 stays at the yaw the
  sea was entered with), so while the player steers the hook sets it: behind the
  ship's heading (+0x8C + 0x8000), eased, plus the orbit. Leaving port the game
  opens the chart for a route; it is closed at once (its Back button, once per
  arrival at sea, only while no route exists). The
  right stick (Q/W) orbits the camera: the sea camera's controller (ov000 0209d504)
  places the camera from its look-at point and angles and builds the view matrix,
  so the yaw angle is offset while it runs (an HLE wrap) and the game's culling and
  touch mapping see the turned camera too.
* Items: the item button tapped uses the item at once (R held + a tap at the target
  in front). Held, R stays down (the game readies the item and pulls the camera
  back) and the stick aims: for the boomerang the pen goes down on Link and follows
  a point the stick moves over the ground (0.13 units a frame at full tilt: 30% up
  after a playtest) (projected through the camera each frame,
  so the camera's movement doesn't bend the path); for the hook, hammer, bombs
  and shovel a reticle on the ground does, and release taps there. R is kept for
  24 frames after the release, or the item is put away before it fires. The bow is
  drawn while held: from the second frame the pen is down on the reticle with R held
  (the game draws the bow and turns Link to the pen; with R let go the pen walked
  him), and release lifts the pen with R held for 6 more frames: the shot (a press
  under 12 frames keeps the pen down to 12 first, the game's least draw). The
  reticle's screen point is the one the input projected (`g_aim.rx/ry`), not one
  projected again while the picture is put together: in Crayk's fight the camera
  held the other screen's view by then on every other frame (a second reticle). Bombchus
  are taken out by a tap on the item icon (the touch screen's top-right target), not
  with R: with R the map came up and took a path, but lifting the pen put them away
  (touch-screen mode 13 -> 14 -> 15 -> 1 with no Bombchu sent). The map zooms in on
  Link (mode 13); once Link's icon (16x16 sprite, tile 4) has stood still for 6 frames
  the pen goes down on it and the stick draws. On release the pen comes up, the game
  shows GO!/CANCEL (two sprite buttons, 66 x 42, at y 140) and GO! (the left one) is
  tapped; the Bombchu runs (modes 14, 15, then 1). Released with nothing drawn, the
  map's Back button (bottom left, `map_back_tap`) puts it away: neither a second tap
  on the icon nor R does. Debug: touch-screen mode is `rd32(0x027E077C)`.
* The port's HUD (single-screen, `draw_field_hud` in single.c, icons drawn for the
  port in `tools/hud/icons.py` -> `runtime/src/hud_icons.h`): a Map button (presses
  D-pad down, which opens the map on foot and the chart at sea) and a Hide/Show
  button for the corner map beside it, and at sea a panel with the sailing controls
  (steer, stop/go, cannon, jump, camera) showing the buttons of the device in use;
  words while slow or just out of port, buttons only once under way. Mouse clicks on
  them are handled by `single_click` before they reach the game. At sea the corner
  map sits at the top of the right edge (the ship's Go / Stop panel stands below
  it) and stays up through talk and the spyglass view, as the DS's upper screen
  does: finding an uncharted island (Ciela's "added it to your chart") shows the
  chart while she says it.
* Partners. Goron Temple and Dee Ess Island have a second player character,
  Gongoron (`gPlayerControlDatas[1]`, 027E0FD8 +4; the one in control is
  `gPlayerControlData`, 027E0FCC). `PlayerLink::vfunc_7c(character, immediate)`
  (ov014 0213f504) asks for the hand-over; the game makes it on its next update
  when `func_ov023_02178058` allows. Gongoron rolls with the stick (the walking pen,
  as on foot): checked in the Goron Game and, handed over by the harness, in the
  temple. The harness has `partner N [1]` for this and `teleport X Y Z` (Link's
  own `Teleport`, vtable +0x34) to reach places in a dungeon.
  The player's switch: once Gongoron has joined (Goron Temple B1, after the Hinox),
  the touch screen shows a round button at the top centre (32x16 sprites at x 112,
  y 0 and 16). `assist_partner_icon()` finds it there (dngn_power / boss_power, play
  mode only) and tells who is played (gPlayerControlData 027E0FCC is Link's record,
  `*(*027E0FD8)`, or Gongoron's); the switch key (KB_PARTNER, default R; PB_PARTNER,
  default D-pad up, which then isn't the DS's Up) taps that button, so the game's own
  allow-check and hand-over run. single.c draws the key beside the button. The game's
  line about "clicking my icon" (power 121) names the key ({K:partner} / {PARTNER}).
* Name entry: the keyboard's keys are background tiles, so their centres are listed
  (`k_name_keys`); typed characters (SDL text input) become taps, with Shift first
  for a capital (Caps and Shift tracked from every tap on them); on pads the keys
  join the focus targets. The screen is recognised by its five 32x18 tabs.
* File screen: Nintendo WFC Setup is hidden (its sprites are skipped by the 2D
  renderer via `g_obj_hide`), is no focus target, and touches on it are dropped.
* Crash reports: a fatal stop writes `crash-<date>-<time>.txt` (message, course and
  map, frame, recent functions, the last 300 frames of input) and a copy of the
  save next to the save file, and shows a message box. `pointer-log.txt` there
  records each mouse / pad-pointer touch with where it happened.
* Holding on (push blocks, anything Link grabs rather than lifts): Link first lines
  up with the middle of the nearest face and turns to it; the pen then stays down
  from the moment he takes hold, and the stick slides it from the grab point (never
  fast enough to be a sword stroke) to push or pull, a tile at a time while held.
  Action or Roll lets go ("Let go" shows above him): the game only lets go on a
  fresh touch elsewhere (lifting the pen is not enough, and a touch behind Link is
  read as a pull), so a short tap to Link's side follows the pen-up.
* Gestures: slash (a curved stroke in front of Link), spin attack (a circle around
  him, 1½ turns, kept out of the edge band), roll (a scribble in the screen-edge
  band in the rolling direction, which is what the game's roll detector wants),
  item (R held + a tap at the target). The pen is lifted first when the stick was
  walking, so a gesture is always a fresh stroke.
* Menus, bars, file select: the touchable things are found from the touch screen's
  sprites (tight boxes of their opaque texels; panels, containers and labels folded
  away) and background-tile buttons; the D-pad/stick moves a focus ring between
  them by direction and the action button taps the focused one, B the corner back
  button.
* The map (D-pad down): a pen cursor stands in for the stylus. The stick moves it
  (slow near the centre for detail, fast at the rim), Action held draws (and presses
  the map's buttons under it), Slash switches between the map's pen and eraser, Spin
  draws a straight line (first press marks the start, second draws to the cursor),
  Roll cancels a line or closes the map. A legend beside the map shows the buttons.
  The mouse still draws directly.
* Carrying (pots, rocks, the Boss Key): "Throw" shows above Link; Action throws at an
  enemy in front or well ahead; roll sets it down (a tap at Link's feet).
* "Look at your map" in messages (the little DS icon with its top screen lit, code
  01:15): drawn as the control that shows the map (a D-pad with the down arm lit on
  pads, the M key on the keyboard); D-pad down (or M) shows the map while held.
* DS gimmicks: the microphone (the game samples it constantly) gets loud noise while
  "blow" is held; the lid closes on C / Back+Start.

The control protocol has `assist NAME VALUE`, `targets` and `tgt` (the action target and nearby typed map objects), and `tools/harness`
has a `nopointer` scenario that plays this way.

## In-game text for the PC controls

Phantom Hourglass explains its controls in dialogue: "tap the door", "slide the
stylus", "say something into the Mic", "close the DS", "look at the top screen".
`runtime/data/dialogue.txt` rewrites those pages for the port. Each rule names a
page of a message (three lines, as the message box shows them) by file, message
number and the CRC-32 of the page in the ROM, and gives the new lines for keyboard
and mouse and, where it differs, for controllers, with button tokens (`{A}`,
`{RT}`, `{L3}`, ...) that become Xbox names, Switch letters (B A Y X by place, L, ZR, +) or PlayStation symbols (× ○ □ △, L1, R2,
...). About 90 pages are rewritten: the sword lesson, items, doors, map notes,
sailing, fishing, the Salvage Arm, the microphone and lid puzzles, menus.

The rules hold only text written for the port. `runtime/src/dialogue.c` applies
them when the game loads a message file (`BMGGroups::Load` is wrapped): the file is
copied to port-owned memory at 0x0B000000 with the text section rebuilt, and the
game's record of the file is pointed at the copy (its own heap copy is left for it
to free). A page whose CRC doesn't match (another language or revision) stays as it
is. There is one copy per control scheme, and the loaded files follow the device
the player last touched: a key or mouse button switches the text to keyboard and
mouse, a controller button or stick to that controller's names.

Keyboard keys are tokens too: `{K:slash}`, `{K:action}`, `{KU:action}` (upper case),
and phrases for the walking keys (`{K:movekeys}` "arrow keys" / "WASD keys",
`{K:movekey}`, `{K:downkey}`), so when the player changes a key on the settings
menu (Controls > Keyboard keys, `runtime/src/keybind.c`) the text names their key;
the keyboard copies are rebuilt when a key changes. The port's own prompts
(`single.c`) name the bound keys the same way.

`python3 tools/dialogue/dlgtool.py check` checks every rule against your ROM: the
CRC (`--fill` writes it for new rules), that the page's message codes (pauses,
events, answer choices) are kept in order, and that each line fits the message box
in the game's font for every scheme. `--show FILE` writes old and new side by side
for review (game text: keep it out of the repository). `PH_DIALOGUE=0` shows the
game's own text; `PH_DIALOGUE=<file>` loads rules from a file instead of the built-in
ones.

## Temple of the Ocean King timer

The sand timer only shows on the game's map screen, which the single-screen layout
turns into the corner map (small, and gone when it is hidden), so the port draws it
under the hearts too, pulsing red in the last minute. It is the frames left at +0xB4
of a 0xC4-byte heap object (a UnkStruct_02035064, vtable 0x02057AE0; +0xB8 is the
copy the map shows); `assist_tok_timer` finds it by scanning main RAM while the
course is `dngn_main` and checks it each frame. (Found with save states: poke each
candidate, look, load the state, try the next.)

## 3D on the graphics card

The high-resolution 3D picture (single-screen layout, 2x to 8x) can be drawn by the
graphics card (`runtime/src/gl3d.c`, OpenGL 3.3, the default) or by the software
renderer (`gpu3d.c`, up to 4x). The GPU renderer draws the same polygon list with
the DS's rules: 6-bit colour math for modulate / decal / toon / highlight, alpha
test, translucent blending that replaces where nothing was drawn yet, translucent
polygon IDs that never draw twice on a pixel (stencil), shadow volumes (stencil),
w-buffering, depth-equal decals, fog and edge marking (a post pass), and the DS's
anti-aliasing as multisampling (4 samples at 2x, 2 at 3-4x). Textures are decoded
once by the DS decoder and kept on the card by hash. While something needs the
picture in memory (the software presentation, a scene that cuts pieces out of it)
it is read back into the same buffers the software renderer fills, so the 2D
composition doesn't change; otherwise it stays on the card (next section).
The card is told only what changed from one polygon to the next (`GS` in gl3d.c:
uniforms, masks, stencil and blend state, the bound texture), which takes a
picture from about 25,000 OpenGL calls to a few thousand.
The DS-resolution picture the game itself sees (display capture, two-screen layouts)
is always the software one. No GL library is linked: functions come from
`SDL_GL_GetProcAddress`; any failure falls back to software. `PH_GL3D=0` forces
software (for comparisons). Against the software renderer the two pictures differ
only along anti-aliased edges and by a texel's rounding here and there.

## One camera for two-screen scenes

Fights and set pieces the DS shows across both screens render the top and bottom
halves on alternate frames with the camera tilted between them. Stitching the two
pictures leaves a crease and 30 fps halves. With `g_3d_union` (gpu3d.c, set by
single.c's "one camera" context) each list's clip matrix is widened and moved into
a shared view (`x' = x / sx`, `y' = (y -+ cy w) / sy`, default 2, 2, 1; the game's
box tests follow, so both lists hold the whole scene). Each frame the picture is the
lower half's list plus what only the upper list has (keyed by pre-clip texture
coordinates), mapped into the lower view by a 4x4 clip-space matrix fitted each
frame on polygons both lists share (median error ~0.2 px; outliers dropped in a
second pass). If most shared polygons don't fit (two unrelated shots, like the
shop), the scene falls back to the stitched halves until the course or map
changes. `PH_UNION="sx,sy,cy"` overrides the framing; `PH_UNIONDUMP=frame` dumps
both lists. The game itself reads back the clip matrix (0x04000640) as position ×
projection without the port's zoom or framing: NNS's billboards (`G3d_SBCRender`,
main 02019c14) load what they read as the projection, and with the framed matrix
it was applied twice (bomb flowers' bombs drawn small and toward the arena's
middle). Two-screen fights also draw the 3D on the top screen every other frame, so
a per-frame test of "is the touch screen the 3D field" counts the 3D on the touch
screen in the last few frames (assist.c; see twin notes 42).

## Fishing

Course `sea_fishing`. Waiting for a bite, the upper screen looks out to sea and
the lower one down the line; with a fish on, both look out to sea (the upper one
with the strain gauge at its left and the distance over the line, both 2D); at
the catch one shows Link holding the fish up on the deck and the other the sky.
One camera fused those into a tall view that looked up into a stretched sky at
the catch, so fishing has its own context (single.c `place_fish_view`, "fishing"):
one screen's view as the picture, the upper one's unless it is mostly deep-blue
sky while the other isn't (then the other: measured, the catch shot is kept as
the lower screen's), with the upper screen's 2D layers over it (the gauge at the
picture's left edge, the rest over the 4:3 middle). `PH_FISHUNION=1` restores one
camera. The stick is the stylus (assist.c): pull down raises the gauge, circling
reels; let go at "LET GO!". The pause there keeps this view (as one camera's
pause does), and the fishing and Salvage Arm blocks clear the menu targets (they
return before the code that does, so the pause's Continue ring stayed on).

## The Massive Eye (sea boss before Goron Island)

Sea actor SBOS (the creature) with seven SBEY (its six eyes and one far off), in the
south-eastern quadrant's NPCA list at chart (54, 154), world (-74, 58). It spawns
while sea course flag 60 is clear (the sea Course, `*(*0x027E0E60)`, +0x268 bit 28;
the harness clears it on a later save to replay the fight). The ship is held still;
the fight has its own camera (the sailing camera's look-at basis gave cannon taps
beside the eyes), so the cannon (assist.c `sea_cannon`) projects through `camera()`'s
matrix while SBOS and an SBEY are alive (`sea_boss`), prefers eyes, skips eyes hit
twice (SBEY +0x170 is the hit count) and CNBL (balls in flight), leads a moving eye by
its tracked velocity (`boss_track`) times the ball's flight (about 0.135 units a
frame), and never taps on one of the touch screen's sprites (`touch_obj_at`: Menu,
Route, the sail panel). The sea camera hook leaves the camera to the game meanwhile,
and the sea legend shows only the cannon. Harness: won with Action alone in about
6,500 frames; afterwards the ship sails and docks at Goron Island. If the sailing
camera's update stops (`g_sea_cam` stale), the stick's directions come from
`camera()` instead.

## Widescreen culling

Actors ask whether they are in view before drawing, and some before moving: `ov000:0207a168` (the actor's
`+0xa4` sphere, centre and radius) calls `02088014`, which tests the sphere against the camera's four side planes,
kept in camera space at camera `+0x10c` as `{nx, ny, nz, d}` x 4 (top, bottom, then the two sides; `d` 0). The
camera rebuilds them from the DS's 4:3 view on every game frame in `02087070` (its vtable `+0x20`, called by
`0208dea4` right after the update, `+0x18`). `recomp/hle.txt` wraps it (`hle_camera_planes`, assist.c) and turns the
two side planes out to the wide picture's edges: the half angle's tangent times `(256 + 2 * ext) / 256`. The map's
own tile bounds were already widened (`hle_map_view_bounds`, hle_wide.c). `PH_NOWIDECULL=1` keeps the DS's planes.
A test in Mercay: Linebeck just past the left edge counts as in view with it, off without.

## The shop board's models

The shop board (`single.c place_ledger`) draws each ware's item-get model (`itemicons.c`, `Player/get/gd_*` from the
player's ROM) instead of the cut-out from the counter view: `ware_model()` maps the shop item kind (ActorShopItem +0x158,
`ShopItem_*` in the decomp) to a model (bombs `gd_bmset`, arrows `gd_arrowset`, Bombchus `gd_bomchu`, Heart Container
`gd_heart_utu`, bags `gd_bmbagM/L`, quivers `gd_arrowpod/L`, Bombchu bags `gd_bcbagM/L`, Spirit Gems `gd_minaY/P/C` for
Courage / Power / Wisdom (not `gd_force_*`, Battle mode's Force Gems), shield `gd_shA`, potions `gd_rev_bin`, `gd_rev_binP`, `gd_rev_binY`); a treasure's own ItemId (+0x164,
`mItemId`, 0x30..0x37) gives its model and name. Ship parts and Sold out keep the counter cut-outs (`PH_SHOPCROPS=1`
uses them for every row). The highlighted ware turns (`itemicon_spin`, 72 steps, one turn in 2.4 s) and a picked one
grows into the middle of the list (pictures drawn ahead on a worker thread, every 8th angle first, then 4th, 2nd,
all; `itemicon_spin_near` shows the nearest angle drawn big, so the picture never drops to the row's size while the
set fills). It grows once the game has taken the Action press or click (`ShopView.going`: assist.c `g_pick_frame` and the shop
manager's chosen ware, pointer 02183DE0, state 1, +0x14 >= 0, set ~9 frames after the press and ~30 before Buy / Put back
come up; it stays set while a put-back ware goes home, hence the press's frame too; a press taken by her words never sets
it). The focus is kept by ware (`g_focus_ware`), not by its place on the screen, and after Put back it starts on the ware
last picked (`g_shop_pref` from `g_pick_actor`). The board's `talking` is held 3 frames (with 3D on both screens the
message state reads every other frame, which flickered Continue / Pick). Drawing: the texel's alpha decides the pass
before any lighting, only materials with see-through texels go through the second pass, sp^24 by squaring, and pictures
of 160 px and more are drawn at 2x instead of 3x: about 3x faster (288 px: 50-75 ms -> 16-23 ms natively). Harness:
`iconbench MODEL SIZE N` times N turning pictures; `PH_ICONPHASE=1` logs load / draw / outline times.
The Rupee beside the prices and the wallet is the game's own picture: the shop's Rupee counter on the touch screen
holds it as one sprite (PH: 32x32, 13x20 drawn), found by the hash of its picture (`RUPEE_HASHES` in `single.c`,
`rupee_find()`), cut to its drawn pixels and kept for the session; until seen, the port's pixel-art copy. Drawn at the
old copy's height, a whole-number scale when one is within 15%. `PH_RUPEELOG=1` logs candidate hashes (and `[digits]`).
The digits: the counter's digit sprites (PH: 16x16, 9 px apart, beside the rupee on the same engine) are the group of
one look (shape, size, colours, row) with as many sprites as the wallet has digits; the wallet's own digits tell which
tile is which digit, and all ten lie one after another in sprite VRAM (tile = first + stride x digit, stride = the
sprite's bytes / the 1D boundary), so `digits_capture()` reads 0-9 from VRAM as the engine would draw them (checked:
every visible digit's tile must fit). `price_draw()` draws rupee + digits at `price_k(u)` = round(22u / 13), whole steps. Harness:
`objpng FILE E I` writes a sprite as the engine draws it; `bgcrop E BG X Y W H FILE` a text background's own pixels. The models' materials are cel shaded (polygon
attribute mode 2, toon): `itemicons.c` lights them as the toon table does (light brightness divided by the diffuse
colour, so the texture keeps its own colour) instead of modulating by the grey diffuse (`PH_ICONMODULATE=1` for the
old way; `PH_ICONLOG=1` logs each material). Shared with Spirit Tracks, whose rows
come from its ItemId table. Harness: `iconpng MODEL FILE [SIZE]` writes a model's picture.

## Signing for a letter

The postman's letters (Jolene's challenge on Zauz's island, and every letter after) end with a signature panel: a pad
with the last signature, OK on the left and Rewrite on the right along the bottom of the touch screen. The postman's
request (`field` message 24) stays up the whole time, so the game counts as talking and the touch-screen mode stays
the field's (1): the button layer took Action as "turn the page" and tapped the text box, which does nothing there.
`assist.c sign_buttons()` recognises the panel by that message plus two 70-120 px buttons below DS y 150, one each
side of the middle, and turns the focus ring on for it, starting on OK (`g_sign_pref`). An empty pad shows Rewrite
alone until something is drawn, so then the map's pen comes up inside the pad (draw kind 5: the stick moves it within
DS 48..203 x 101..144, Action held draws, Spin makes straight lines, roll is "Done" and gives the ring back). Found
with the HTW test saves (23-2: Zauz's house before the Pure Metals), at the mailbox by the dock.

## The settings menu's look (menuart.c, single.c `skin_draw`)

- The pieces come from the player's ROM the first time the menu opens (`menuart_load`): each `.bin` is a NARC
  (LZ10-packed or not) holding an NCLR palette, NCGR tiles and either NCER cells (a sprite: its OAM entries drawn into
  one picture, the first entry on top; 4bpp or 8bpp, 1D mapping with the NCER's shift) or an NSCR screen (a
  background: 16-bit entries of tile, flips and palette). A piece can be cropped, is cut to its drawn pixels and can be
  turned a quarter (`ArtSrc.rot`). Nitro SDK formats; sections found by their tags, a member by its name.
- How a piece stretches (`MenuPic`): its borders (l, r, t, b) keep their shape, and the edges and middle are filled
  from its plain part (mx0..mx1 x my0..my1), so a button with a word baked into it ("Fast", "Adventure", "Options")
  has the word painted out first (`ex0..ex1 x ey0..ey1`: each row blended from the pixels just left and right of it),
  so its whole inside stretches with no joins in the grain (`art_nine`); a piece with no borders (the board, the header)
  stretches whole. The backdrop is repeated at whole pixels (`art_tile`).
- One layout for both games (after Spirit Tracks' mockup of its file screen's Options art), in a 640 x 360 design
  fitted to the window (one unit = one pixel of the game's art at 1280 x 720 / 2): the backdrop; the pages stacked on
  the left (`MA_TAB`, the open one `MA_TAB_SEL` and moved out), Back under them (`MA_BACKBAR`, the close box), the key
  hints between them (a save state's picture there on the Game page); the board (`MA_BOARD`) with the header
  (`MA_HEADER`, "Settings" written over its word); each row's name, then its value on a strip (`MA_STRIP`) between
  arrows (`MA_ARROW_L/R`, the chosen row's `MA_ARROW_LS/RS`), a button row as one strip; the pointer
  (`MA_POINTER`) at the chosen row; the scroll bar (`MA_SCROLL_UP/DN`, `MA_THUMB`, greyed when the page fits); the help
  plaque (`MA_HELP`, `MA_HELPICON`). Colours per game (`MenuStyle`). The mouse boxes (tabs, rows, sliders, Back,
  each row's left arrow in `g_menu_larrow`) are filled for the frontend; a click on the left arrow steps back, elsewhere
  on a row forward. The corner map's size preview (`v->peek`) uses the plain board.
- Phantom Hourglass's pieces (`k_ph`): the file screen's green parchment (`Menu/Bg/fileselectBg.bin`, the board); an 8x8
  of the wood screen's waves (`Menu/Bg/woodBg.bin`, rows 192+, tiled: the backdrop); from `English/Menu/UI_sub/
  option.bin` the "Options" plank (0, the header), the "Fast" plank (9: value strips, and turned for the scroll thumb),
  the pale and dark green arrows (6 / 8, 5 / 7; 7 turned for the scroll buttons), the white lined card (22, the help);
  from `fileselect.bin` the teal "Adventure" button (36, every page button since 0.9.12; the open one moved out), the
  purple "Copy" button (7, Back), a little fairy (11, the help's icon); Ciela from `cltItemD.bin` (0, the pointer).
  `ArtSrc.fix` (1: a top border made from the bottom one; 2: a left border from the right one) is there for pieces
  framed on fewer sides; PH uses none now.
- Spirit Tracks: its own table (`k_st`, from its file screen's and Collection's pieces) is filled in by the Spirit
  Tracks port; a game with no table keeps the plain menu and hides the Menu look row. `PH_MENULOOK=0/1` picks a look for tests; harness `menuart DIR` writes the pieces as PNGs.

## Sword clashes (RUB!)

- Jolene (actor PRLD, ov027) and Bellumbeck (GOCT, ov039) lock swords with Link in one state each: the actor's state
  (+0x130) is 15 for Jolene, 9 for Bellumbeck. Each frame the stylus is down (ov000 0x020b12ec) the actor's counter
  goes down by one (Jolene +0x490, Bellumbeck +0x184, both start at 30); at 0 Link wins (states 16 / 11). The state's
  timer (+0x138) past 120 (Jolene) or 150 (Bellumbeck) and Link loses the clash.
- `rub_frame` (assist.c) finds such an actor in the actor list (`clash_actor`); while one is in its clash state, a press
  of Action, Sword, Roll or Spin in the last 20 frames keeps the pen down and moves it in an 8-frame zigzag on the
  touch screen, so mashing rubs at the game's own rate. `assist_gimmick` returns 3 with the progress (1 - counter/30)
  and single.c draws "Mash to rub!" with a bar (`draw_rub`).
- Tested by forcing the state (`poke` of the state, the counter and the timer): Jolene's counter goes 30 to 0 in about
  31 presses and she loses the clash; left alone, the timer runs out and Link is hit. Bellumbeck's counter goes down
  the same way.

## Questions, language, cinema bars, Report a bug, dizziness

- Answers: when a question comes up (`g_nchoice` from 0 to non-zero) its first 20 frames don't take Action (assist.c
  `CHOICE_READY`), so a button held or mashed through the text can't pick an answer.
- Language (frontend_menu.inc `language_apply`, shared with Spirit Tracks; settings.c `language_choice`,
  `os_language`, `language_ds`): the firmware's user settings say the language (bits 0-2 at +0x64: 1 English,
  2 French, 5 Spanish). The game's ARM7 copies them from the firmware image itself, so both copies there (each with a
  CRC-16 over 0x70 bytes at +0x72, polynomial 0xA001, start 0xFFFF) are changed, and the copy at 0x027FFC80.
  "Automatic" follows the computer's language (Windows' UI language, Linux `LANG` and friends). The setting is kept as
  a name ("Automatic", "English", "French", "Spanish"; `PH_LANGUAGE` takes a name or a digit). Enter switches:
  the program restarts and forgets the Continue state (its text is the old language's).
- Cinema bars (single.c `cinema_bars`, setting `cinema_bars`, off by default): the game letterboxes a cutscene with
  window 0 (DISPCNT bit 13, WIN0V a band of 40 to 184 lines). While it does, black bars ease in over the whole canvas
  to a 2.39:1 picture.
- Cutscene focus (gl3d.c, setting `g_dof`, off by default; from Spirit Tracks): while single.c sees that letterbox
  (`g_cine_now`), the 3D's depth is read on a 5x5 grid, the nearest depth is the focus, and what is far nearer or
  farther is blurred (the glow pass's buffers). `PH_DOF=1`, `PH_DOF=2` (as if a cutscene) for tests.
- Report a bug (selftest.c `bug_report`, Spirit Tracks' version; harness command `bugreport`): `bug-report-<date>.txt`
  beside the save with the version, the ROM's game code, revision and SHA-1, the language, the system and processor
  (`cpu_name`), the graphics card, settings.ini with folders left out, and the ends of the log and perf-log.txt (the
  home folder written `~`); then the folder opens and GitHub's bug form (`.github/ISSUE_TEMPLATE/bug_report.yml`) with
  the title, version, graphics card and the file's name filled in by field id. `PH_NO_BROWSER=1` keeps both shut.
- Dizziness (assist.c `no_dizzy_frame`, setting `no_dizziness`, off by default; `PH_NODIZZY=0/1` for tests). The game
  keeps one dizziness meter in Link's roll state, LinkStateRoll +0x12 (s16), changed by
  `LinkStateRoll::func_ov00_020aee58` (USA ov000 020aedf8: r1 the amount, r2 the kind of move; a new kind starts the
  meter from 0; +0x14 = 15, then `020aee24` waits those frames and lowers the meter by 1 a frame). Each roll adds 2;
  each spin attack adds 2 (ov005 02105dd8, kind 1). `LinkStateRoll::vfunc_20` (020aebb0) checks it: at 7 or more the
  roll state's +0x04 is set and Link goes dizzy (the roll state with mode +0x0C 1, ~90 frames; entering it clears the
  meter, 020ae904). Spins pressed again while the meter is up turn into a long spin (LinkStateItem +0x1C kind 8; +0x2C
  counts its frames for the turning, `count x 0x1555`), whose turns LinkStateItem +0x22 counts: at 15 (kind 6) or 17
  (kind 8) turns the chain ends with 5 added, so dizzy. With the setting on, every frame the meter is set to 0 and the
  turn count kept at 12 or less (both objects from gLinkStates, `*0x027E0FDC` [1] and [4], re-read each frame); with
  the meter at 0 the spins stay ordinary spins (kind 6). Measured on Mercay: 14 spins 40 frames apart, 200 frames
  dizzy with the setting off and none with it on (Link spinning on every press); 24 rolls up and down a path, dizzy
  after the 8th with it off, never with it on.

## Pull handles, crested doors, the sun crest tablet

- Pull handle: map object 71 on a wall (ToOK B2). A tap takes hold (Link's state 3); the game then shows a 32x32
  arrow button (frame tiles 297 palette 10, priority 3; arrow tile 293); each touch on it pulls (held, it keeps
  pulling). assist.c `pull_arrow()`, the grab block: Action or the stick toward the arrow touches it, Roll or the
  stick sideways lets go (a tap beside Link). A handle on a block's side (the Temple of Courage) gets a sideways frame
  of other tiles (287 / 289 / 303, same palette and priority; arrow 293 in palette 8): the frame is taken as tiles
  286-304 except 293. Its state (+8) goes 0 -> 3 once pulled.
- Text speed (Gameplay > Text speed): hle_enh.c (core) runs the message window's step again in the frame; assist.c
  `text_speed_frame()` sets what it reads (`g_text_speed`) from the player's choice (`g_text_speed_pick`) each frame,
  0 while a line break that can end the page (any after the page's first line: the talk boxes hold 2 lines a page,
  tablets and statues 3), a code or the text's end is within a frame's extra letters: past the end the extra steps
  wrote the next page's first letters on a line under the page, wiped when the page turned. Also 0 on the frame a page
  starts (not typing as the frame begins) and from a button or the pen down until 12 frames after: a press or tap
  fills the page in one call, a few frames after a tap, and the extra calls then ran on. The step writes a few letters
  a call and crosses line breaks itself; MsgProc +0x122 typing, +0x12C the next character (main RAM, or 0x0B000000 for
  a message with PC wording). Checked by logging each finished page through the opening at Faster (`PH_TEXTSPEED=2`):
  13 pages cut before, none after.
- The shout key's cry: assist.c `shout_frame()`, from `hle_camera_planes` (game context): ov000 020d7ac0 with r0
  020EEC3C, r1 0x115 (the spin attack's cry, as ov005 02105ac4 plays it), r2 Link's position.
- The bow's camera follow: the field camera (ov000 vtable 020e24e4: +0x18 update 02087040, +0x1C projection,
  +0x20 view-space planes 02087070) keeps its position at +0x260 and look-at at +0x26C, written each frame by its
  controller (e.g. ov000 02093288, which eases from the values it finds there) before the update builds the view
  matrix (+0x1C, row 3 the translation) from them; actors' drawing reads them again later. So the offset goes onto
  both in `hle_camera_update` before the original, stays for the frame, and comes off at the next frame's start
  (`aim_pan_undo`, only where a value is still the one left: after a shot a second writer, 0209f8f0, runs between two
  updates in one frame and writes them clean). Shifting the matrix alone moved the map and not the actors; leaving the
  offset on made the controller add it again every frame.
- Item icons and the sprite table's timing: the screens are drawn at VBlank (sched.c `gpu_render_frame`) before the
  game's VBlank handler copies its new sprite table in, and the button layer runs after the drawing, so sprites it
  hides (`g_obj_hide`, by slot) are applied to the next frame's table. When the game moves sprites to other slots (a
  message's arrow blinking on or off) the slots were wrong for a frame: a text sprite of the message box hidden, the
  box's white text sprite drawn again over the item button as its "count". `assist_icons_refresh()`, called from
  frontend_headless.c right before `gpu2d_render_frame`, checks each found sprite's OAM words against the table as it
  is then and looks for them in other slots, or drops the find for that frame. (Other hides set by slot have the same
  lag.) The 2D filter's cache and the text font's cleaned copies are also keyed by the caller's crop now.
- Big chest: map object 90 (state `+8` 3 closed, 8 opening); its reach is a unit more than a small chest's (91).
- Crested door: map object 145; state `+8` 2 idle, 10 its message, 11 waiting for the crest (drawn on the touch
  screen in one stroke over the door's close-up), then 19 / 14 / 16 reading and answering. While 11 the map's pen
  is up (draw kind 4: Roll taps once, which the door reads as a try).
- Sun crest tablet: map object 143 (B8). A tap opens its close-up (touch mode 55, buttons Back and Sea Chart);
  the chart goes through modes 44 (the four seas), 45, 3 and 4 (one sea); closing the lid there presses the crest
  onto the chart. The lid prompt shows from mode 55 until the field is back for half a second.

## The Salvage Arm's dive

The dive draws 3D on both screens in turn: the upper screen watches the ship from the surface, the lower one is
the arm's view. A frame the game ran late swapped the screens without a new list, and single.c filed that picture
under the other screen, so each screen's view flashed the other's. A picture is now filed only under the screen
it was drawn for (`single_pre`). The salvage layout (`salv_view`) shows the lower view, its sides (the game builds
the sea only as wide as the DS screen) in the deep sea's colour, the lower screen's sprites through `draw_hud`.

## Sun shadows, the 2D filter and the HD texture filter (enhancements, shared with Spirit Tracks)

Built in the Spirit Tracks port (its notes: `claude/twin-notes.md`), shared code: `gl3d.c` (sun shadows: a depth map
along the sun, worked out in the polygons' clip coordinates x, y, w, which the game's camera and lens map linearly
from the world, so parallel rays stay parallel; flat-lens polygons neither cast nor receive), `texfilter_hd.c` (the HD
enlargement: each new pixel by a vote of the 4 x 4 texels around it), `single.c` (the 2D filter on the pictures it
places, by role: UI or HUD) and `gl3d.c` / `single_hd2d()` for the main picture's 2D.

At sea PH steers the sun (`assist.c sun_frame()`; on land the shared default is kept, chosen after a
side-by-side comparison): a fixed world direction (`PH_SUNW=x,y,z`) through the game's camera
rotation (+0x1C) and lens (+4 half field of view, +8 aspect) into clip space (`g_sun_clip`), so shadows stay put when
the camera turns; and a reach (`g_sun_reach`, 1.7 times the camera's distance to its look-at point, in clip w): the
sun's view is fitted to what lies within it, only polygons within it cast, and pixels beyond it are left lit. Fitted
to everything, the sun's view at sea took in the sky (dark wedges across it) and the map was coarse. On land the
default sun keeps its direction but gets a reach too (`g_sun_reach_own`, gl3d.c, Spirit Tracks' item 139): 1.7 times
the camera's distance, 40 to 70 (the islands' camera is 35 away: 60), so a cutscene's sky and clouds are left alone
(reported on a graphics card; Mesa's software GL here never showed the shading). Tests: `PH_SUN=1` with `PH_HDSCALE`
set (else the speed guard lowers the 3D to 1x after a few hundred frames and the sun pass stops), `PH_HD2D=0..2`,
`PH_TEXFILTER`. A loaded save state sets Sun shadows back to the player's setting, so a test that loads one turns it on
again with the control command `sun 1` afterwards (`PH_SUN` alone tested nothing there).

Glows don't cast: polygons with a see-through-step texture (A3I5, A5I3: light, haze, sparkles) are left out of the
shadow map as they already took no shadow. Their half-clear texels passed the casters' alpha test (16 of 31), so the
fairy's glow when Ciela gets her memories back (boss_pluck after Crayk, a playtester's state) laid a round dark patch on the
floor and on the wall behind her. `PH_SUNALL` keeps the old way for both.

## Glow, item icons from the 3D models, and the Crisp 2D style (PH, shared files)

**Glow** (`g_glow`, key `glow`: 0 off, 1 soft, 2 strong; graphics card only). The polygon shader has a third output
(`g_t2`, an RGBA8 multisample attachment): in the attribute pass a polygon writes its colour weighted by
`smoothstep(0.42, 1, luminance) * (alpha / 31)^2` with GL_MAX blending; the opaque pass writes 0 there so solid
things in front hide a light. Only polygons whose screen box is at most 40 x 40 DS pixels and 1200 in area glow
(sparkles, Ciela, warp lights, flames), so the sky and light shafts don't wash out. After the post pass: a
quarter-size copy of that buffer, two separable gaussian blurs (wide, then narrow), and a pass that screen-blends
the result onto the picture (strength 1.0, strong x1.8; `PH_GLOW`, `PH_GLOWK`).

**Item icons** (`itemicons.c`, `itemicons_ph.inc`; `g_item_icons`, key `item_icons`). The item-get models
(`Player/get/gd_*.nsbmd` / `.nsbtx`) are read from the player's ROM: NNS dictionaries, MDL0 nodes and the SBC
program (matrix stack), materials, shapes and their display lists, TEX0 (all seven texture formats). A small
software renderer draws a model at 3x and shrinks it: z-buffer, one light and a highlight, textures, translucent
polygons in a second pass, a dark outline. 48 renders are cached (sizes in steps of 16). `assist.c icons_frame()`
hashes each touch-screen sprite's picture (`gpu2d_obj_image`); a known hash (the table in `itemicons_ph.inc`:
model and pose) hides the sprite (`g_obj_hide`) and records where it was; `single.c draw_item_icons()` draws the
model there (1.3 x the sprite's size). Smaller sprites over an icon with a lower OAM index (the count digits) are
hidden too and drawn again on top. Each potion has its own picture (red, purple, yellow: the bottles' contents are
ItemManager +0xBC, u8 x2, Potion_None / Red / Purple / Yellow; ItemManager is `*0x027E0FB4`, its ammo `*(+0xB0)` u16 x11
by equip slot: bombs 4, arrows 5, Bombchus 7; bag sizes +0xB4 / +0xB6 / +0xB8). `PH_ICONDUMP=1` prints the hashes of the touch screen's 8-32 px sprites
(how new items are added); `PH_ICONLOG=1` logs each render's time (3-4 ms at 80 px).

**Text font** (`textfont.c`; `g_text_font`, key `text_font`, `PH_TEXTFONT=1`). Every letter the game writes goes
through NNS_G2dCharCanvasDrawChar (main 020296e0: r0 the canvas, r1 the font, r2 / r3 the place in the canvas,
[sp] the colour, [sp+4] the character; wrapped as `hle_canvas_draw_char`, the game still draws it). The port notes
each letter by canvas; a letter drawn over another of its canvas replaces it. A canvas is tiles (sprites in an
OBJ 1D block, or a background) that the game shows somewhere; where, the port finds in the picture being enlarged
(`single.c hd2d_get`, the field's main picture and the placed text boxes and menus): the letter's own pixels, read
from the game's font in its memory (NNSG2dFont: CMAP / CWDH / CGLP, already pointers), must all be one colour
there and most of its clear pixels another; the place where every recent letter of the canvas fits is kept and
checked again each frame (a canvas not found is looked for again after 20 frames or new letters, and forgotten
after 30 s). There the DS's letters are painted out of a copy of the picture (each pixel from the nearest clear
pixels in its row), the copy is enlarged (the 2D filter's style, or kept as pixels when the filter is off), and
RocknRoll One's letters are drawn over it, each centred on its DS letter with the DS's baseline, in the letter's
colour (`PH_TFEM` the size in DS pixels, 12.6; `PH_TFBASE` a baseline shift). The port's own text (`draw_text`)
draws the same letters at the game font's places. The font is RocknRoll One cut to Latin with fontTools
(`runtime/data/fonts`), built in as `textfont_data.inc` (`tools/embed_font.py`) and drawn with stb_truetype
(`STBTT_sqrt` mapped to `sqrtf`: a new import would move the save states' memory). `PH_TFLOG=1` logs each letter.

**Crisp** (2D filter style 3, `texcrisp_scale_rect` in `texfilter_hd.c`). For each new pixel, a cubic estimate
(half Catmull-Rom, half B-spline) of where it lies between the darkest and lightest of the 3 x 3 nearest texels;
at an edge that goes through a smoothstep (0.3-0.7), so strokes stay sharp and even at any scale, as the
remaster's text does; alpha the same way, see-through texels bled first. With the 2D filter on, the port's own
font (`glyph_mask`) also sharpens its coverage at 1.75x and above and isn't snapped to whole pixels.

## The composed picture as layers

In the SDL frontend the main picture (the HD field view, or the touch screen) is a
texture of its own, scaled by the renderer; the canvas holds only what the port
draws over it, premultiplied (lerp_px blends the alpha byte too, so drawing on a
transparent canvas is exactly "over"). Screenshots, thumbnails, the lid effect and
the harness get the flattened picture (`flat()`). Renderers without custom blend
modes get the old opaque canvas. `PH_COMPPROF=1` prints the composer's time per
part; F10 shows a breakdown per frame.

## The window drawn by the graphics card

`runtime/src/gl3d.c` (`glshow_*`) also draws the window: an OpenGL 3.3 context on
the game's window, shared with the 3D renderer, so the high-resolution 3D picture
never has to leave the card. Per frame:

1. the 3D renderer draws into one of two output textures (front / back, as before);
2. `gpu2d_hd_gl` sends what the 2D engine knows about each DS pixel - what kind of
   pixel is on top, the layer under it, blend factors, master brightness (two
   256x192 textures) - and a shader rebuilds the DS's composition at the high
   resolution on the card (`k_comp_fs`, the same 5-bit arithmetic as the software
   `hd_band`);
3. the frontend draws that texture as the main layer, then the port's overlay
   (premultiplied) over it. Only the parts of the overlay that changed since the
   last frame are uploaded (`single_overlay_dirty`: per 16-row band, the span of
   columns touched this frame or last);
4. the menu, the two-screen layouts, the pointer and screenshots use the same
   few calls (`tex_put`, `tex_draw`, `fill_rect`, `frame_read` in frontend_sdl.c).

Before, every frame went card -> memory (`glReadPixels`, ~12 MB at 6x) -> a
software rebuild of the composition -> two full-window texture uploads through
SDL's renderer. Pictures are identical in both paths (compared pixel for pixel
over a scripted sequence of scenes, on Linux and under Wine).

A scene that needs the picture in memory (the shop ledger, the marking scene, the
one-camera boss view, screenshots, save-state thumbnails) calls `gpu3d_hd_need()`:
pictures still on the card are fetched at once (`gl3d_fetch`), and the renderer
reads back for the next 20 frames.

SDL's renderer remains as the fallback (no OpenGL 3.3, or Settings > Display >
Window drawn by > Compatible, or `PH_GLSHOW=0`); it shares the overlay's partial
uploads. V-sync (Settings > Display, on by default) is adaptive where the driver
has it; fast-forward switches it off while held.

Two costs found on the way, both in every frame of the earlier builds: the
frontend asked `single_canvas()` for the canvas size, which flattened the whole
picture in memory each time (now `single_size()`); and the save-state thumbnail
flattened it once per thumbnail pixel.

### Screen filters (Settings > Display: Screen look, Screen look strength, Colours, Edge smoothing)

Off by default; graphics-card window only (the Compatible window shows none). While any is
on, `glshow_begin` points the window's drawing at a texture of the window's size
(`post_target`), and one pass draws it onto the window just before it is shown or read for a
screenshot (`post_finish`, once a frame; `k_screen_fs`). So everything in the window is
filtered, the settings menu included, and a change shows live behind the menu. In the pass,
in this order:

- **Edge smoothing**: an FXAA-style blend along edges where the contrast round a pixel is high
  (direction from the diagonal neighbours' lightness; the blend kept inside the
  neighbourhood's range, so text and thin lines hold). Window pixels only: steps the size of
  a DS pixel are the 3D resolution's and the 2D and texture filters' work (a version at half
  a DS pixel speckled text and didn't round them).
- **Colours: DS screen**: the picture in linear light (gamma 2.2) mixed a little across
  channels, a little less saturated, blacks lifted and whites lowered slightly, shown at a
  flatter gamma (2.15). Written by eye for this port, not a measured profile.
- **Screen look**, lined up with the DS's pixels: the frontend passes where the game's picture
  starts and how many window pixels one DS row is (`glshow_post_grid`: the canvas or the main
  layer in single screen, the main screen in the two-screen layouts). Scanlines darken each
  row's top and bottom (a `sqrt(sin)` profile); LCD grid darkens thin lines between pixels
  both ways; CRT adds scanlines, a little glow from the light 2 pixels round, an
  aperture-grille mask over every three window columns and darker corners. Each look divides
  by its own average darkening, so the picture's average light stays (highlights clip, as on
  a real screen). The strength (25-100 %) scales the look, and it fades out where a DS pixel
  is under 3 window pixels (a small window), where lines would only make moire.

Settings keys `screen_filter`, `screen_filter_strength`, `ds_colors`, `edge_smoothing`. Tests:
harness `screenfx LOOK,COLOURS,SMOOTH,STRENGTH`, or `PH_SCREENFX` with the same list.

## Where a frame's time goes

`perf.h` / `prof.c`: every part of a frame is timed (game, 2D, 3D, card draw,
card read, HD picture, screen, upload, show). F10 shows the parts on screen, and
while playing the window build appends a line every 10 seconds to `perf-log.txt`
next to the save: where the player is, frames per second and the parts in
milliseconds, under a header with the processor, the window and canvas sizes,
the 3D resolution and who draws the window. `PH_NOPERFLOG=1` switches it off;
`PH_HOSTPROF=1` prints the same to the console.

## No thread-local variables in the renderers

The 2D engine and the 3D rasteriser draw in bands on the worker pool. Their
per-band working state (line buffers, column slicing, affine reference points,
the anti-aliasing edge tests) used to be `__thread` variables. MinGW-w64's GCC has
no native thread-local storage on Windows: every use becomes a call to
`__emutls_get_address`, and these are used per pixel. At sea that made the
Windows build's 1x 3D take 16.5 ms a frame against 3.3 ms on Linux (the picture
at any resolution needs it, so lowering the 3D resolution barely helped). The
state is now a struct passed along (`Line2` in gpu2d.c, `Band3` in gpu3d.c), one
per band; pictures are identical. To check a Windows build:
`x86_64-w64-mingw32-objdump -dr build/win/rt_gpu2d.o | grep -c __emutls` should
print 0.

## Fallback for code the recompiler missed

A call or jump to an address with no recompiled function (code the static scan
missed, a computed jump into the middle of a function, code built at run time) no
longer stops the game: `runtime/src/interp9.c` runs it on an ARM946 interpreter
(`armcore.c`; Unicorn up to 0.9.6) until it returns to the caller. When the interpreted code reaches the start
of a recompiled function, that function runs natively and the interpreter carries on
at the return address; SWIs go to the runtime's own; time moves on every 50,000
instructions, so wait loops see their interrupts. Each address is logged once
(`fallback: ...` in the log). Test: `PH_INTERP=addr,addr` forces recompiled functions
onto the interpreter; with eight of the most-called main-program functions forced
(ARM and Thumb, some calling back into native code), a dungeon walk ends at the same
frame and position as the native run, the picture differing only in animation phase.

## Save states

F5 saves, F8 loads, F6 / F7 choose one of ten slots (also on the settings menu's
Game page). A state is the whole machine at one moment. It is kept in memory and in
`states/slot-N.phst` next to the save file (about 6 MiB each), so states outlast the
run; closing the game during play keeps the moment as `states/resume.phst` ("Continue
where you quit" on the Game page; the game's own next save, half a minute or more into
a run, deletes it, since it would then be older than the save). States never touch
the cartridge save. `runtime/src/state.c` copies memory rather than describing every
part of the console:

* The game and the runtime are linked between two markers (`snap_begin.c`,
  `snap_end.c`; order in `runtime/link_order.mk`), so all their globals (VRAM, I/O,
  the ARM9 registers, GPU command lists, sound, timers, the overlay and dialogue
  state) are one range of memory. The window, menu, settings, key bindings, harness
  link, worker threads and file caches are linked after the end marker and are left
  alone. Scratch buffers the 3D renderer redraws every frame are cut out.
* Guest threads run on host stacks (`threads.c`). They switch with GCC's
  `__builtin_setjmp` / `__builtin_longjmp` (the compiler spills every live register
  around them) and a few instructions that start a thread on its own stack, so a
  parked thread is entirely in its stack memory. A state copies each stack from its
  saved stack pointer up; on Windows the TEB's stack range is switched with the
  thread, as Windows fibers do.
* Main RAM and the threads (their records and stacks; the game's main thread too)
  live in the arena (`arena.c`), a fixed address range (0x5F0000000), and the program
  is linked at a fixed address (Linux `-no-pie`, Windows `--disable-dynamicbase`),
  so a state's host addresses mean the same thing in the next run of the same build.
  The stack protector is off: its canary changes every run and the copied stacks
  hold the old one. The few host pointers in the copied memory that belong to the
  run (the ROM, the dialogue rules, the dispatch chains) are
  registered with `state_keep` and keep this run's values. Each file names the build's
  fixed part (the game's code and the runtime's core, linked first: `runtime/link_order.mk`);
  a build with another fixed part refuses the file. The button layer, menus and window code
  link after it and may change between builds. If the
  arena's range is taken, states fall back to lasting only for the run.
* The ARM7's registers and place are saved as its `Cpu` record and pc (arm7.c); its memory is the
  runtime's own arrays. The copied memory is pinned at fixed addresses from build to build
  (`tools/pin_layout.py`, `tools/layout_pins.txt`): a state saved from play (F5, resume) loads in a
  later build as long as the game's code and the runtime's core are unchanged. On Linux the core's
  constants need two more things (0.9.8): GCC puts string literals and float constants in mergeable
  sections that the linker joins into one block at the first object having them, early in the core,
  and tables of pointers in `.data.rel.ro`, whose end the pins hold; so the movable part was moving the
  core's constants (a state then crashed on load in the ARM7's bus table). `runtime/link_order.mk`
  compiles the movable part with `-fno-merge-constants -fno-pie`, and the Linux build line also names
  where the core's constants are (`g_a7code` and a literal), so a state from a build whose constants
  sit elsewhere is refused with the message. Windows (PE) has neither kind of section.
  One more limit on Linux: a new function imported from a shared library (libc, libm, SDL2) adds 8 bytes
  to `.got.plt`, which sits between the page-aligned end of the read-only-after-start data and `.data`,
  and padding can't move it back (the linker aligns that end to a page); `pin_layout.py` then says the
  build has outgrown its room. So the movable part calls only functions already imported (Report a bug
  opens its pages with calls the program already makes, not `SDL_OpenURL`). Compare
  `nm -D --undefined-only` with the last release when the warning comes up.
* Loading runs on a spare stack, copies everything back and long-jumps into the
  thread that saved, which returns from the save call a second time. A state isn't
  taken or loaded while the game is writing its save.

The harness has `state save N`, `state load N`, `state req save|load|quit|resume N`
(the keys' path) and `state scan` (lists words in the copied memory that point into
the heap: the check for new per-run pointers; files are written in `--control` runs
only with `PH_STATEFILES=1`). Tests: save, play 300 frames, load, replay: identical RAM
and picture; the same across two runs from a file, on Linux and on the Windows build
under Wine.

## Playtest harness

`tools/harness/` drives the port (and the melonDS reference) through `--control`,
a line protocol on stdin/stdout (`run N`, `touch X Y`, `keys ...`, `peek`/`poke`,
`shot`/`shots`, `warp COURSE MAP ENTRANCE`, ...; see `runtime/src/control.c`).
Scenarios load a save, walk, fight, open menus, and checkpoint the game state and
screens; `run.py` compares the port with melonDS at those checkpoints and writes an
HTML report. `single_tour.py` saves the single-screen picture of every save and
every boss fight (warped to directly) for review. Saves go in `build/saves/`.

## Reproducible runs

The DS clock follows the host's local time, and the game reads it, so two runs on
different days (or machines in different time zones) can diverge. `--rtc
"2026-10-14 08:00:00"` starts the clock at a fixed time and advances it with
emulated time; with it, Linux and Windows builds produce identical frames.

## Debugging aids

All off by default; set the environment variable to enable.

| Variable | Effect |
|---|---|
| `PH_POLYLOG=<frame>` | list the 3D polygons rendered (and rejected) around that frame |
| `PH_WAITLOG=<a>-<b>` | trace IRQs, halts and thread switches for frames a..b |
| `PH_PEEK=<addr,...>@<a>-<b>` | print guest words at each VBlank (same flag on `tools/ref/ref`: `--peek`) |
| `PH_WATCH=<addr>` (+`PH_WATCH_FROM=<frame>`) | log ARM9 writes to a main-RAM word with the functions that ran |
| `PH_DUMPAT=<frame>` | dump OAM / I/O / palette / VRAM / main RAM to `build/` |
| `PH_FORCEBG=<hex>` / `PH_LAYERS=<hex>` | force on / mask 2D layers per engine |
| `PH_TIMESTAT=1` | ARM9 busy / idle share of each 300 frames |
| `PH_VPAD="A@100-110,LX=0.8@200-300"` | drive a virtual controller (window mode) |
| `PH_IRQCOST=<cycles>` | emulated cost of an ARM9 interrupt entry (default 512) |
| `PH_DIALOGUE=0` / `=<file>` | the game's own dialogue / dialogue rules from a file |
| `PH_DLGLOG=1` | report dialogue rules whose page didn't match the ROM |
| `PH_DEVICE=kbm\|xbox\|ps` | headless: which controls the in-game text describes |
| `PH_SPULOG=1` | sound capture and channel 0-3 registers once a second |
| `PH_GLSHOW=0` | the window through SDL's renderer instead of OpenGL |
| `PH_MICWAV=<file.wav>` | a recording (16-bit mono 8 kHz) played as the microphone |
| `PH_MICLOG=1` | how many microphone samples the game takes |
| `PH_LEDGERLOG=1` / `PH_LEDGERFULL=1` / `PH_LEDGERDUMP=<dir>` | the shop ledger: its state and kept frames / redraw it whole every frame / write what it grabs from the two views |
| `PH_NODIRTY=1` | upload the whole overlay every frame (to compare against the partial uploads) |
| (harness) `hostkey NAME 1\|0` | a key pressed / let go in the window as the keyboard would (SDL key names such as `-`, `=`, `F9`; with `PH_CONTROL_WINDOW=1`). Sound can be checked with `SDL_AUDIODRIVER=disk SDL_DISKAUDIOFILE=out.raw` (what the speakers would get, after the volume) |
| (harness) `minisize N` | the corner map's size, 0 smallest .. 4 largest (2 normal), as Settings > Display > Corner map size sets it (settings.ini `corner_map_size`) |
| `PH_ONECAM=0\|1` | force two-screen fights to two halves / one camera for this run |
| `PH_WFC=1` | keep the file screen's Nintendo WFC Setup button (it opens now; backing out still stalls) |
| `-DST_CALLTRACE` (compile flag) | crash reports list the last 256 function entries |
| `PH_GLDBG=1` | say why a frame's high-resolution picture wasn't composed on the card |
| `PH_WINSIZE=<w>x<h>` | the window's size at start |
| `PH_CONTROL_WINDOW=1` | the harness with a real window: `winshot PATH` reads the window back, `menutest PATH TAB` runs the real settings menu for three pictures |

## Remarks over the map

Linebeck's short lines at sea (sea.bmg 136-164: "Course set! Let's go!", "Enemy
sighted!", "Hazard ahead! Leap it!") are written on the top screen in a pale box over
the chart, so they would be a smudge in the corner map. `top_remark()` (single.c,
shared with Spirit Tracks' train remarks) finds the box by its near-white rows, keeps
the dark and red letters (not the chart's marks showing through) and shows them in a
caption: at the bottom centre in PH (at sea and in the Ghost Ship battle), under the
hearts in ST.

PH draws the caption again from the text rather than from the DS's pixels (scaled-up
pixels looked rough: the small font's grey edges were lost and the letters came out thin
and broken). Every message passes through `BMGFileInfo::GetEntryINF1` (main:02037214,
the decomp's `func_02037258`), wrapped as `hle_bmg_entry` in dialogue.c, which notes the
latest message per file; `dialogue_recent("sea", ...)` gives its text. When the box is up
and that message is one of 136-164, the line is drawn in the game's dialogue font
(font.c) at the port's size, colour codes kept (any colour but 0 is red), centred, one or
two lines. A check against the DS picture keeps a stale lookup off the screen: the words'
width on the DS must match the text's width in the font (within 6 px + 1/6). Otherwise the
picture is cut as before, now with the letters' grey edges as partial ink.

The DS's own box is then taken out of the corner map. It is sprites on the top screen's
engine: priority 0, palette 14 (the box pieces) and 15 (the words), in the lower third.
Once a remark has been matched to its text, `g_remark_latch` holds that lookup's frame and
assist.c hides those sprites (`g_obj_hide`) for as long as they are up, the lookup is the
same and the port's caption is drawn (not in another layout). A new lookup releases it, so
the next line's box shows for one frame and is matched again.

Harness: `remark` answers the frame one was last shown and `text` / `picture`;
`recent FILE [AGE]` the latest lookup in a file; `remarkforce N` draws sea message N
(skips the width check); `msgat ADDR...` which message each text address lies in.

## Force Gems and pedestals

On the DS the player taps the pedestal while Link carries a Force Gem: the game takes the
tapped spot as the throw's target (`LinkStateInteract` throw offset) and, when it lets go,
`func_ov017_0215e338` (USA ov017 0x0215e298) looks through the 3 x 3 map tiles round that
spot for a map object whose type function (vtable +0x1C) answers 0x15, the pedestal, and
sets the gem there. The port's throw went 3 units straight ahead and its set-down to
Link's feet, so a pedestal was only hit by luck. `assist.c gem_pedestal()`: while the
carried actor (PlayerLink +0x3C = Actor +8 id) is a 'FORC', the nearest empty pedestal
within 3 units (or 3.4 units ahead) is the target of both the action and roll buttons,
tapped where it shows on screen, and the prompt over it reads "Place". Pedestals are
recognised by their type function's code (`mov r0, #0x15; bx lr`) as well as by the map
file; a pedestal is taken when its state (+8) isn't 0 (2: a gem landing, +0x64 refers to
it; 4: set, the gem becomes part of it).

Two input fixes came with it (both affect every scripted tap): the pen resting on Link
after a stick flick is kept down until the game no longer counts it as a tap before a
scripted tap lifts it (a lift then was a tap on Link: set down at his feet); and a scripted
tap waits until the pen has been up for 6 frames (the game reads the pen every other frame
and a release shows in its touch timer about 3 frames late; a shorter gap made the tap part
of the earlier touch, a drag, and no throw happened).

Harness: `spawn TYPE X Y Z` (ActorSpawner::Spawn, ov000 0x020c3fe8, with default options);
playthrough segment `forcegem`.

## Dungeon keys on the HUD

The DS shows a dungeon's small keys at the bottom right of the map screen: one large key
and one small key per key, all one sprite tile (Course +0x260 holds the count, max 8).
`assist.c` finds that group on the map screen's engine (the tile + palette most used at
y 150-180, x >= 100) and, when it numbers keys + 1, hides it while `single.c draw_keys()`
draws the row; `draw_keys` takes the small key's picture from the game's sprite
(`gpu2d_obj_image`) and draws it once per key under the hearts (8 hearts a row, so one or
two rows) at a whole-number scale near the hearts' size, below the sand timer when that is
shown. Harness: `keyshud` (count, frame last drawn).

## The ship's cannon

The Cannon button taps the enemy nearest the middle of the view within 30 units
(assist.c `sea_cannon`). The game files more than foes under the enemy category at
sea; the cannon skips seagulls (KMME), fishing spots (GFIS, BJFS), reefs and rocks
(LOND), buoys (BUII) and shapes that never show (STND). Found with
`tools/harness/seacombat.py`, which sails each quadrant and fights what it meets by
the port's controls (`--mode spots`: goes to each enemy a survey of the quadrant
finds and waits for it to surface; `--mode patrol`: sails and fights what comes).
The harness command `cannon` answers the last shot's target.

**Manual aim** (Settings > Controls > Cannon aim, `cannon_aim_hold_lb` in settings.ini, off by default): with it on,
the frontend reads the item bar button (LB / the DS A key) at sea as `AssistInput.aim` and keeps it from the game (DS A
does nothing at sea). `sea_frame` then moves a crosshair (`g_xh`, DS touch-screen pixels, 6-250 x 6-178: the game can't
take a tap in the widescreen strips) with the left stick, up to 8 px a frame, and doesn't steer; Action taps exactly
there (`sea_fire_at`), moved just off a touch-screen button under it (Go / Stop, Menu, Route, the jump arrow). The
crosshair is drawn as the item reticle (`assist_aim` -> `draw_aim`); the sailing panel switches to Aim / Fire / Jump /
Camera while it is held and adds "Hold: aim" otherwise. Not in the Massive Eye's fight (its own camera). Harness:
`assist aim 1`, `xhair` (the crosshair or none), `sproj X Y Z` (a point through the sailing camera), `PH_CANNONAIM=1`.
Checked: shots at five marked points on the water passed within 0.1 units of each; a sea octorok beaten by manual
shots in 9 (auto aim took 26 at the same one).

## Clips (record and replay)

Shared with the Spirit Tracks port (`runtime/src/clips.c`; its design and checks are in that port's notes). A clip is
a save state at its start (`clips/NAME.phst`, slot 12, saved at the top of `frontend_frame` where save states are
made) and `clips/NAME.phclip`: per frame the button layer's input and outputs (keys, touch, mic), the bytes it wrote to
main RAM / DTCM, a hash of main RAM, the window's direct calls as events (typing, shop, shipyard and frog-warp clicks),
microphone samples and the settings text. A replay runs the button layer on the recorded input, puts back its writes
and applies the recorded ones, so it is exact at any window size or look setting; the first frame whose RAM hash
differs is reported as drift. A clip's start is made inside movable code, so a clip plays only in the build that made
it (checked before loading). In `state.c` only the slot array, the slot bound and a function at the file's very end
changed: states return into the code before `capture`, so nothing there may move (states from 0.9.12 and 0.9.13 load).

**Going back after a replay** (PH 0.9.14 release review): Play first keeps the player's own moment the same way a
clip's start is kept (CL_SNAP: a state saved at `clips_frame_start` once the card is idle, moved to
`states/clip-return.phst`), then loads the clip's start. However the replay ends (its last frame, Select / Stop, an
export done, a clip that won't load) the moment is copied back into the clip slot and loaded (CL_RETURNING); it lands at
the CL_SNAP `state_save` and the player's save comes back then, so nothing the clip's game did (its saves, half-written
card data) carries on. A load refused because the replay's game was saving is asked again (up to 20 times). Another clip
picked while one plays keeps the same return moment. Quitting, restarting the program or importing a save during a
replay puts the player's save back at once (`clips_abandon`; quitting then leaves "continue where you quit" as it was).
Other fixes from that review: the load toast is not shown for slot 12; while exporting only Select is taken; a second
clip in the same second gets "-2"; the WAV's close is checked. (`state.c` is untouched: old states' stacks return
into its code, so even `state_service` must not move; a replay's in-game saves still drop the resume state there.)

Pause, step and seek (forward runs fast; back reloads the start) and export (a PNG per shown picture, `sound.wav` at
32728 Hz) as in Spirit Tracks. Harness: `clip record NAME | stop | play NAME | seek F | pause 0/1 | export NAME |
status` (`PH_STATEFILES=1`; `PH_CLIPPAUSEMS` ends a pause by itself, since the pause loop doesn't read harness
commands). A free camera for replays was tried and dropped (it mostly showed the sides of the world that are never
drawn for the game's camera).

## Self-test, updater and the Windows program

* `ph-native --selftest` (selftest.c): control.c takes its commands from a built-in
  script instead of a pipe. Boot, load file 1 of a copy of the save
  (`selftest/run.sav`), walk, sword, Menu, speed, a save-state round trip; checked
  against the game state, a picture per step, `selftest/report.html`.
* update.c: WinHTTP to `api.github.com/repos/LinkFarore/PH-PC-Recomp/releases/latest`,
  the `-windows-x64.zip` asset, inflated with stb_image's zlib; running exe and DLLs
  are renamed to `.old` (deleted at the next start); the player's files are never
  written. Settings > Game > Updates; `check_for_updates` in settings.ini.
  `PH_UPDATE_API=<url>` points it at a test server.
* The Windows exe is a GUI program (`-mwindows`): its messages go to the console it
  was started from, a new one with `--console`, else `ph-native.log` next to it;
  pipes given by the harness are kept. Icon (from the ROM's banner,
  `tools/make_icon.py`, made at build time) and version resource: `runtime/win/ph.rc`,
  version from `VERSION`.
* First window: as last left (`window_width` / `window_height`), else 16:9
  (1280 x 720, or 80% of a smaller desktop). Widescreen defaults to 16:9.

## Other releases: Europe, Japan (and Korea, started)

The European release (AZEP) is a second program, `ph-native-eur`, built the same way from the decomp's `config/eur`
(zeldaret/ph describes USA and Europe; there is no config for Japan or Korea). Method and checks follow the Spirit
Tracks / Phantom Tracks work on other releases (twin-notes item 142).

- **Reading the dump.** `player_build.sh` / `BUILD-WINDOWS.ps1` tell the release by the header's game code. A raw dump
  of a card has its first 2 KiB of ARM9 code still KEY1-encrypted; the decomp's own extractor (`dsd rom extract
  --arm7-bios`, which `tools/configure.py` passes when `arm7_bios.bin` sits in the checkout) decrypts it, so the build
  takes the player's `bios7.bin` from beside the ROM. Europe is then checked by `dsd check modules -f` against the
  config's per-module checksums, with the extracted modules linked where the config expects built ones
  (`build/eur/build/arm9.bin`, `arm9_ovNNN.bin`, ...). (A dump's whole-file SHA-1 differs from the decomp's table
  even after decryption; the code modules are what matter and all match.)
- **Translation.** `recomp.py --version eur` reads `extract/eur` and `config/eur` and writes `gen_eur/`; the hooks
  are `recomp/hle_ph_eur.txt`: every hook of `hle.txt` moved by the decomp's symbol names (the USA symbol holding the
  address, looked up in `config/eur`, the offset into it kept) and checked by its first four instruction words in both
  ROMs (19 of 19; the BMG loader's third word is a BL, which may differ). The two lists must stay in step.
- **Addresses the runtime reads.** `runtime/include/region.h`: `RGN(usa, eur)` picks at compile time (`-DPH_EUR`), so
  the USA program compiles to exactly the constants it had (checked: the changed objects' `.text`, `.rodata`, `.data`,
  `.bss` byte-identical, so save states carry on). Of the 81 addresses in PH's runtime files, DTCM (0x027E....) and the
  memory map's bounds are the same in both releases; the 23 that moved were found by symbol name (main +0x44 /
  +0x60 in .bss, overlays +0x60 / +0x80, ov003's data +0x8C). Where an address lies in several overlays' ranges, the
  overlay the code means decides (the painting is ov020's vtable, the shop manager ov031's .bss, the title object ov040's,
  the sea's classes ov014-ov015 up to ov015's .bss end). The wrapped originals are called by their European names the same
  way (`RGN(f_main_020372ac_orig, f_main_020372f0_orig)(c)`). The harness warp's record (`WARP_REC`) is a heap object, not a
  symbol: found per release with `PH_LOADLOG=1` (the load's destination record).
- **Game code and launcher.** `main.c` takes `PH_GAME_CODE` (AZEE / AZEP) for `g_game_ph`; `launcher.c` knows both
  releases: a file of the other one is handed with `--game=PATH` to the sibling program (`ph-native` / `ph-native-eur`)
  when it is in the same folder, and the file search prefers the program's own release. The other arguments go along
  (`--selftest`), and a hand-off that can't start the sibling says so in a message box. Each release remembers its own
  file in settings.ini (`rom`, `rom_eur`, `rom_jp`) and Europe its own language (`language_eur`), so with two releases'
  files side by side each program plays its own; the save (`PhantomHourglass.sav`) is shared. `main.c`'s revision
  hand-off (byte 0x1E, Spirit Tracks' Rev 1) goes by the file's game code in Phantom Hourglass (`handoff_release`).
- **Languages.** The European cartridge adds German and Italian folders (`German/`, `Italian/`); Settings > Game >
  Language offers five in `ph-native-eur` (`language_count()`); the DS's language numbers are 1 English, 2 French,
  3 German, 4 Italian, 5 Spanish (`language_ds()`, `language_folder()`). The port's PC wording of messages
  (`dialogue.txt`) has English, French and Spanish pages: in German and Italian the game's own words show.
- **Saves:** the save format is the same; a USA save loads in the European program and plays (complete100 on Mercay).
- **Japan (AZEJ) and Korea (AZEK)** have no decomp config, so the route Spirit Tracks' Japan took (twin-notes item 142):
  - *A config from the dump.* `dsd rom extract` (decrypting with the BIOS) and `dsd init` write a config with every
    function's bounds and sections but no names (`player_build.sh` / `BUILD-WINDOWS.ps1` do this in the decomp
    checkout as `config/jp`). `tools/release_check.py` checks the dump's code modules against their SHA-1 (no ROM
    data in it).
  - *Functions:* each module's (size, mode) sequence aligned with USA's (difflib): Japan 24,023 of 24,608 functions
    pair exactly, Korea 24,108; same-count runs with a changed size pair in order. A hook keeps its offset into its
    function; `recomp/hle_ph_jp.txt` / `hle_ph_kr.txt` (19 of 19; every hook's first four words checked in both ROMs,
    the BMG loader's differing only in its PC-relative loads and BLs). The wrapped originals are called by the hook's
    alias name there (`hle_bmg_load_orig`).
  - *Data: through the code that refers to it.* Every USA relocation to the address (or to its base up to 0x200
    below) inside the module that owns it, mapped to the other release, gives that release's relocation target there;
    the votes agree (checked on Europe first: the same answers as by name). Overlay bounds (the sea's classes) come from
    the overlay table.
  - *What differs:* Japan's DTCM is the same as USA's; Korea's (a later build) has a few DTCM variables 4 bytes lower
    (gGame 027E0614, the message manager 027E0C64, the touch-screen mode 027E0778, ...), which the runtime and the
    harness don't map yet: **the Korean program boots and plays its opening, but the port's controls and screens
    don't follow it, so the build scripts refuse a Korean ROM for now.** Korea's ARM7 program also differs from the
    others', so its blocks aren't compiled (`arm7gen.py` compares the ARM7's SHA-1: the interpreter runs it).
  - *Japanese text:* the game's own font; the port's HD text font has no Japanese letters, so those fall back to the
    DS's. The name keyboard is the kana one: the button-typing of names (Latin keys) doesn't apply; the mouse types.
    `language_folder()` is `Japanese`; the Language row isn't shown (one language on the card).
  - The harness's warp record (`WARP_REC`) is a heap object: USA 021b2e54, Europe 021b2e94, Japan 021b204c.

**Japan's text box and name keyboard** (2026-12-23). A tap on an underlined word in a Japanese text box (a kanji the
game marks in red) shows its reading over it instead of turning the page, and the lines are centred, so the box's
middle (DS 128, 150, the other releases' tap) often lands on one: `TALK_X` / `TALK_Y` are DS (24, 162) in Japan, the
box's left end between its two lines. The name keyboard's "Enter a name" is mainselect 11 (12 elsewhere); its five
tabs (32x32 sprites at y 29, x 10 + 50 n, the open one in palette 8) are kana, Latin (the USA layout, `k_name_keys`),
accented letters, symbols and faces, and it opens on kana. `name_tab()` reads the open tab; on kana the ring gets
`k_kana_keys` (columns at x 17 and 40 + 19.75 n, rows y 63 / 84 / 104 / 124 / 144, then ー, the back arrow and SPACE
on the right); typed letters open the Latin tab first (the back arrow and OK are in the same places on every tab).
The keyboard takes no tap for about its first second, so typing waits 75 frames there (30 elsewhere).

