# What fixing the game's scripts has taught us

A review of every script fix made while playing (December 19 to 25, 2026), sorted by cause, and how
each cause is now looked for in scripts nobody has played yet. It carries on from
[the animation review](animation-after-action-review.md), which has the details for animations.

The game's scripts are run as they are. In nearly every fix the script was right, and genie gave it
something wrong or left something out.

## The causes

| # | Cause | What it looked like | The rule |
|---|---|---|---|
| 1 | **An instruction, or one of its modes, wasn't done**, and "yes" was answered for it. | Every chess piece on one square, a cup put down for ever, effects that never stopped. | Read the operand's flags, not just the common case. What isn't done yet is reported (`SimAntics::on_gap`), never passed over in silence. |
| 2 | **An object wasn't set up the way the game sets it up.** | Meals spoiled as they were made, a bought alarm that did nothing, a double bed nobody could use. | Whatever makes an object (a script, Buy mode, a lot's file) gives it the same start: its data, its Init, its Main, its parts. |
| 3 | **Something was left over when a Sim or an object went away or was used again.** | Flies over food long gone, a taxi without a driver, food in the washing-up water, a Sim sent back to its chair. | When a thing goes, all it had goes: effects, sounds, what it held, its seat, its scripts. When it comes back, it starts as if new. |
| 4 | **Contents didn't follow what held them.** | Ingredients on the hand and not in the tray, a pastry in mid-air, flies left behind by the plate. | One rule places what is in a slot: the slot's joint, as its holder is posed now, turned as it was put there. |
| 5 | **The animation was right and the place it played from wasn't.** | Jumps, sideways Sims, a passenger facing the pavement. | Start where the last animation ended. Look at which way the animation's own root faces before choosing the Sim's heading. |
| 6 | **Mirroring was half done.** | Things in the wrong hand, a car that jumped aside, a pinball outside its machine. | Mirror the pose, the hands, what they hold and the object's half together, about the object's own middle. |
| 7 | **Two things played at once and the wrong one won.** | An arm that froze between bites, a spoon that stayed in the bowl, a carrying pose that hid the food. | An overlay gives way where the main animation moves a bone, and ends with what it was for. |
| 8 | **An interaction handed over to another at the wrong time.** | Pinball that stopped at once, a trip that never went on, a clerk who left the till. | One a script pushes runs ahead of its own only when the script says so, and then the first goes on. |
| 9 | **A sound or an effect was started and never followed up.** | A taxi stuck on one engine note, a phone call in silence, huge flies. | Loops belong to the object that plays them: they move with it, and end with it. |
| 10 | **A developers' leftover was taken at its word.** | "Townies Found!" | A script's test object or message isn't the game's. Look at what the original does with the flag. |

## Looking for them everywhere

`genie --lot N --sweep-catalog out.jsonl` buys everything Buy mode sells, one thing at a time,
stands each where it can go, does all its pie menu offers, and sells it again. `--sweep` does the
same for what is on the lot already. `--sweep-part 1/3` splits the work over several runs, `--sweep-from 290` goes on from an object, and
`--sweep-only toilet` keeps to models with that in their name. Both end with `out.jsonl.summary.md`:
what the scripts asked for that genie can't do yet, and what looked wrong, each ranked by how many
interactions it touches.

| Check | Finds |
|---|---|
| Instructions and modes not done, and data that couldn't be read | 1, 2 |
| An interaction that never starts, never ends, or ends early | 1, 8 |
| An interaction that ends without one animation having been played | 1, 2, 3 |
| Something still in the Sim's hands, or a carrying pose with nothing carried | 3, 7 |
| Something its scripts made that is left in the air | 3, 4 |
| An effect still playing on what is gone | 3, 9 |
| A Sim that jumps or turns as an animation starts, or jumps into a slot | 5, 6 |
| A Sim that ends inside something, or out of the world | 3, 5 |
| A Sim left in a seat with no way to get up | 5 |
| A second animation that turns or moves the hips well away from the pose under it | 5, 7 |
| An animation, model, effect, sound, material or text that wasn't found | 1, 9, 10 |

What no check sees yet, and still takes someone looking: a hand that misses what it reaches for, an
object the right way up but facing wrong, the wrong look of an object, and anything that is only
wrong in how it sounds.

## What the first sweep of the catalog found

Everything Buy mode sells was tried on December 25, 2026. These causes were behind most of what went
wrong, and none of them could be seen from one object alone:

| Cause | What it did | The rule |
|---|---|---|
| **Names in animation lists carry notes**: `a-react-laughStrong-start-standing(reaction)`, or two names with a comma. | Sims stood still through reactions, carrying poses never came on or off. | Names go through `animation_entry()` before they are looked up. |
| **The menu was picked by the object's looks**, not by the table its definition names (field 7). | Interactions meant for another kind of the same object, whose scripts gave up at once. | `menu_of()` asks the definition; a tile asks its whole. |
| **Something of several tiles was bought as "the whole"**, which isn't one of its tiles. | Beds and swings looked round their tiles for ever; Buy mode sold the 13 tiles of a swing set. | It is there as its tiles. Its own id is the lead tile's (definition field 0x3F), the one with the model, and the others are measured from that one. |
| **A tile was set up before the others were there.** | A hot tub never found its four ways in, so no Sim could get in. | `start_made()` makes all the tiles, then sets each up. |
| **Attributes were filled in, or left out, for new objects.** | A hot tub read its tile number as "broken"; a swing couldn't read an attribute nothing had set. | As many as the definition asks for, all 0. Only its own scripts fill them in. |
| **A reaction's helper object was cleared up while it was in use.** | Sims laughed at a painting and never stopped. | What a Sim's script works on counts as in use. |
| **A check was answered by what genie keeps, not by the definition.** | The remote control car's driver "wasn't a person", so the toy was taken for wrecked and vanished. | Ask the definition (its type) where the game does. |
| **A Sim's career, as an object, wasn't there.** | "Set For Work" did nothing. | Made when it's first asked for. |
| **A seat stayed in use, and the Sim stayed "sitting", after getting up.** | A sofa, chair or computer worked once, then never again. | `got_up()` does what the seat's own Standard Exit does. |
| **The routing slots every object shares were left out** (57 of them, in the globals' SLOT 0x64). | Over 400 "Go To Routing Slot" steps took any spot nearby, or none; one by a Sim did nothing. | They are read like an object's own. Theirs is a range: the nearest distance with a way to it. |
| **A Sim on the lot had no scripts of its own.** | One in front of a dresser couldn't be asked to walk away, so nobody could use it. | Every person object has the PersonGlobals scripts, as its character file says. |
| **One of the family couldn't be taken off the lot**, not even dead. | The Grim Reaper found the same Sim dead again and again, and made a gravestone each time. | The Sim leaves when the Reaper's scripts take it away. |
| **Food on a tray in the Sim's hands was looked for like something on the lot.** | Near an upper floor it seemed to be upstairs, and dinner stopped with the tray in hand. | What is in the hand, however deep, needs no walking to. |
| **An effect was kept by its name alone.** | A stereo's notes came from one speaker only, and its waves from the other's place. | One at each bone a script starts it at, and at that bone. |
| **Some effects are laid out as the camera sees them** (flags 3): x is towards the camera. | Sound waves hung beside the speakers. Sirens, glows, fires and thought bubbles are made the same way. | Turned to the camera when drawn. |
| **A Sim's bones had no names for scripts.** | Thought bubbles were at the feet. | Sims without a list of their own have the game's (`hat_grip` is over the head). |
| **A bubble's picture and time were left out** (Effect Stop/Start, flags 0x20 and 0x80). | It showed the strip's bed for whatever was thought of, and never went. | The picture is in operands 12 to 14, the time in temp 3. |
| **Stations and channels aren't sounds and materials.** | A stereo was silent and a TV showed a sheet of its adverts. | `SoundSystem` plays a station's songs, `Broadcasts` a channel's movies. |
| **A computer was turned round and its desk wasn't.** | The chair in front of it wasn't "at a desk", so no one could use it. | The desk faces the way its computer does. |
| **A Sim saved in a seat was still "sitting" once the lot opened.** | She used a remote standing with the seated animation. | Out of the seat as the lot opens, if that's where she stands. |
| **An overlay that gave way only said "ended" (9999).** | A dance stopped after its first move; idles and mimes too. | It says 9997 first, which is where scripts start the next. |
| **What a script gives the object it makes was lost** (Create Object, flag 0x10). | A dance didn't know whose it was and took itself away. | Temp 0 is its main script's first parameter. |
| **Dialogs were answered for the player.** | Find A Job gave no sign of anything. | OK, Yes/No and three-button dialogs are asked on screen, and the script waits. |
| **Outfits weren't counted, and uniforms weren't worn.** | Change Into only turned the Sim round. | Generic Sims Call 32 counts them; Change Outfit takes an outfit object's clothes. |
| **An effect whose animation was cut short never stopped.** | A smashed dollhouse's debris flew for good. | It ends when the animation would have stopped it. |
| **An animation's turn wasn't taken when nothing followed it.** | Two Sims that had tickled each other stood a quarter turn apart, and the next talk began that way. | The last animation's turn is taken as an activity ends, and a social starts from facing each other. |
| **A menu text can say whose list it is in** (Add/Change the Action String, flags 0x04 and 0x08 of operand 2). | A sofa offered "Snuggle" to a Sim on its own: its own list's fifth text, not the global "Sit". | The list the script asks for comes first. |
| **Children were given the adults' overlays.** | A child danced with its arms hanging still. | The list for the Sim's age has the word, where it has the entry. |
| **The game checks a want before it shows it** (its `checkTree`). | Sims feared being turned down for a first kiss by people of no known age, or longed for ones they hardly knew. | The check scripts run, and Sims who mean more to the Sim are picked more often. |
| **Scripts say what to hide of a Sim** (person data 30). | Nobody hid anything in the shower or on the toilet. | A mosaic over those parts, for as long as the flags are set. |
| **Menus say who an interaction is for** (flags 0x10 and 0x40 of a TTAB entry; 0x200, 0x400 and 0x800 for toddlers, elders and teens). | A child was offered dinner to cook, which no animation of a child's shows. | Each Sim sees what is for its age. |
| **A shared script's menu text is each object's own** (Add/Change the Action String with none of 0x01, 0x04 and 0x08). | The fridge offered "Clean Up", once, for juice, cookies and chips. | The list of the thing it runs for comes first. |
| **Children have their own entries where a script names an adult's.** | A child put the phone back with an adult's reach, off the floor. | The list for the Sim's age has the word for a Sim's own animations too, and for an object's half. |
| **Some animations exist for one side only.** | A child got into an armchair from the east with the adult's, and sat with its legs in it. | The other side's, mirrored; the adult's only if there is neither. |
| **Reach At has entries past its sixteen, and events of its own** ("CT - Reach - Events"). | No stool appeared under a child at a counter. | From 16 on, operand 15 is the entry; the script of that name hears the events. |
| **A Sim's slot 17 is at its feet.** | The stool hung from the child's hand. | What is in it stands where the Sim's animation starts. |
| **Animate Object can play backwards (0x80 in operand 3) and on its own (0x40).** | A watered flower wilted instead of standing up. | Both are done, and nobody waits for a flower. |
| **An animation that runs on from the last one drifted.** | Each jump on a sofa started where the last had ended, until the Sim jumped in mid-air. | It starts from the game's place for it when the two are close. |
| **Every age has its own lists** (0x82 child, 0x89 toddler, 0x8A teen, 0x8B elder; an object's half 0x190 to 0x193). | Teens, elders and toddlers moved as adults. | The Sim's age's entry where it has one, the adults' otherwise. |
| **0x80 is the global list, whatever the script.** | Turned back from a bath, a Sim played one of the bath's own animations. | It's read from the globals alone. |
| **An animation says whose list it is in** (operand 7 of Animate Sim, 9 of Animate Object). | The raised hot tub and the phone booth were used as the sunken tub and the table phone are. | The object's own list or the shared one comes first, as asked. |
| **Social lists leave out the ages** (0x83: "soc-hug-hugger"). | They were ignored, and an adult hugged a child at an adult's height. | The pair's ages make the name, "a2c-", and the nearest pair there is stands in. |
| **Some interactions run at once** (flag 0x0004 of a TTAB entry). | Lights, Grab a Slice, Clean Up, Harvest and the grill's food weren't offered. | They're offered, and their script runs as they're picked. |
| **Notices and menu names carry tokens** (`$PrivateString:4:5`, `$Money:11:12`). | A party's score, an aspiration level or "Greet ..." showed the code. | They're filled in from the script's locals: a text list and its entry (from 1), or an amount's two halves. |
| **A lot keeps the records of removed objects**, under numbers since given to others. | A stair step had a fridge's data (cooking from the stove went to the stairs); beds, stereos and dressers had others'. | A record that isn't where its object stands is dropped, and the object starts from its Init. |
| **A script may walk the Sim before it shows anything.** | After three seconds, walk included, it was swapped for a plan worked out ahead (telescope, mirror, bookcase). | The wait counts from when the Sim arrives. |
| **Scripts ask what two Sims are to each other** (Relationship between Sims). | All were strangers to them. | They read, and change, the neighborhood's own. |
| **Change Light sets a lamp's level.** | "Turn Off" did nothing. | The lamp dims or brightens over the time it's given. |
| **Not every lamp draws a glow.** | 21 kinds (the loft floor lamp, garden lights, paper shades) gave no light at night. | They're lit from where the model says the bulb is. |
| **A script passes on what it was given** when it starts another interaction (Push Interaction, operand 14: 0x01 its own parameters, 0x04 temps 4 to 7). | Breakfast picked at the toaster oven, or hot dogs at the grill, came to nothing at the fridge. | The interaction it starts gets them. |
| **A way that stops short isn't a way.** | A Sim that couldn't get round to a loveseat's side got into it from there all the same, a tile off. | The spot is passed over; with none left the script hears there's no way. |
| **Doors in diagonal walls** are turned squarely, their model standing from corner to corner of their own tile (a two-tile one's second tile is along +x and +y). | Nobody got into the Pleasants' upstairs bedrooms: wardrobes, beds and desks there did nothing. | `LotWalkMap::add_passages` tells them by "Diagonal" in the model's name; their tile is walked through. |
| **People may cross flowers** (object flag 0x10). | A flower in the middle of a bed couldn't be watered. | `LotWalkMap::walked_over`: gone through when there's no other way, round otherwise. |
| **A name that starts with `*` is only a placeholder when its check gives the names** ("*Dynamic Menu"). | The pool ladder had no menu at all. | The entry is offered under the names its check adds, and left out when it adds none. |
| **A pool is water, not a hole nobody crosses.** | Sims who dived in trod water in one spot. | `LotWalkMap` has water tiles: Sims swim in them with their own strokes, and go between water and land by the ladder. A pool is a room to scripts (room data 4). |
| **Parts of one object can have numbers far apart** (a ladder's 256, 262, 277 and 282). | Its scripts found one part of four. | Where the lot has only one of a kind, its parts belong together (`part_span`). For scripts going round them (Set to Next), `whole_objects` puts each lot's parts together by where they stand, then by their ids: the Goths' piano, four parts from 184 to 206, couldn't be played. |
| **An animation can leave an effect going for another to stop.** | A swimmer's ripples stayed by the ladder. | It goes along with the Sim's bone. |
| **A script can sit a Sim down without a get-in** (the last bounce of playing on a sofa). | The Sim stood up inside the sofa. | One snapped into a seat when its script ends is sat there, and gets up from it when next asked to do something (`sat_down`). |
| **What an animation is made for shows in its keys, not only in its name.** | Children and adults talking at the table tipped forward. | An upper-body animation that bends the spine forward by itself is made for a seat, and is laid over the seated pose as it is (`keyed_for_a_seat`). |
| **Every Sim's object has five slots, whether or not the lot saved it with any** (object data 67). | Mortimer Goth picked up a dirty plate, found nothing in his hands, and put it down again. | Set for every Sim, saved, moved in or visiting (`number_person`). |
| **An older save has fewer attributes and slots than the object's scripts use**, and a new object starts with numbers of its own (object data 3, 4, 43, 49, 72 to 75 and 78). | 337 saved objects couldn't keep what their scripts gave them. | `room_for_scripts` makes up what is missing from the definition; `start_object_data` is the one place for what everything starts with. |
| **A whole-body idle in a seat turns by its own heading offset, not the get-in's.** | A child swinging its legs at the table faced out through the chair's back; a Sim who sat down with a plate idled half a metre off. | It's placed and turned by the seat (`in_seat`). |
| **A slot's bone right on the object, with a distance to keep,** is the middle of a ring, not the spot to stand. | Bills on a table couldn't be paid. | `slot_spots` then goes round the object at the slot's distance. |
| **Visitors saved on a family's lot go home as it opens.** | Their person objects stayed: Don Lothario was offered for a toast at the Goths', and couldn't come when called, being "already here". | `load_vm_objects` leaves them out. |
| **A spot the model marks is stood on**, even near the middle of the tile its own object takes. | Sims couldn't step up to a urinal. | `route_to_slot` steps in from the free tile beside it. |

| | First run | Last run |
|---|---|---|
| Interactions tried in the catalog | 474 | 464 (wrong menus are gone) |
| Never started, stuck, or stopped early | 27 | 0 |
| Scripts that couldn't run live | 34 | 0 |
| With something that looked wrong | 403 | 35 |

The last run also found 12 that end with nothing played, a check the first one didn't have. On the
Goth family's own lot 109 were tried: 101 played, 6 had nothing to play, and 2 lost their newspaper
to an earlier interaction. Each run also leaves food on the stove, and so tries out fires.

Of the 35, nearly all are files the game's own scripts name and the game doesn't have
(`o-sink-glasspose-getdrink`, `a2o-bed-relax-getout-stop`, `bathtub_steam2tile`).

Still to do, from the same runs: the instructions Find Best Interaction and RayTrace,
some Generic Sims Calls and dialogs, the remote control car's driving, and a death that is kept once
the family's lot is closed for good.

## Working through what it finds

1. Take the cause with the most interactions, not the first object on the list.
2. Read the script (and the original's data) before changing anything.
3. Fix it where every script goes through, not for the one object.
4. Sweep again: the count goes down, and nothing else goes up.
