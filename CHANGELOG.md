# Changelog

## 0.9.2 (in progress)

**New** (both off until you turn them on in Settings > Display)
- **Texture filter**: Smooth, xBR 2x / 3x / 4x or HQ2x / HQ3x / HQ4x for the 3D world's textures.
  xBR and HQ redraw each texture 2 to 4 times larger with rounded edges; see-through outlines
  (leaves, fences) are rounded too.
- **Frame rate**: 60, 120, 144, 165 or 240 pictures a second. The game draws its 3D world about
  30 times a second; the pictures in between are made from its own two newest pictures, so
  there is no added delay. The 2D on top (hearts, map, text) keeps the game's pace.

## 0.9.1

**Fixed**
- The opening story (Niko's pictures): each picture is shown on its own, framed on black, with
  the narration typing out in a band of its own underneath, in sharp letters. Before, the words
  were laid over the picture in thin letters, came and went while a line was still short, and
  the picture's wide sides showed the room it's set up in.
- Oshus's sword lesson names your buttons for the side slash ("sketch a line" lines).
- Grandpa's number sign on Mercay shows the "Read" prompt.
- Drawing on the game's drawing panels (the number sign, crest doors, the Cyclone Slate) uses
  the same pen and the same button guide as drawing on the map.

## 0.9.0 (first public release)

The first release of the port as a ready-to-run program: download, add your own game and
BIOS files, play.

**New in this release**
- Goron Temple: a key (R) and controller button (D-pad up) switch between Link and Gongoron,
  with a prompt beside the game's own switch button; Gongoron's line about "clicking my
  icon" names your key.
- At sea, Linebeck's remarks ("Course set! Let's go!", "Enemy sighted!", "Hazard ahead! Leap
  it!") are shown at the bottom of the screen, written out in the game's dialogue font at
  full sharpness (red words kept red), readable at every corner-map size; the game's own
  small box no longer covers the corner map while he talks.
- Force Gems: carrying one near an empty pedestal, the action or roll button sets it on the
  pedestal ("Place" shows over it). Before, the gem was thrown straight ahead or dropped at
  Link's feet, so placing it took exact positioning.
- A button pressed just after a short flick of the stick no longer sets down what Link
  carries (or picks up / talks) by accident.
- Dungeon keys are drawn under the hearts instead of in the corner of the map.
- The ship's cannon aims at enemies only: before, it could spend its shots on seagulls,
  fishing spots and rocks while an enemy closed in.
- The corner map no longer fades for the whole voyage at the Large and Largest sizes.
- Widescreen (16:9) and a 16:9 window from the first start; the window's size is remembered.
- Windows: no console window, the game's icon and version, `ph-native.log` for bug
  reports, a self-test (`Run self-test.bat`) and an in-game updater (Settings > Game).
- Spirit Tracks port fixes shared with this one (fade sheets, focus ring fades, save log).

**Known gaps**
- Drawing panels: the Cyclone Slate is tested; Grandpa's number sign on Mercay and the
  crest doors use the same panel but haven't been played through in a test yet.
- Minigame result screens (the Goron Game, Harrow's digging, the Treasure Maze's Quit)
  need a check by buttons.
- No Linux download (build from source).
- Music and sound effects share one volume.

## Earlier (private playtests)

Builds 1-22 for playtesting: the recompiler and runtime, the single-screen design,
pointer-free controls, the dialogue rewritten for PC controls, the shop ledger, the
shipyard, save states, profiles, texture packs, the GPU renderer, corner-map sizes and the
in-game volume.
