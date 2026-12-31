# Changelog

## 0.9.15

**Fixed**
- **The Grappling Hook aimed with the item button now hooks moving creatures.** Its target stayed where the creature was
  when you started aiming, and the hook flew to the floor a little short of it, so a Stag Beetle's mask (Temple of Ice)
  wouldn't come off. The target now follows the creature and the hook goes for its body, as a tap does on the DS (the
  mask still only comes off from the front, as on the DS). Moving the target with the stick works as before.

Save states from 0.9.12, 0.9.13 and 0.9.14 load in 0.9.15.

## 0.9.14

**Added**
- **Clips: record a stretch of play and watch it again** (built with the Spirit Tracks port). Settings > Game > Record
  a clip (or Ctrl+F12) starts one, and Enter there (or Ctrl+F12 again) stops it; clips are kept in the clips folder
  beside your save. Play shows the clip exactly as it happened, at any window size and with any look settings, and when
  it ends (or you stop it) the game goes back to where you were when you pressed Play; your save file is never touched
  by a replay. While it plays, Start pauses; paused, . or R (or RB) steps a frame, , (or LB) steps a frame back, [ and ]
  (or the D-pad's left and right) jump a second; Select (or Backspace / Esc while paused) stops. Export writes every
  picture as a PNG at the window's size and the sound as a WAV into clips/NAME-export, then also goes back. A clip plays
  only in the same program and version that made it (the Windows and Linux programs and each release have their own).

**Fixed**
- **The fog into the Northwestern Sea sent the ship back to the start even on the right route** (issue #8) when
  Settings > Gameplay > Sailing speed was Fast or Faster. The game checks the passage as the ship sails it, and the
  sped-up ship failed that check at the fog's end every time. The ship now sails at the normal speed in that foggy
  strip on the Northwestern Sea's west side, and at your chosen speed everywhere else. Following Romanos's route on the
  chart or steering it with the stick both get through.

Save states from 0.9.12 and 0.9.13 load in 0.9.14.

## 0.9.13

**Added**
- **Aim the ship's cannon yourself** (Settings > Controls > Cannon aim > Hold LB; Auto, as before, unless you choose
  it). At sea, hold the item bar button (LB, or X on the keyboard): a crosshair comes up, the left stick moves it while
  the ship keeps its heading, the right stick still turns the camera, and Action fires exactly at it. Let go and the
  cannon picks the foe again. The sailing panel on the left shows the buttons for it.
- **Japanese release: names by controller.** On the name keyboard the focus ring moves over the kana (and over the
  Latin keys on their tab), and letters typed on a keyboard go on the Latin tab.
- **Screen filters** (Settings > Display; all off by default, graphics-card window only): **Screen look** Scanlines,
  LCD grid (the DS's own pixel grid) or CRT (lines, a little glow, a colour mask and darker corners), lined up with the
  DS's pixels at any window size, with a strength from 25 to 100 %; **Colours: DS screen**, softer and slightly greyer,
  closer to a DS's own screen; and **Edge smoothing** for the fine jagged steps in the whole picture. They show live
  behind the settings menu.

**Fixed**
- **Japanese release: talk no longer sticks on a page.** The action button tapped the middle of the text box, and where
  an underlined word sat there (a kanji with its reading) the game showed the reading instead of turning the page:
  Gongoron's thanks in the Goron Temple, for one, never ended, so his switch button never came. It now taps the box's
  free end.
- On the name keyboard the controller's focus ring could keep jumping back to OK (all releases).

Save states from 0.9.9, 0.9.10, 0.9.11 and 0.9.12 load in 0.9.13 (USA).

## 0.9.12

**Added**
- **The European and Japanese releases are playable.** Europe (AZEP) in English, French, German, Italian or Spanish
  (Settings > Game > Language), Japan (AZEJ) in Japanese. Each has its own program in the download, `ph-native-eur`
  and `ph-native-jp`, beside `ph-native`: start any of them (or a shortcut to `ph-native`) and the program that plays
  your game file takes over. A raw dump of a card works as well as a decrypted one. Saves carry over between
  releases. Building from source works for them too (the same build scripts; put your `bios7.bin` next to a raw dump
  while it builds). On the Japanese release names are typed with the mouse (the kana keyboard isn't on the buttons).
  The Korean release isn't supported yet.
- **Works with RecompLauncher.** Each release now carries a `recomplauncher.json`, so
  [RecompLauncher](https://recomplauncher.com) can set the game up from your own `.nds` (and DS BIOS files, if you pick
  them there) and start it with one button; it also backs up your save. Started from the launcher, the game leaves
  updates to it (Settings > Game > Updates says so). The Linux files also come as a `.tar.gz`, which the launcher
  uses. Scripts and shortcuts can hand the game its file too: `ph-native --game=PATH`.
- **The shipyard's Customize is one board.** The ship stands in the middle in the game's gold frame, live: the camera
  turns to the kind of part you choose and shows the part you try on in place. The eight kinds sit around it, each with
  the part it has on, and the chosen kind's drawer below holds every part of that kind you own, with how many, the one
  attached marked and the game's description of the one you point at. The stick (or the arrow keys) chooses a part and
  the kind (left and right, up and down), and the item buttons also step through the kinds. Action tries a part on and,
  pressed again, attaches it. Back puts a part you tried on back, or leaves. The mouse works on everything. It is all
  the game's own art, models and words, and the game's own screen does the trying on and attaching underneath.
- **Link shouts when you press the shout key** (the microphone key: L3 on a controller), with the spin attack's cry, so
  a shout at a Pols Voice is heard. At most once every half second.

**Changed**
- **The bow is drawn as soon as you press its button:** Link notches an arrow and turns toward the aiming reticle
  while you hold the button, and the arrow flies the moment you let go (it was notched only after you let go, half a
  second late). A tap fires at what is in front. While you aim, the camera slides toward the reticle, so you can aim
  past the edge of the screen; it stays put until the arrow is away, then eases back.
- **Crayk's fight (Temple of Courage):** Crayk's entrance and name card fill the screen, and the round view through
  his eye comes as soon as the camera drops to his eye. The arena is drawn at the full resolution (it was the
  DS-sized picture), on the graphics card, so the fight runs at full speed.
- **Settings menu:** the page buttons on the left are all the file screen's teal button now (they were wooden planks),
  the open page standing out to the right.
- **Report a bug:** your user name is replaced by "(user)" wherever it shows in the log (another drive, a USB stick),
  as the home folder already was; the log line names only the report's file.

**Fixed**
- **Building from source on Linux from a download or a clone.** GitHub's downloads and clones made from Windows don't
  keep the scripts' "executable" mark, so `./BUILD-LINUX.sh` stopped with "Permission denied" (and so did the build it
  starts). The scripts now call each other through `bash`, and the instructions say `bash BUILD-LINUX.sh`.
- **Settings > Display was missing its last rows** (Corner map onward: Corner map size, Texture pack, Save textures,
  Frame counter, Two-screen scenes, V-sync, Window drawn by). A page held 16 rows at most and Display has more; the
  limit is 32 now.
- **Fast and Faster text lost the first letters of a page** ("The number" came out "e number", "I'll" as "ll"), and a
  stray mark showed under the page before: the extra letters typed past the page's end. The end of each page now types
  at the game's own pace, in the two-line talk boxes too ("ere's no such thing as a Ghost Ship!"), and so does a page
  skipped with Action or a tap (the page fills at once; the extra letters ran on into the next page).
- **Flicker in dialogue with Item icons on:** every so often (as the message's arrow blinked) a piece of the message box
  went missing for a frame and a white block or a misplaced item showed by the item button. The item button's sprites
  were found a frame before the screen was drawn, and the game had moved its sprites to other slots in between; they are
  checked again right before drawing now.
- **Some large chests showed no "Open" prompt** (one in the Temple of Courage holding the Bow): that kind of chest
  wasn't recognised, and its reach was too short for its width.
- **The Collection opened as the shipyard's "Customize your ship" screen** in some places on land (the field's 3D stays
  on under it there, as at the shipyard).
- **Sun shadows on the sky and clouds:** on land (in cutscenes, where the sky is in view) the sun's shadows reached out to
  the sky and clouds and laid dark shapes across them. Shadows now stay within the scene around the camera, as at sea.
  Glows (a fairy's light, haze, sparkles) no longer cast shadows either: when Ciela gets her memories back after Crayk,
  her glow put a round dark patch on the floor and the wall behind her.
- **Bombchus could not be sent:** the map came up and a path could be drawn, but letting go put the Bombchu away again.
  Hold the item button: the map comes up, the stick draws the path from Link, and letting go sends the Bombchu (GO! is
  pressed for you). Let go without drawing and the map goes away. The mouse works as on the DS (click the item icon,
  draw, click GO!).
- **The aiming reticle doubled in two-screen fights** (Crayk's): a second reticle, further off, flickered on every
  other frame, placed through the other screen's camera.
- **Pull handles on a block's side** (the Temple of Courage) can be pulled: the side handle's arrow button wasn't
  recognised, so Link held it and nothing happened.

Save states from 0.9.9, 0.9.10 and 0.9.11 load in 0.9.12 (USA).

## 0.9.11

**Added**
- **The settings menu in the game's own look.** Esc opens it as one of the game's own menu screens: the file screen's
  green parchment as the board under an "Options"-style wooden header, the pages as wooden planks stacked on the left
  (the open one the file screen's teal button), each setting's value on a plank between the Options screen's green
  arrows, Ciela pointing at the chosen row, a scroll bar at the board's side, the help on a card along the bottom, a
  purple Back button, and a pale wood pattern behind it all. Every piece is read from your own copy of the game when the menu first opens; nothing of the
  game comes with the program. Settings > Game > Menu look switches back to the plain menu.
- **Sword clashes by button.** When Jolene and Bellumbeck lock swords with Link and the game asks you to rub the touch
  screen, mashing Action, Sword, Roll or Spin rubs for you, and a "Mash to rub!" bar shows how close you are. Mouse
  rubbing still works.
- **Dizziness** (Settings > Gameplay, "As on the DS" by default): set it to Off and Link never gets dizzy, however many
  rolls or spin attacks he does in a row; he keeps rolling and spinning for as long as you press.
- **Cutscene focus** (Settings > Display, off by default; needs the graphics card): in the game's own letterboxed
  cutscenes, what is far in front of or behind the subject is softly blurred, like a film camera's focus. Play stays
  sharp. (From the Spirit Tracks port.)
- **Language** (Settings > Game): Automatic (your computer's language), English, French or Spanish, the three
  languages on the USA cartridge. Choose one and press Enter: the game restarts at the title; saves stay. The port's
  own wording (keys and buttons) stays English.
- **Cinema bars** (Settings > Display, off by default): when the game letterboxes a cutscene, black bars frame the whole
  picture like a film (2.39:1) instead of only the DS-sized middle. Single-screen layout.
- **Report a bug** (Settings > Game): writes `bug-report-<date>.txt` next to your save, with the version, which ROM
  (its code and SHA-1), the language, the system, processor and graphics card, your settings (folders left out) and
  the end of the log and of `perf-log.txt`, then opens that folder and GitHub's bug form with the version and graphics
  card filled in, to add the file to. Nothing is sent by itself.
- **Settings pages scroll** when they have more rows than fit, instead of shrinking the text.
- **Slow frames are logged:** a frame that takes over half a second writes a `[perf]` line to the log, with where the
  time went, to help with reports of stutter.

**Fixed**
- **Answers aren't skipped by a held button.** When a question comes up (Yes / No and the like), a press in the first
  third of a second no longer picks an answer, so mashing through text can't answer for you.

**Changed**
- **The shop board's prices use the game's own Rupee and numbers.** The Rupee and the digits beside each price, under
  the enlarged ware and in the wallet are the game's own (from the shop's Rupee counter), drawn crisp in whole-pixel
  steps, instead of the port's pixel-art Rupee and its smooth font.

Save states from 0.9.9 and 0.9.10 load in 0.9.11.

## 0.9.10

**Changed**
- **Shops show the real items.** Each ware on the shop board is drawn from the game's own 3D item model, read from
  your ROM: bombs, arrows, Bombchus, bags and quivers, Heart Containers, Spirit Gems, the Wooden Shield, potions, and
  Beedle's treasures, which are now named (Ruto Crown, Pink Coral and so on) instead of "Treasure". The highlighted ware
  turns slowly in its row, and a picked ware comes forward, enlarged and turning, with its name and price, until you
  buy it or put it back. Ship parts keep their pictures from the counter. (From the Spirit Tracks port's new shop.)
  - The models are lit the way the game lights them (its cel shading), so bombs, the crown and potions are no
    longer dark, and the potion glass is clearer.
  - Spirit Gems use their adventure models (the Battle mode Force Gems were shown before).
  - A picked ware comes forward as soon as the shopkeeper takes the press, not when Buy and Put back come up. A press
    she doesn't take (while her words are still coming) no longer shows the ware coming forward and going back.
  - After Put back the ring stays on that ware, not the first one, and it no longer jumps to the ware above or below
    while she talks.
  - The board's buttons no longer flicker between Continue and Pick / Leave.
  - The item pictures are drawn about three times faster, so the turning ware no longer slows the game, and the enlarged
    ware stays sharp while its pictures are drawn instead of changing between a small and a large picture as it turns.
  - Models with jointed parts (such as the Ruto Crown) are no longer drawn squashed. (From the Spirit Tracks port.)
- **Sun shadows** no longer darken see-through things such as glass, water and light beams. (From the Spirit Tracks port.)
- **Text font:** the new letters find their place sooner while a line is still typing. (From the Spirit Tracks port.)

**Fixed**
- **Signing for a letter.** When the postman brings a letter (Jolene's challenge, and every letter after), the
  game asks Link to sign for it. With a keyboard or controller there was no way past that panel: Action did
  nothing, and only a mouse click on OK worked. Now the gold ring comes up on OK, and the stick moves it to
  Rewrite. When the pad is empty (the first letter of a new game, or after Rewrite), the drawing pen comes up
  inside it: move it with the stick and hold Action to sign, then press roll ("Done") and choose OK.

Save states from 0.9.9 load in 0.9.10.

## 0.9.9

**New** (looks in Settings > Display, all off by default, after the "remastered" look of fan videos; they
need the graphics card: Settings > Display > 3D drawn by: Graphics card)
- **Sun shadows: Off, On.** The sun casts soft shadows from people, trees, cliffs, walls and enemies onto the
  world (the DS's round shadows under people are left out while it's on). At sea the sun stays put in the world
  as the camera turns, and the sky and the far sea are left alone.
- **2D filter: Off, All, All but the HUD.** The game's 2D pictures (text boxes, menus, maps, the hearts, item
  button, tabs and corner map) are redrawn with smooth rounded shapes instead of big pixels. "All but the HUD"
  keeps the field HUD as the DS's pixel art and smooths the rest. Only the parts that change are redone.
  Its style (Settings > Display > 2D filter style) is HD, xBR 4x, HQ4x or **Crisp**: Crisp keeps the text's
  strokes sharp and even, like the remaster's text, and suits text and line art best. With the 2D filter on,
  the port's own labels and prompts are drawn sharper too.
- **Text font: Game (DS), RocknRoll One.** The game's text (talk, answers, signs, menus, the file screen) and the
  port's own labels are drawn in RocknRoll One, a smooth font (built in, SIL Open Font License), at the picture's
  full resolution, each letter where the DS puts its own and in its colour, so every line fits as before. Symbols
  the font hasn't got keep the DS's drawing. Text already on screen when the setting is turned on (or when a save
  state is loaded) changes with the next line.
- **Glow: Off, Soft, Strong.** Small bright lights (Ciela, warp lights, sparkles, torches' flames, glowing
  eyes) give off a soft glow. Large bright areas (the sky, light shafts) are left alone.
- **Item icons: DS pictures, 3D models.** The Items bar and the item button show the game's own 3D models of
  the items (the same ones Link holds up when he finds them), shaded and outlined, instead of the DS's small
  pictures. They are drawn from your ROM when first needed; nothing is shipped with the port. So far: the
  boomerang, bombs, bow, Bombchus, Grappling Hook, Hammer, shovel and bottles of red, purple or yellow potion (an
  empty bottle keeps the DS picture).
- **Texture filter: HD 4x and HD 6x.** Each texture's areas of one colour become smooth rounded shapes with clean
  edges, its dither patterns soft blobs, its gradients stay gradients. The work runs beside the game: on entering
  a new place the plain textures show for a moment and the HD ones replace them as they are made.

**Changed**
- Widescreen: people, enemies and other things at the sides of the wide picture are no longer treated as off
  screen. The game skips drawing (and for some, moving) anything outside the DS's 4:3 view; that view's sides
  are now the wide picture's edges, so things don't pop in near the sides.

**Fixed**
- Pull handles on walls (the Temple of the Ocean King's B2): Link took hold of the handle but nothing would pull
  it. "Grab" shows over a handle; once Link holds it, Action (or pushing the stick away from the wall) pulls it,
  and Roll, or pushing the stick sideways, lets go.
- Crested doors (the Temple of the Ocean King): the drawing pen now comes up on the door, as on the map: the
  stick moves it, Action held draws the crest in one stroke, Roll leaves.
- The sun crest tablet (the Temple of the Ocean King, B8): nothing said that the sea chart is pressed onto the
  crest by closing the lid. From the tablet's close-up a prompt says to open the Sea Chart and hold the lid
  keys, until the chart is put away.
- Running down and right (or down and left) and rolling opened the Items bar (or the Menu bar) instead: the
  roll is now drawn clear of those buttons.
- Molida's hideaway: "Open" stayed over the chest after it was opened; the book's "Read" floated over the stool
  and Action didn't read it. Opened chests show no prompt, and a book on a desk is read from the desk.
- The Salvage Arm: the dive flickered (the sea flashed between two views every few frames) and the wide
  picture's sides showed bare light blue panels. The dive is now one steady view with the deep sea's colour at
  its sides, with the arm's hearts and its depth line.
- Fishing was shown at the DS's resolution on every other frame (it looked blurrier than the rest of the game);
  it now stays at your 3D resolution.
- The sea creature off Molida (after the Sun Key): the camera kept turning away from it while sailing round it.
  It now looks past the ship at the creature, so the stick's left and right circle it and the cannon has it in
  front.

**Save states:** states from 0.9.8 and earlier don't load in this version (the game code changed for the
widescreen view). Your in-game saves are fine.

## 0.9.8

**New**
- The Cyclone Slate without drawing: opening the Slate at sea shows the whole sea chart with the six Golden
  Frogs, each marked with its symbol and the island it is by (frogs you haven't found yet are grey). Choose one
  with the stick, arrow keys or the mouse and press Action: the port draws its symbol on the stone and the
  cyclone takes you there. "Draw it yourself" (the item button) still lets you draw a symbol with the pen or the
  mouse.

**Fixed**
- The Menu bar at sea early in the game (before the Salvage Arm and the fishing rod): no button could be chosen,
  no selection ring was drawn and the stick steered the ship instead. The ring now shows on Save, Collection, Sea
  Chart and the Slate (Collection and Sea Chart had also been one button), and the stick moves it.
- The Cyclone Slate showed only the bare stone early in the game (it wasn't recognised before the sea items
  later in the game were found); the frog chart now comes up whenever the Slate is open.
- Going into dungeon stairs and doors, and spotting an uncharted island (the spyglass circle round it),
  the closing circle is now clean from its first frame: before, the first frames showed black bands at
  the DS screen's edges with the scene still visible beside them (and the hearts and map labels), until
  the circle had shrunk inside the screen.
- Beedle's shop showed no item pictures: one ware (the treasure necklace, a ring of beads with nothing
  in its middle) was never found on the counter, and the pictures were kept only when every ware was
  found. The necklace is now found, and a ware that still can't be cut out is shown as a framed piece of
  the counter view instead of leaving every row empty.
- Fishing: the strain gauge (with its Danger mark) and the distance in yards weren't shown; they are now, the
  gauge at the left edge and the distance over the line. The controls reminder moved to the top right.
- Catching a fish: the camera looked up into a stretched sky with Link small at the bottom; it now shows Link
  holding the fish up on the deck, as the DS does.
- Pausing while fishing left a gold selection frame where Continue had been after going back to the game.
- The Collection opened from the Menu bar at sea showed the shipwright's "Customize your ship" board.
- The Fish button on the sea Menu bar (once you have the rod) can be chosen with the stick.
- The sea Menu bar early in the game, in widescreen: the green half ended in the middle of Sea Chart's label,
  and a light blue strip with a stray letter filled the gap. Now the green half runs on to the blue half at the
  right edge, each with its own frame.
- The Massive Eye, the fight on the way to Goron Island: the cannon aimed through the sailing camera, but this
  fight has a camera of its own, so Action's shots went beside the eyes. Action now aims at the eyes through the
  fight's camera, a little ahead of where a moving eye will be, skips eyes already closed and cannonballs in
  flight, and never taps the Menu button (a shot there opened the Menu bar mid-fight, and the next one the
  Collection). The controls reminder shows only the cannon during the fight. In testing, the fight is won with
  Action alone and the ship docks at Goron Island afterwards.
- Pressing Action on a sign or a pot while still holding the stick after a run (with Direct movement)
  sometimes did nothing: Link ran on past it (off a ledge into the sea, on the Isle of Ember). Now he
  stops for a moment, goes to the thing and acts, and the stick waits until you let go of it or he has
  acted.

Save states: states made by 0.9.7 or earlier don't load in this version (the Menu bar's widescreen fix is in the
program's core; on Linux the core's constants also had to move so that future updates can't move them again).
The game says the state was made by another version; your in-game saves are unaffected.

## 0.9.7

**New**
- A Linux download: `Phantom-Hourglass-PC-v0.9.7-linux-x64.zip` (64-bit; needs SDL2, which most
  desktops already have, and glibc 2.38 or newer: Ubuntu 24.04, Fedora 39, Debian 13, Arch or later).
  On Linux the first launch now asks for the game and BIOS files with the desktop's file chooser
  (zenity or kdialog) when they aren't next to the program, as Windows does.

**Changed**
- The DS's second processor (sound, touch, the clock, saving) now runs on the port's own ARM
  interpreter instead of the Unicorn library, and the code it runs most is compiled ahead of time,
  so that part takes less of the PC's time. `unicorn.dll` is no longer needed: the updater deletes
  it, and the release zip no longer has it.
- Save states made in this version keep loading in later versions, as long as an update doesn't
  change the game's code or the program's core (the release notes will say when one does). States
  from 0.9.6 and earlier don't load in 0.9.7; your in-game saves are unaffected.

**Fixed**
- Copying a file on the file screen with a controller or the keyboard got stuck on its first
  message ("Copying to file 2! ..."): Action didn't turn the page, so only a mouse click could
  go on. Action now turns every page of the copy and erase messages and closes "Copy complete."
  and "A file has been deleted." (and the notices about damaged save data); the Yes / No answers
  work as before, and the Adventure / Battle choice keeps Action for its buttons.
- Two-screen boss fights (Cyclok, the Cubus Sisters, Eox, Gleeok and others) are one picture from one
  camera fitted to the screen, never the two DS pictures stacked: the view is the lower screen's
  camera widened to take in what the upper screen showed (the boss high up included), and it is
  drawn once per game picture instead of twice, so these fights run lighter. Cyclok's fight fell
  back to the stacked pictures for good after a few frames; it no longer does.
- Pausing in such a fight showed the DS's striped, half-drawn pause screen; now the fight stays in
  view, darkened, with complete Continue / Save and Quit buttons.
- The item button with bombs no longer throws the bomb the moment it comes out: a quick press sets
  it down at Link's feet ("Lift" picks it up again), holding the button still aims a throw. While
  Link carries a bomb (or a pot, a rock) the prompt shows both choices: Action throws, roll places.
- Shaking the stick frees Link again when he is caught (swallowed by a sandworm, stuck in a gel,
  frozen): with Direct movement there was no way out of the "RUB!" moments.
- Holding the stick during a scene (a locked door opening) no longer makes Link run on the spot.
- No "Grab" over a block Link is standing on.
- Books lying on desks in houses get a "Read" prompt.
- The small-key icon under the hearts no longer flickers.
- Bombs growing on bomb flowers in the boss arenas (Cyclok's and the other fights shown through one
  camera) were drawn as small flat blue discs off toward the middle of the arena, the flowers bare; they
  sit on their flowers again. (Their pictures face the camera by reading back its matrix, which carried
  the port's wider framing, and the framing was applied a second time.)
- No prompts in those arenas: the Heart Container chest after a boss had no "Open", the bomb flowers
  no "Lift". Fights across both screens draw each screen's picture in turn, and on the top screen's turn
  the field looked like a menu, so prompts stayed off.
- The Heart Container chest a boss leaves gets an "Open" prompt.
- Tetra's call at the start of the game ("Save me... Link..."): in widescreen the swirl's edges showed
  (thin lines down the sides, grey pieces in the top corners). The scene now fills the width, slightly
  enlarged, as it fills the DS screen.
- The circle that closes and opens when Link takes the stairs between dungeon floors (and at house
  doors): as it opened, the sides of the screen went black (4:3) for a moment before the room came back.
  The circle now carries across the whole width until it has opened past the screen's corners.

## 0.9.6

**New**
- Direct movement, now the default: the stick and the keys walk Link straight through the game's
  own walking code instead of holding an invisible stylus where the stick points. Directions are
  exact (diagonals were off by up to 17 degrees), Link turns smoothly when the stick circles
  (before, he held one direction and then snapped round), he stops as soon as you let go, and
  Sword and Roll answer sooner while walking (a slash in about 7 frames instead of 11, a roll in
  7-8 instead of 12). The old way stays available: Settings > Controls > Movement > "Simulated
  touch".

**Fixed**
- At sea, firing the cannon at an enemy that sat behind the Go / Stop panel pressed Stop, and
  the ship stayed braked: neither Stop / Go nor the stick could set it off again. The cannon
  now aims beside the panel, and sailing on after a Stop releases the brake by itself.
- Thrown bombs and pots fly as far as the DS allows (as if the screen were tapped at its edge)
  instead of a short lob: the first puzzle of the Temple of Wind, a bomb over the gap to the
  rows of bomb flowers, now works with Action.
- Bomb flowers (the Isle of Gust and elsewhere) can be picked with Action: "Lift" shows over a
  flower while its bomb is grown, and Action picks it as a tap did on the DS. Before, the port
  didn't know them, and Action next to one just swung the sword (which could set the bomb off).
  (Issue #5)
- Bombs: after a bomb went off in Link's hands while he was walking, the "Throw" prompt stayed
  up for good and Action threw nothing (a sword swing came out instead), so nothing could be
  picked up again. The port now checks that what Link carries still exists, as the game does.
  (Issue #5)
- The settings menu's longer help texts no longer run off the board (they get a smaller size
  and a third line when they need it).
- Link no longer swings his sword or rolls by himself while you walk with a controller stick.
  0.9.5 fixed the swings that came from sharp turns, but a real stick never sits perfectly
  still: its small wobble made the point the game walks Link towards tremble, and the game
  read that as a sword stroke or, at the edge of the screen, as the roll's scribble. Walking
  with the stick or the keys can no longer start a swing or a roll; the Sword, Spin and Roll
  buttons work as before, and so does the mouse. (Issue #6)

## 0.9.5

**New**
- Button prompts for Nintendo Switch controllers. With a Switch Pro Controller or Joy-Cons the
  game's text, the prompts and the menus now show the letters printed on the pad (B, A, Y, X,
  L, R, ZL, ZR, + and -) instead of Xbox names. By default the buttons keep their places, so
  Action is the bottom face button, which is B on a Switch pad (see the layout below). Settings > Controls > Button prompts has a
  "Nintendo" choice to pick them by hand (for other pads in Switch mode, for example).
- A Nintendo layout for Switch pads: Settings > Controls > Switch pad layout > "Nintendo style"
  makes A (the right button) do Action and select in menus, and B (the bottom one) roll and go
  back, as in Switch games; X and Y swap the same way. Off by default ("Xbox style" keeps the
  buttons where an Xbox pad has them). Only Switch pads change; other controllers keep their
  layout.

**Fixed**
- The 3D resolution no longer drops by itself on fast graphics cards. The game lowers it when
  pictures take too long, but on the graphics card it counted time spent waiting for the card
  (reading a picture back for the shop board, getting new textures ready for a texture filter),
  so it could step down again and again on a card that keeps up easily. It now steps down only
  when the game itself is falling behind full speed. (Issue #6)
- The game now starts from a folder whose name has letters outside the PC's language setting
  (for example Chinese or Russian letters on an English Windows). Before, it couldn't find the
  ROM and BIOS next to it there. Needs Windows 10 (May 2019 update) or later.
- Shops: when the shopkeeper turns a purchase down ("you can't hold any more", or not enough
  Rupees), Action now goes back to the wares, as the shop board's "Continue" says. Before, Action
  asked for the same ware again and the same answer came back; only Back moved on. Clicking
  "Continue" on the shop board with the mouse, which did nothing, now turns the page too.
- The map opened during a conversation now also closes when Back or Action is pressed while it
  is still sliding in. Before, a press at that moment was lost and the map then stayed open
  until the map button was pressed again.
- Walking with the stick or keys no longer makes Link swing his sword (or roll) at random. Turning
  sharply while walking (dodging a Phantom, stepping round a bomb) could look to the game like a
  quick sword stroke; the stylus point the port moves for you now never jumps far enough for
  that. The slash, spin attack and roll buttons come out just as quickly as before, and a slash
  or roll pressed while running in circles now comes out at once. (Issues #5 and #6)
- The D-pad prompt on map icons in messages ("I can see it, over there!") now stays on screen.
  Before, it flashed and turned back into the DS picture, because the game blinks part of that
  icon. (Issue #5)
- Signs and stone tablets read every time. Pressing Action soon after letting go of the stick
  failed about half the time: Link took a small step toward the sign and nothing opened. The
  same press could also be lost on people and other things you talk to. Reading a sign from
  behind now walks Link round its side to the front instead of into its back, and a sign below
  a ledge Link is standing on no longer shows the Read prompt (he can't get to it from there).
  (Issue #5)

## 0.9.4

**Fixed**
- Loading a save state no longer shows a moment of the 3D world from before the load: the first
  picture after a load is the loaded spot, not where you were standing.
- The map opened during a conversation (D-pad down, or the DS B key) now closes with Back, as
  its button legend says, or with Action, and the conversation carries on. Before, only the map
  button closed it, and Action drew on the map instead of moving the conversation along.

## 0.9.3

**Fixed** (the frame rate and texture filter settings that came in 0.9.2)
- **Higher frame rates move evenly.** The game draws its 3D world about 30 times a second, but it
  holds every fifth or so of those pictures a frame longer while still moving the world the same
  step. The pictures in between now follow the game's own pictures instead of the clock, so the
  world keeps an even pace. In 0.9.2 the view slowed down for a moment five times a second and
  sometimes jumped back slightly; on detailed ground this looked like a judder or a shimmer while
  the camera moved. The 3D is now shown about 1/30 of a second later than the game would, the
  time needed to have a picture ready on either side of the moment shown.
- **No more flicker in the pictures in between:**
  - people and other moving things keep their shape (two layers of one model, like Linebeck's
    scarf on his coat, no longer swap places);
  - grass, bushes and cuccos no longer flash other pictures from their texture;
  - the sea, the sky and fading spray move smoothly;
  - things that appear or vanish between two of the game's pictures switch over halfway;
  - thin lines of background colour no longer open up between pieces of the ground.
- Texture filter: soft see-through textures (light beams, glows, shadows) and animated ones are
  smoothed instead of redrawn, which drew streaks across them. HQ filters round see-through
  outlines (leaves, fences) more cleanly, and xBR prepares textures about 3 times faster.

**Fixed** (at sea and in conversation)
- The ship can be turned around with the stick from a standstill: pulled back or to the side,
  it turns on the spot and sets off. Stopped against a reef or the sea's edge, it could only be
  moved again by drawing a route.
- The selection ring no longer stays on the sailing screen after the pause menu closes.
- Remarks from the top screen are shown on the main screen everywhere, not only Linebeck's
  usual lines at sea: his longer lines (shown whole, with your name), and calls on islands
  such as Romanos's on Molida.

## 0.9.2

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
