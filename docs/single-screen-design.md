# Single-screen presentation: design

The question for every scene: *how would this look if Phantom Hourglass had been
made for one screen?* Not "where do we put the second DS screen", but "what does a
player need to see here, and how would a single-screen Zelda show it?"

## Principles

1. **One screen, one picture.** The output is a single 16:9 (or chosen aspect)
   image. A raw DS screen is never shown as a box inside another one.
2. **What you interact with is the picture.** The touch screen (where the game
   expects the stylus) is the main view, rendered widescreen.
3. **The other screen becomes what it is for.** The map is a minimap. A text box
   is a text box over the scene. A second camera is a picture-in-picture bubble.
   Two halves of one tall view are one tall view.
4. **Sized by importance, not by DS layout.** Text is never shrunk below reading
   size; maps shrink to a corner; HUD stays at the screen edges at full size.
5. **Decided from game state.** The game mode, display capture, which engine is on
   which screen and what the "other" screen holds pick the layout every frame. No
   per-scene hacks where a general rule works; per-scene rules only where the
   game does something unique (Crayk).
6. **Input follows the picture.** Clicks, taps and the controller pointer map back
   to the DS touch coordinates of whatever is under them.

## Contexts

| Context | DS shows | Single screen |
|---|---|---|
| Field (land, dungeons, sea) | touch: 3D + HUD; top: map | Main view widescreen with HUD at the edges. Map as a **minimap** in the top-right corner below the item icon, cropped to the map itself (no parchment margin), framed, semi-opaque. Hidden while dialogue halts the game and in letterboxed cutscenes; fades with the picture. **Map peek** (hold M / controller R3) enlarges it over a dimmed view without pausing; a short tap of the same button hides or shows the minimap. It fades to 18% while Link or the prompt's target is under it (or close to its edge). |
| Map on the touch screen (memo drawing, sea chart route) | touch: map; top: 3D | The map *is* the picture now, at full height on the left (its Memo/Erase tools stay where the hand expects them); the live game view is a framed window in the column beside it, over a blurred copy of the scene. |
| Text on the top screen (Ciela hints, Bellumbeck fight) | top: black + message box | The message box alone (its own rounded shape, no black around it) over the main view, at the top centre just under the hearts row, at reading size. |
| Top screen empty (boss rooms: black + floor label) | top: black | Nothing extra: the room is the whole picture. |
| One tall view (Cyclok, Cubus Sisters, Gleeok, Eox, Bellum 1, most cutscenes with 3D on both screens) | both: 3D, top continues the bottom view upward | **Stitched** into one tall picture. Each half is rendered widescreen so the stitched picture is exactly 16:9, so the whole arena is visible as one wide shot. HUD drawn separately at full size at the edges. |
| Two different 3D views (Crayk: arena + Crayk's eye) | both: 3D, unrelated cameras | Main view = the arena (widescreen). Crayk's view becomes a round **POV bubble** at the top, with a soft rim, sized to read Link's position in it. |
| Opening at sea (before the title) | both: 3D, unrelated cameras (sky above, the ship below) | **One view**: the bottom screen's camera at full screen, pulled back (clip-space x/y scaled by 1/1.35, `PH_OPZOOM` overrides) for a wider shot, so there is no seam between two unrelated shots. The top screen's renders, which alternate with the bottom's, are skipped (`g_3d_skip_parity`), which roughly halves the 3D cost there. Ends when the title object (0x027E0E20) appears. |
| Title | top: logo over sky; bottom: "Touch the screen!" over sky | One sky (the bottom screen's, widescreen), the logo layers placed in the upper part, the prompt below. No visible screen boundary. |
| File select | top: logo; bottom: file list | One wooden board covering the screen (the touch screen's board, scaled to cover; a widened tiled BG would repeat its grain). The logo (or the top screen's prompt, "Choose a mode to play.") on the left, the file list on the right at reading size. |
| Two-screen menus (Collection etc.) | top: info panel; bottom: grid; each screen is half of one parchment | **One board**: the top screen's upper frame and the touch screen's panel rebuilt 9-slice into a single parchment the size of the canvas. The top screen's content on its left half, the touch screen's on its right half; the touch screen's corner buttons (Back, exit) move to the board's bottom corners. When a menu doesn't have that shape (no full-screen backdrop layer), the two panels are shown framed side by side. |

## Implementation

* `runtime/src/single.c`: context detection, composition into a canvas (3x the DS
  pixel scale so scaled elements stay crisp), and the inverse mapping for input.
* `gpu2d.c` layer jobs: the compositor asks for chosen layers of one engine, at DS
  or widescreen width, with the backdrop transparent (logos, HUD without 3D,
  map without its border).
* 3D: in stitched scenes both captured 3D frames are rendered widescreen and kept
  per screen; the compositor stitches them directly instead of using the DS's
  captured bitmap.
* The SDL window shows the canvas; the old layouts stay available (F1).
* The harness can dump the canvas (`shots`) and tap points of it (`ctouch`), so every
  context is checked from the saves without playing by hand
  (`tools/harness/single_tour.py`).
* Only the layer renders the current context needs are requested each frame, and
  the top screen's widescreen picture (never shown) isn't drawn: in the field the
  compositor costs about 2 ms a frame on the build machine.
* Widescreen fixes found along the way that also apply to the two-screen layouts:
  a window spanning the DS width (cutscene letterbox) spans the wide picture;
  sprites wholly off the DS screen (HUD buttons slid out for a cutscene) stay off
  the wide picture.

## Input without a pointer

The same question applied to input: *how would this play if the game had been made
for a controller?* The stylus does five jobs in Phantom Hourglass (walking, pointing
at things, gestures, menus, and two hardware gimmicks), and each gets a button that
does that job directly (`runtime/src/assist.c`):

| Stylus job | Button |
|---|---|
| Walk toward the pen | Stick: the pen is held where the wanted ground point is, measured from Link's real screen position and the camera's scale (fitted from the game's own touch-to-ground results), so speed depends only on the stick |
| Tap a person / sign / pot / enemy | Action: the best target in the direction the player steers (people, creatures and blocks by the game's actor category; signs, pots, rocks, bushes, barrels and chests by their map-file type), held with hysteresis. A prompt above it names the control and the verb ("[A] Speak", "[Space] Lift", "[×] Read") in the game's own font: on the DS you see what you touch, here you see what the button will touch. Signs are read from the front, so from behind Link walks round first. Otherwise short probing taps ahead (doors, switches) |
| Hold a block and slide the pen | Action takes hold and the pen stays down; the stick slides it from the grab point (slowly, so it is never a sword stroke); Action or Roll lets go |
| Tap the text box / an answer | Action; answers are found from their bubble sprites, up/down moves a gold ring between them |
| Slash, spin, roll, use an item | Slash, Spin, Roll, Item buttons: the matching stylus stroke, drawn around Link |
| Draw on the map (notes, marks, routes) | A pen cursor on the map: stick moves it (slow near the centre for detail), Action held draws or presses the map's buttons, Slash toggles pen/eraser, Spin places a straight line (two presses), Roll cancels a line or closes the map; a legend in the column beside the map shows the buttons |
| Menus, bars, file screens | D-pad / stick move a focus ring between the touchable things (sprites by their drawn pixels, background-tile buttons), Action taps, B is back. The ring hides while the mouse is used |
| Blow into the microphone | Hold Blow: the game's own breath detector gets what a breath does to the DS's microphone (samples at the rails, fast irregular crossings). A burning candle shows "Blow" for the action button. Optionally the player's real microphone, amplified and clipped like the DS's, with the buttons still working |
| Throw / set down what Link carries | Action throws at an enemy in front or well ahead ("Throw" shows above Link); Roll sets it down by his feet |
| "Look at the top screen" (the DS icon in messages, code 01:15) | The top screen is the map here, so the icon is drawn as the control that shows the map (D-pad down / M); holding it shows the map while the character talks |
| Close the DS | Lid (C / Back+Start) |
| Tap places on a picture (the torch painting, Isle of Ember) | The scene becomes two framed pictures side by side: your map with its notes, and the picture with a ring cursor. Stick moves the ring, Action marks; pips count the marks |

The pointer (mouse, right stick + RT) stays for the few things that are drawing:
map notes and item paths.

## What the game says about its controls

A game made for the PC would tell you to press Space, not to tap with the stylus.
The dialogue that teaches controls ("tap the door", "slide the stylus", "say
something into the Mic", "close the DS", "look at the top screen") is rewritten for
the device in use (`runtime/data/dialogue.txt`, applied to the ROM's message files
as they load by `runtime/src/dialogue.c`):

* Keyboard and mouse: the mouse is the stylus, so "tap" becomes "click"; where a key
  does the job directly (Space, F, G, E, Shift, B, C), the text names it.
* Controller: the text names the button that does the job (Xbox names, or × ○ □ △ /
  L1 R2 on a PlayStation pad), and the pointer (right stick + RT) only where the job
  is drawing or pointing at something on screen.
* Two screens: "the top screen" becomes "your map" (the minimap in single-screen,
  the top screen in the other layouts); "the lower screen" becomes "the screen".
* Riddles keep their wording (the tablet that says to press the crest against the
  chart); the companion's hint that follows names the key.

The text follows the last device touched, so a player who puts the controller down
and picks up the mouse reads mouse instructions from the next message on.
