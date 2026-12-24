# Genie

Genie is a personal, 64-bit C++20 engine that runs The Sims 2 from a copy of the game you own.
It reads game data from your own install at runtime. No game data is stored in this repository.

## Status

* Step 1 (done): CMake project, SDL3 window and event loop, logging, JSON config.
* Step 2 (done): DBPF package reader, RefPack decompression, resource index, STR# strings, JPG/PNG/TGA/BMP images, `genie-pkg` tool.
* Step 3 (done): Main menu and neighborhood chooser. The menu sits on the game's blurred neighborhood backdrop; each
  neighborhood's tile plays its animated preview (the `<prefix>_Neighborhood.reia` video); clicking a tile opens the
  game's neighborhood popup (preview, description, Play and Close); Play shows a loading screen while the neighborhood
  and every lot in it are built, so nothing is left to build once the neighborhood appears.
* Step 4 (done): Neighborhood viewer. Terrain, water, the game's terrain textures, roads, trees, props, bridges and
  lot buildings are drawn. Lots near the camera are drawn in full, from the same floors, walls, roofs, objects and painted
  ground as the lot view (built in the background, nearest first); far lots use the game's low-resolution "imposter" models.
* Neighborhood screen (in progress): the game's own neighborhood interface, drawn from its UI files. The puck (Families,
  Lots & Houses, Decorations, the neighborhood story and Options, zoom and turn), the Families bin with the households that
  have no home (their member portraits, a card with funds, size and bio on hover, Create New Family), the lot card that
  follows the mouse (family, address, funds, lot size and bio; For Sale; community lots), the lot dialog a click opens
  (with its Info page of members, and Enter Lot), and the neighborhood's story album, which opens on the first visit.
  F1 to F5 open the puck's panels and Esc closes them. Moving and deleting families, moving, bulldozing and binning
  lots, the Lots & Houses and Decorations catalogs, story editing and lot pictures aren't done yet.
* Live mode (in progress): lots open with their objects and Sims; the game's own control panel (the puck, the Sim panel with
  the portrait, mood, needs, wants and fears and family portraits, the clock and speed buttons) is drawn from its UI files.
  The Sim panel's tabs open the game's panels with the picked Sim's own data: Needs; Relationships (everyone they know,
  daily and lifetime bars, with the Family/Friends/Household/All filters and paging); Skills & Career (skill bars, job
  title, pay, hours and work days from the career's tables, school grade for the young); Simology (personality, zodiac,
  fitness); Rewards (aspiration points and level). The puck's Options (F5) opens the options panel and its pages
  (see Options below; Neighborhood leaves the lot, Quit goes to the main menu), the camera (C) saves a
  snapshot to `Snapshots/`, and Buy (F2) and Build (F3) show their panels with their catalogs. Buy mode lists every
  object the game sells by function (and sub-category) or by room, cheapest first, with pictures drawn from each object's
  own model; the mouse over one pops up its description (name, price, description, need ratings and skills). Build mode
  lists doors, windows and arches, floor and wall coverings (pictured by their textures), staircases, the garden centre,
  columns, fireplaces, pool parts and gates the same way. In Buy mode time stops, and a catalog object clicked follows the
  mouse over the floor looked at, snapped to the tiles and turned to face the camera; `,` and `.` turn it, or hold the
  button and drag to turn it toward the mouse. It shows red where it can't go (off the lot, no floor upstairs, a wall
  through it, on another object, a Sim, a doorway or stairs, or, for what hangs on walls, no wall behind it), and a click
  buys it from the family's funds (Shift keeps buying). Without one held, the mouse lights up objects on the lot: a click
  picks one up to move it, and Delete sells it (in full if bought since Buy mode opened, otherwise less its depreciation).
  Esc or a right click puts back what's held. Purchases last until genie closes: the lot file isn't saved yet. Objects that
  sit on counters and tables, and Story Mode are still to come.
* Build mode (in progress): time stops, as in Buy mode. The Wall Tool category lists the game's Wall Tool and Room Tool
  (§70 a wall): drag to build walls (snapped to the eight directions) or a room's four, Ctrl-drag to take them down for a
  refund (walls holding a door or window stay). Floor coverings are dragged over tiles, or Shift-click fills a room; wall
  coverings paint the side clicked, Shift paints the room's sides, and Ctrl puts the plain wall back. While dragging,
  a ghost shows what will change (red when the family can't afford it), and the panel's Undo and Redo (Ctrl-Z, Ctrl-Y)
  step back and forth with the funds. Rooms are worked out from the walls (diagonals too), the ground is levelled under
  new walls and floors, and the lot's walls, cutaway, floors, ground and the Sims' walking map are rebuilt at once.
  Nothing is built on the street, the sidewalk or the verge beyond it. Build mode shows the tile grid on the floor looked
  at, and with a tool held the mouse previews what a click would do: a post at the corner for the Wall and Room tools
  (green where a wall can start, red where none can), the floor tile, or the wall side painted. While dragging, parts that
  can't be built show red and the status line says why. Doors, windows and arches from the catalog are held like Buy
  mode's objects and snap into the wall under the mouse (red where there's no plain wall, or a door or window is already
  there); putting one down cuts its hole and makes the doorway Sims walk through, and moving or selling it (the hand, or
  Delete) closes the wall again. The catalog's other objects are placed the same way. Page Up past the top floor adds a
  new floor level; walls and floors go upstairs only where walls on the floor below hold them up (red elsewhere, and the
  status line says why), and a room built there is a room like one downstairs; one closed in upstairs gets a plain floor
  by itself. The catalog's staircases climb to the floor above: the top step needs a floor to land on (red otherwise),
  the floor over the steps is cut away, and Sims climb them. Miscellaneous has the Fence Tool's fences (dragged like
  walls, Ctrl-drag takes them down), Terrain has the Raise, Lower, Level and Smooth tools (the ground under walls, fences and
  floors, by the street and at the lot's edge stays put), and Roofing has the six roof types, dragged out over the
  walls with gables under them (Ctrl-drag takes a roof away), and the roof patterns, which cover every roof on the lot.
  Foundations & Decks has the Foundation and the Latticed Deck, dragged out over open ground: the floor goes up three
  quarters of a level with a brick or lattice skirt round it (none where two meet), and walls and rooms go on top of it
  from the floor above (Ctrl-drag takes it off where nothing stands on it). A staircase put down facing a foundation or
  deck's edge becomes a short flight of four steps on one tile, in the matching modular style, and Sims climb it. Undo
  and Redo also take back doors, windows, stairs and the other objects placed, moved or sold in Build mode. Edits last
  until genie closes. The Swimming Pool Tool (also in Foundations & Decks) digs a pool a level down into the ground,
  levelling the ground for it, with the pool's blue lip round it and water in it; pools dug side by side join, and
  Ctrl-drag fills one in. Miscellaneous's pool ladder and diving board go only on the ground at a pool's edge, facing
  the water (the diving board over two tiles of it). Terrain's Ground Cover has the game's eight terrain paints (grasses, soil, sand, rocks and bark), brushed onto the
  ground where you drag over whatever paint was there; Ctrl-drag rubs paint off down to the lot's own ground. The
  small, medium and large brush buttons set how wide the paint goes on. Terrain's Water Tool fills a dip in the ground
  with a pond, up to where the water would spill over, with posts showing where it will reach; Ctrl-click drains one.
  Column decks, dormers, auto roofs, connecting stairs and railings are still to come.
* Create a Sim (in progress): opened from the Families bin's Create New Family, or with `--cas`. It is the game's own CAS
  screen from its UI files, in the game's CAS studio: the CAS lot's room, walls, window and objects, the podium room's own
  dressing (picture frames, standing mirror, chair, wall lights and the floor medallion) and the game's own camera marks.
  It opens, as the game does, on the family view of an empty household, waiting for the family name; the add button over the
  puck creates a Sim. The step buttons switch between the game's panels: step 1 (first name, gender, the five ages, skin
  tones, fitness, randomize), step 2 (the head bin: the game's premade faces for the Sim's age and gender, pictured on the
  Sim's own head), step 3 (hair color and style, with thumbnails rendered from the game's parts), step 4 (glasses and, in the hair's
  color, beards and mustaches, from the game's mesh overlays), step 5 (everyday, formal,
  underwear, pajamas, swimwear and athletic outfits; tops, bottoms and full outfits) and step 6 (aspiration, zodiac sign
  and the five personality bars with points to spend; a sign sets the game's preset and the bars pick the nearest sign;
  the mouse over an aspiration or a trait shows the game's card for it). Steps 2 to 4 are shot on the face camera. Drag
  or use the puck to turn the Sim, and the wheel or the puck to zoom from the body to the face camera. The Sim plays the
  game's Create a Sim idles, picked by its personality, looks over new clothes and acts out a trait as it's set; the
  standing mirror reflects the room and the Sim. DONE! keeps the Sim: the household then stands together at the family
  area's photo backdrop, each member has a button with their picture (Edit or Delete), and up to eight Sims can be added.
  The family tree sets who is whose spouse, sibling, parent or child. Accept Family needs a family name, and puts the
  family in the neighborhood's Families bin (until genie closes). Face sliders, step 4's makeup, eyebrows, stubble and costume makeup (painted onto the face's texture),
  the aspiration card's wants, the premade faces the game stores in another vertex order, Make A Child, the Sim bin,
  saving the family into the neighborhood file and CAS music aren't done yet.
* Lighting: the game's own, read from its lighting file (`TSData/Res/Lights/Lighting.txt`). A lot has the game's day and
  night lighting states (its sun, sky and fill lights and sky light, and the extra fill lights it shines on Sims), eased
  into each other around sunset and sunrise; the neighbourhood has its own state, and its terrain is lit from the game's
  neighbourhood light map. As in the game, light reaches only the side of a surface facing it, and a surface's light
  times its material colour stops at full brightness. Without the lighting file genie falls back to its own light.
  Lighting inside rooms (the game's light from windows and lamps spreading through each room) is still to come.
* Options: the Graphics, Audio, Game and Camera pages of both control panels (the neighbourhood's and the lot's) work,
  and each change is saved to `config.json` (under `volume` and `options`). In effect now: the four volume sliders and
  their mute boxes, Lighting (Low is the game's flat lighting), Shadows (Off hides the shadows under objects and Sims)
  and Edge Scrolling. The other settings are kept but not used yet; the screen size and refresh rate lists, the music
  list and Credits aren't there yet.
* Sound: the game's own sounds, decoded from its packages (Maxis XA, MP3 and WAV) and mixed through SDL. The main menu
  plays the game's splash music and the neighborhood view its neighborhood music; buttons click as in the game; doors,
  taps, footsteps and other sounds play when an animation names them. The game's ambience plays from its own sound
  settings: in the neighborhood, wind and birds over the trees, the sea near water and a bed that changes as the camera
  zooms; on a lot, birds and dogs by day, dusk and night sounds, crickets, frogs and water by ponds and pools, each by the
  time of day and quieter indoors. Ghost sounds by tombstones aren't done yet. Levels are set under `volume` in `config.json`
  (`master`, `music`, `effects`, `ambience`, each 0 to 1).

## Building on Windows

Requirements: Visual Studio 2022 or 2026 with the "Desktop development with C++" workload (includes CMake and Ninja). Git is not required to build.
SDL3 and nlohmann/json are downloaded automatically on the first configure.

From a 64-bit Visual Studio developer shell (PowerShell example for VS 2026):

```
Set-ExecutionPolicy -Scope Process -ExecutionPolicy Bypass -Force
& "C:\Program Files\Microsoft Visual Studio\18\Community\Common7\Tools\Launch-VsDevShell.ps1" -Arch amd64 -HostArch amd64
```

Then:

```
cmake --preset windows-x64-debug
cmake --build --preset windows-x64-debug
ctest --preset windows-x64-debug
```

Or open the folder in Visual Studio and pick the `windows-x64-debug` preset.

To play, build `windows-x64-release` instead (the same three commands with `windows-x64-release`, and run
`build\windows-x64-release\src\genie.exe`). The debug build checks every container access and doesn't optimize, so it
uses several times as much CPU for the same scene.
`cmake --preset vs-x64` generates a Visual Studio 2026 solution instead (needs CMake 4.2+, which VS 2026 ships).

## Running

1. Copy `config.example.json` to `config.json` in the repo root and set `gameDataPath` to your Sims 2 folder.
2. Run `build\windows-x64-debug\src\genie.exe` from the repo root, or pass `--config path\to\config.json`.
3. Press Esc or close the window to quit. A log is written to `genie.log` in the working folder.

Every ten seconds the log notes the frame rate and where each frame's time went (update, drawing and the 3D scene's draw
calls, swap, idle), with how many models were skipped as off screen. Frames are held to `maxFps` under `window` in
`config.json` (60 by default, 0 for no limit), and `vsync` (on by default) waits for the display's refresh. A minimized
window isn't drawn.

`--frames N` exits after N frames, which is useful for smoke tests. `--hood N001` opens a neighborhood directly, and `--lot 80`
with it opens that lot once it has loaded. `--cas` opens
Create a Sim.

Camera, as in the game: right-drag grabs and pans the ground (a quick flick keeps gliding), WASD, the arrow keys or the
mouse at the window's edge scroll (hold Shift for faster), middle-drag or Ctrl + right-drag turns and tilts, `<` and `>` make
quarter turns onto the four diagonal views, the mouse wheel, Z/X or +/- zoom, T looks straight down and G at 45 degrees. Every
move eases in and out, and the camera tilts down toward the ground as it zooms in. In a neighborhood, left-drag or Q/E also
turns. Pointing at a lot
highlights it and shows its card; clicking it opens its dialog, and Enter Lot opens the lot view (the camera moves to that lot, and the lot's own objects,
floors, walls, roofs, fences and painted ground replace its neighborhood model, with water in its pools and ponds; doors and windows cut through walls, leftover object records that the lot's
object manager no longer lists are dropped, and light glows are hidden because the view is daylight; round roofs are not drawn yet). The household and any visiting
Sims stand where the save left them, in their everyday outfits, found through the neighborhood's Characters folder, and
play the game's breathing idle for their age (toddlers sit). Click a Sim to pick it, then click a spot on the lot to send it there: it finds a way around walls, fences and furniture, through doors and up or down stairs, using the game's walk for its age and gender (toddlers and babies stay put). The picked Sim wears the game's plumbob, which glows day and night. With a Sim picked, clicking an object opens its pie menu: the interactions the game's own tables give it, drawn as the game draws them. The buttons are the game's own pieces from ui.package (each with its ring pointing at the head, lit with a green light under the mouse) and go round the picked Sim's head from the top, clockwise, using the game's pie menu settings (item radius, text colors, button sounds). "Group.../Name" interactions (Flirt.../Caress) open a submenu, more than twelve go under More..., and clicking the head or right-clicking goes back. In the middle is the Sim's head and shoulders in 3D, playing one of the game's pie menu expressions and turning to look at the mouse. Each entry's check script from the game is run against the object and the Sim as the game saved them, and entries the game would turn down (repairing something that isn't broken, turning off a stereo that's off, selling an empty easel) are dimmed. The script interpreter is partial: checks that use something it can't do yet leave the entry shown, and the log says what stopped them. Choosing one walks the Sim over to the object and does it: the interaction's own action script is worked out ahead of time with the interpreter (what it can't run yet is taken to succeed), and the animations it calls for are played on the Sim and on the object, such as sitting down, washing hands, taking a shower, using the toilet or eating from the fridge. Interactions that keep going (sitting, sleeping) hold their last pose or repeat their loop until the Sim is sent somewhere else. When the script can't be worked out (beds, for now), the object's own animation list gives the get-in and loop for the interaction. Doors swing open as Sims come through and shut behind them, and animations play the sounds they name (doors, taps, footsteps). Walls and floors in front of an object keep it from being clicked. A clock runs while a lot is open, starting at 9 AM: P pauses, 1, 2 and 3 set the speed (Sims move faster too), and H skips ahead an hour. The light follows the time of day, from warm mornings and sunsets to moonlit nights, and at night lamps glow and light the rooms and ground around them. In the lot view the mouse wheel zooms in close and the camera stays over the lot. Page Up and Page Down move between
floors (floors above are hidden, and the camera rises with the floor), Home and End step through the puck's wall modes (walls
down, walls cutaway, walls up, and walls up with the roof), and R shows or hides the roof. Cutaway lowers the walls in front of
each room as the camera turns, and doors and windows in lowered walls are hidden with them. Enter (or clicking the picked Sim's
portrait again) brings the camera to the picked Sim. Esc leaves the lot view, and
Esc again returns to the menu.

Text uses the game's font styles from `UI/Fonts/FontStyle.ini`: each style's face, size and weight (most are ITC Benguiat
Gothic Bold; tooltips and catalog descriptions use Helvetica Neue). Fonts are looked for in the game's `UI/Fonts` folder and
the system's font folders. Benguiat Gothic and Helvetica Neue are commercial fonts the game doesn't ship; when they aren't
installed, the nearest common fonts stand in at the game's sizes (Tahoma, Verdana or DejaVu Sans Bold for Benguiat Gothic,
Arial or Liberation Sans for Helvetica Neue). Installing either font makes genie use it. `uiFont` in `config.json` is
only used when no style can be matched.

On startup genie finds the base game and any expansion and stuff packs installed with it, and indexes every `.package`
under each one's `TSData/Res`, base game first and then each pack in release order, so a later pack's copy of a resource
replaces an earlier one (as the game does). It looks beside `gameDataPath` for retail installs (`EA GAMES\The Sims 2 Pets`)
and the collections' layout (`<Collection>\EP4`, `<Collection>\SP9`); `gameDataPath` may also point at a collection
folder. Packs installed elsewhere can be listed in `config.json` as `"expansionPaths": ["D:/Games/The Sims 2 Seasons"]`,
and `"scanForExpansions": false` turns the search off. The packs found and the counts are logged to `genie.log`. Only
the content index is layered so far; see the expansion plan for what each pack still needs.

## genie-pkg

`build\windows-x64-debug\src\genie-pkg.exe <command> <file-or-folder>` inspects packages:

* `list`: every resource key and size
* `verify`: parse and decompress everything, reporting failures
* `types`: resource counts per type id
* `strings`: parse STR# text tables (prints counts only)
* `images`: decode raw image resources and report formats
* `scenegraph`: parse 3D model resources (CRES, SHPE, GMND, GMDC, TXMT) and report counts
* `install <game-folder> [pack-folder...]`: list the base game and packs found, index them in load order and report,
  per pack, how many resources it adds and how many earlier ones it replaces, by type
* `hood <game-folder> <N001>`: load a neighborhood's decorations, lot buildings, lot floors, walls and roofs, and every model and texture they use

## Integration tests

Set `GENIE_GAME_DATA` to your install folder before configuring, and `ctest` will also verify your real packages:

```
$env:GENIE_GAME_DATA = "C:/private-servers/wowsims/content/sims2"
cmake --preset windows-x64-debug --fresh
```

## Layout

* `src/core`: logging and config.
* `src/platform`: window, OS layer and the audio mixer (SDL3).
* `src/app`: application lifecycle and main loop.
* `src/content`: DBPF packages, RefPack, resource index, strings, images.
* `src/tools`: `genie-pkg` command-line inspector.
* `thirdparty/stb`: stb_image (public domain).
* `thirdparty/minimp3`: minimp3 MP3 decoder (CC0).
* `thirdparty/speex`: the decoder of Speex 1.2.1, for the Sims' voices (BSD 3-clause).
* `tests`: unit tests (`genie_tests`).
