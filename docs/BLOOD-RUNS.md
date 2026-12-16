# Blood runs (vr_bloodRuns)

Blood runs down wounded bodies and down walls the way it does in **TTWVR by KUPOkinz**, a VR mod
for Fallout: New Vegas. The design and every number come from KUPOkinz's Dynamic Blood System,
reverse-engineered from `TTWVR.dll` v1.2 with his permission. Thanks to KUPOkinz: credit him in
anything that uses this.

## On bodies (code/gore/bloodruns.cpp, glue in code/cgame/cg_gore.cpp and cg_vrgore.c)

- Each bullet wound starts 3 to 20 runs (heavy hits, meaning rounds of 45 damage and up and head
  shots, start 14 to 24). The first 4 to 6 start one after another, and the rest start up to
  2.5 s later. A knife wound starts short, thin, slow runs. One body has at most 24 running at once.
- Each run walks the character's own skin mesh one triangle at a time, downhill as the body is
  posed right now, with a gentle meander. It crosses texture seams and goes from one surface of
  the model to the next. Its trail is stored as triangle + barycentric points, so it stays glued
  to the skin when the body falls, ragdolls or is carried.
- A run that ends up hanging under the body (a chin, an arm, the bottom of a cut-off mesh) lets
  go as a falling drop (vr_bloodFX drop, which marks where it lands). A run stops where the skin
  is shot away.
- Runs are drawn as thin ribbons lying on the skin, fat at the wound and thin at the tip, darker
  as they dry. They are added to the wound-wall flesh draw (vr_goreflesh), so they are lit
  exactly like the body and need no new shaders or renderer.
- They replace the old single Overgrowth-style trail. The soak stain round each hole stays.

## On walls (code/cgame/cg_vrblood.c, VRW_*)

- Drops that land on a steep surface (a wall) collect in small cells. Once enough has gathered,
  it runs down the wall with TTWVR's meander, speed, soak-in rate (30 % of runs soak in fast and
  stay short), beads and width wobble. It stops, drips off an overhang, pools where it reaches a
  floor, or falls off an edge.
- Drawn with RTCW-VR's own pool blood (vr_bloodpool) across its middle.

## Settings

- `vr_bloodRuns 1` (default) turns it on. `vr_bloodRuns 0` brings back the old trail and no wall runs.
- `vr_goreLite 1` / `2` give fewer runs per wound (60 % / 35 %) and fewer running at once (16 / 8).
- `cg_blood 0` turns off all blood, as before.
- Needs the voxel gore on (g_vrx gore settings), because the runs walk the voxel gore's copy of the skin.

## Units

TTWVR uses 70 units a metre and RealRTCW about 40, so every length and speed is multiplied by
40/70 = 0.57.
