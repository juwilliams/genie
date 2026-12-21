# Sim animation integration: after-action review

Covers the investigation of December 19–20, 2026 into why Sim animations didn't line up with
objects (chairs, beds, toilet, bath, espresso machine, chess set). Read this before starting any
new animation or object-interaction work.

## Summary

Every symptom we chased (Sims sitting askew or where there was no chair, noodle arms, upside-down
cups, beds that did nothing, the bath played downstairs, chess pieces that never moved) came from
one of three root causes:

1. **We guessed at rules the game already encodes.** Placement, mirroring, which hand holds what,
   and which object half of a paired animation plays are all decided by the object's own scripts
   (BHAVs) and by data in the animation and object resources. Every guess we made (tolerances,
   fallback bones, "stay seated" heuristics, index-based lookups) eventually produced a visible bug.
2. **Script primitives and animation fields were stubbed, half-read or skipped.** Snap, Snap Into,
   Reach/Put, Change Material, animation events, the IK chains and several data scopes were missing
   or returned placeholder values. A stub that "returns true" makes a script carry on with wrong
   state, and the failure shows up much later as an animation problem.
3. **We tested the wrong thing.** Several fixes were signed off on lab runs that never reached the
   step being fixed, or by eye from one camera angle. Problems only became tractable once we had the
   animation lab, script tracing and automated checks over every animation.

**The core lesson: when an animation looks wrong, the bug is almost never in the animation data.
It is in an input the game's scripts feed it: the Sim's position and heading, the slot, the mirror
flag, the object state, or a primitive that silently didn't run.**

## What we got wrong, and the rules that replaced the guesses

### 1. Where an animation plays from

| We assumed | Actually |
|---|---|
| Sim animation, object animation, slot and held object could each be placed by their own rule. | There is one frame per interaction. Each Sim has a logical position and heading, set only by routing, **Snap** and **Snap Into (0x71)**. Animations play from it. |
| Every animation starts at the Sim. | Two families exist. Some start at the Sim; others (e.g. dining chair get-ins from S, SE, E, N) start 0.5–0.7 m out at the routing slot and end on the object origin. Each animation must start where the previous one left the body ("runs on"). |
| The animation header could be ignored. | The header carries a heading offset, priority and locomotion. The heading offset is applied **once, when the animation ends**, not on every loop repeat (the bed sleep loop turned her 90° and moved her 35 cm per repeat). |
| SLOT routing entries only give a position. | SLOT also gives the snap target and snap-to-direction. The get-in is chosen from where the Sim actually stands. |
| Mirroring is a rendering detail. | Animate Sim has a flip flag (operand 8 flag 0x01, from temp 3). Chair get-ins fill temp 3 from data scope 0x2F. Getting in from the left plays mirrored; ignoring it left the Sim 1.3 tiles off. |
| A 0.6-tile "close enough" tolerance and an `r_hand` fallback when the grip joint wasn't found were safe defaults. | Both caused sideways objects and wrong seats. "Stay seated if the script ended seated" made Sims sit where there was no chair. **No tolerances, no fallbacks: if a lookup fails, log it and fix the lookup.** |

Code: `NeighborhoodView::place_animation`, `snap_sim` and `snap_sim_into` hooks, `route_to_slot`
(`src/app/neighborhood_view.cpp`).

### 2. Paired (Sim + object) animations

- The object half's name is in the **object's own animation table** (0x86 / 0x192), not in the
  shared list, which only holds "." placeholders. Look it up **by name**:
  `"o2" + s[0] + s.substr(3)` for a Sim animation `s` (e.g. `a2o-…` → `o2a-…`). Looking it up by the
  same index played "scoot out" (index 31) for the dining chair's get-in.
- Scripts need to know which routing slot the Sim actually reached (the patio chair picked the
  wrong side because genie never told them).
- Old saves keep outdated table category numbers, and 2-tile tables have a far end that must be
  visible to the chair script. Both stopped chairs from being pushed in at load.

### 3. IK and the animation format

Our reader's layout was correct (cross-checked with OpenTS2); the bugs were in how we used the
data. Decoded from Body Shop (TS2BodyShop.exe, disassembled with Ghidra):

- The elbow is a hinge. Twist is split 75% to the wrist, and 65% of the shoulder twist goes to the
  bicep. Missing this caused the noodle arm.
- IK target types: **0** = animation space, **1** = relative to a joint (e.g. thigh), **2** = an
  object node.
- A target's rotation comes from `g.rotation`'s channel when it differs from the translation
  channel. Reading only the position channel flipped seated wrists palm-up.
- Euler angles must be unwrapped the short way (-147° → 169° is 44°, not 316°). This hit 750 Sim
  and 621 object animations and caused "starts wrong, ends right".
- Evenly spaced (baked) keys are at `duration * i / (count - 1)`.
- When one target hands over to another, blend turns by contact weight and orthonormalize, keeping
  the mirrored determinant.
- Hermite tangents made every check worse, so keys stay linear.
- Object-node targets follow the object's **animated** skeleton
  (`n = posed[b] * bones[b].world.inverse() * n`), not its rest pose. This is why hands didn't follow
  the espresso machine's moving parts.
- `Animation::with(overlay)` must copy the overlay's IK chains, or layering a carry pose onto a walk
  loses the hand target and the arm swings the cup.

### 4. Held objects

- The hand is chosen **once, at attach time**. A later mirrored animation must not move the object
  to the other hand. Layers keep their own mirror flag.
- When a mirrored animation is in play, the held pose must be mirrored too, or the cup is flipped
  180°.
- The `snapObjectPose` event poses the object in the hand (cup upright).
- Seated "DN" animations must not straighten the root (`stand_root_up`), or the Sim hunches.
- Object data **25 is the lockout count**. Find Best Object For Function skips objects with a
  lockout above 0, counting down one per tick. Ignoring it made "Put Cup Down" loop on the dining
  table forever.

Code: `place_held_objects`, `mirrored_bone` (`src/content/sim.cpp`).

### 5. Script primitives and data (SimAntics)

| Item | Rule |
|---|---|
| Snap Into (0x71) | Operand 9 flag 0x01 means the slot comes from `temp[operand 6]`. Hard-coding slot 0 put every chess piece on one slot. |
| Reach/Put (0x74) | Operand 9 flag 0x08 plays the object's own "Reach Anims" (0x92) entry `(ops[15] & 7) + (put ? 8 : 0)`. The take or put happens at the animation's `event=0`. Hands are slots 0 and 1: a second grab goes to slot 1, put uses slot 0 first. |
| Animation events (type 1005) | Text holds `event=N`, `snapObjectRoot`, `snapTargetSlot` (e.g. `auSkel:__R_Hand_grip__`, `o2a:__slot_chessboard_a_1_surface__`, `Oblivion`) and `snapObjectPose`. Read them; they say where objects go. |
| Change Material (0x6D) | Operands 0–1: material index in 0x88. Operands 3–4: mesh group in 0x87 (0xFFFF = all). Operands 5–7: the object. |
| Object data 0 | The graphic: an index into the "3D Model Names" STR# 0x85. One chess piece object can be any piece or the box. |
| Object data 19 | The lead tile. Equals the object's own id in every save; objects we created without it broke Run Tree By Name (0x1C) on the bath. |
| Contained objects | Up to 255, not 64 (the chessboard has 67 slots). |
| Data scope 0x1A | Table = `idx >> 7`, key = `idx & 0x7F`. |
| Data scope 0x2F | Constants by temp: `idx >> 13` scope, bits 3–12 table, bits 0–2 the temp holding the key. It used to always return 1. |
| Data scope 0x31 | Stack object's `slot[temp]`. |
| Routing failure | A failed route to a slot must fail the script. Pretending she arrived let the bath's snap pull her across on the wrong floor. Snap also sets the level from the object. |
| Missing object state | Lots can save objects with no script data (48 on the Goth lot, including the double bed). They must be initialised the way the game would, or every interaction silently does nothing. |

Code: `src/content/simantics.cpp` / `.h` (`finish_reach`, `change_material`, case 0x6D),
`update_script_graphics` and `apply_script_material` in `neighborhood_view.cpp`.

### 6. False leads worth remembering

- **"The world is drawn mirrored."** Swapped hand labels in the lab looked like proof. A
  side-by-side with the real game showed the world is correct; the lab was labelling mirrored
  animations by the animation's own limb names. Check against the real game before rebuilding a
  coordinate system.
- **Buy mode placing objects 180° from the preview** was a click-vs-drag threshold, not a
  coordinate bug.
- **The toilet's 0.7 m pop** was a paper-thin wall lamp blocking the floor tile in front, so the Sim
  couldn't route to her spot. Pops are often routing failures, not animation offsets.

## Process lessons

1. **Read the script before touching the animation.** BHAV disassembly plus the animation's event
   text explained every hard bug. Guessing from screenshots produced symptom-by-symptom fixes that
   regressed elsewhere.
2. **Make the test reach the step being fixed.** Several sign-offs were from lab runs that ended
   before the drink, the sleep loop or the put-down. Confirm in the log that the interaction ran to
   completion.
3. **Use the tools, and keep them current:**
   - Animation lab: `--lab` (watch normal play), `--lab "object:Interaction"`, `--lab-log`,
     `--lab-shots`, `--lab-every`, `--lab-sim`, `object#2`. Keys: F9 overlay, F10 pause, F11 step,
     F12 quarter speed. A start jump or turn far from 0 points straight at the bug.
   - Script tracing: a temporary `GENIE_TRACE` hook found the silent script failures. Remove it
     before delivering.
   - Animation audits (kept in project files under `deliveries/animfix/audit-tools/`): `fkaudit`
     compares IK results with the 1,424 arms the game keys both as FK and IK; `audit` flags
     impossible wrist and ankle bends across all 5,277 Sim animations. Run them after any change to
     posing, IK or key interpolation. Baseline: 112 hand turns over 45° off.
4. **Fix the shared cause, then re-run every interaction.** After each change we re-ran chair,
   toilet, bed, espresso (through cup put-down), bath and chess in the lab plus the 168 unit tests.
5. **Don't hide mismatches.** A "walk to the first frame if it starts too far away" safety net was
   offered and deliberately not built, because it would mask the next wrong input.

## Still open (as of December 20, 2026)

- Seated hands with thigh (type 1) targets are about 20 cm and 55° off in roughly 60 animations.
- Objects don't always return to their resting place after an animation ends.
- Change Material is only applied to objects created by scripts, so lamps and other lot objects
  don't change.
- Hand-to-object reaches can't be checked by the audit tools yet, because they need the object in
  the scene.

## Checklist for new animation or interaction work

- [ ] Identify which BHAV drives the interaction and read it (disassemble it if needed).
- [ ] Check every primitive it uses is implemented, not stubbed. Make unimplemented ones fail loudly.
- [ ] Check every data scope and object data field it reads returns real values.
- [ ] Find the routing slot and snap the script uses. Does the Sim start the first animation where it
      expects her, on the right level?
- [ ] Note which animations play mirrored and why (temp 3 / flip flag).
- [ ] Look up the object half of paired animations by name in the object's own table.
- [ ] Read the animation events (`event=N`, `snapObjectRoot`, `snapTargetSlot`, `snapObjectPose`)
      and make sure each one is handled.
- [ ] Apply the heading offset once, at the end.
- [ ] No new tolerances, fallback bones or "close enough" checks.
- [ ] Run the interaction to completion in the lab with `--lab-log`; start jumps and turns should be ~0.
- [ ] Run the audit tools and the unit tests; re-run the standard lab set (chair, toilet, bed,
      espresso, bath, chess).
- [ ] When something looks like a global coordinate bug, compare side by side with the real game first.
