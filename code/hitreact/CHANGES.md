# HitReact changes

## 2026-12-22 (catching the fall)

New, off unless the host turns it on (HR_SetCatchFall; RTCW: vr_ragCatchFall, default 1):
- **Catch-fall.** While a body is going down (HR_EU_FALL), it looks 0.4 s ahead along its
  chest's path (speed and gravity) every 33 ms, in three short traces, and finds the surface's
  slant from two more beside the one that hit. From 0.3 s before the chest gets there, the free
  arms (not clutching, not shot, not cut off) reach for it, each hand under its shoulder, a
  little ahead and out, elbows back and out; until then the startle flail goes on (the fixed
  clock-driven "hands out" pose is still used when nothing is found by 600 ms, and for the
  dying going over backwards). A hand within 3 in of the surface, or reaching when he lands,
  is planted there: the arm holds stiff for 60 ms, then gives over 150 ms. Alive (knocked
  down), the arms stay firm and carry part of his weight for 450 ms before he lies down;
  dying, they buckle and let go sooner. The head tucks and turns to one side. A planted hand
  keeps clutching off for up to 0.8 s.
- HRP_RagdollArmPush: a hand on the floor carries a share of his weight, pushing his chest up
  along the arm as HRP_RagdollLegPush does for the legs.
- hr_demo: HR_CATCHFALL=1 turns it on, HR_DEMO_BACK=1 shoots the row from in front.

With it off, hr_demo's timelines and frames are byte-identical to before (both host spaces).

## 2026-11-11b (review fixes)

Behaviour:
- **Parts that start inside each other.** A ragdoll's collision group was its slot (0-based) while the
  contact listener looked it up as slot + 1. The first ragdoll never got its pass-through (its
  overlapping parts were thrown apart at once), and every other one used its neighbour's table.
  The group is now slot + 1. This is the one change that alters RealRTCW's recorded output; with the
  same one-line fix put into the pre-HitReact code, old and new are byte-identical again.
- **Movers ran on past where they were placed.** A kinematic body keeps its speed, so with more than
  one step per frame (8 ms steps) a moving door or lift overshot by up to a frame's travel and snapped
  back. HRP_Step now stops a mover once it has arrived; teleport and hide clear its speed too.
- Muscles switched off mid-stun (options, or the head gone) left the stun's safety net and pin on.
- HR_Die with no hit point used the pelvis, so every trunk hit read as a gut shot. It now uses the
  middle of the part hit.

Robustness (no change for RealRTCW):
- HR_TraceLine read an uninitialised end point when a host trace callback didn't write one.
- RD_EuLimb copied from a frame that may not have been built (the value was never used).
- HRP_AddWorldHull / HRP_MoverAddHull with fewer than 4 points or NULL return early.
- HR_GetPoint checks its index. hr_physics.cpp includes <cstring> itself.
- hitreact.h says an hrBody_t must be zeroed before first use and freed with HR_BodyFree.
- `make test`: test/hr_test_movers.c and test/hr_test_overlap.c.

Known, left as tuned:
- In RD_EuFrame the "shot limb is softer" test (`limb == rd->euHurtLimb`) is also true for the chest
  and head when no limb is hurt (both 0), so on trunk shots the spine and neck run at 0.6 of their
  tone while staggering and 0.4 lying. The reactions were tuned with this in place.

## HR_DieAnimated (MoH Brutal Assault)

- `HR_DieAnimated(b)`: killed, with none of the library's own death behaviour. Balance help,
  the pin, the net and the planted legs are all turned off, so nothing in world space holds the
  pelvis up. The host then drives the joints toward the game's own death animation with
  `HRP_RagdollDrive` (parent to child only) and `HRP_RagdollTone`, fading their stiffness.
  OpenMoHAA's host (`cg_ragdoll.cpp`) does this: `cg_ragdollDeathAnim`, `cg_ragdollDeathTime`,
  a collapse when the weight leaves the feet or the hips lean past 35 degrees, and short flinches
  (`cg_ragdollFlinch`) for hits that don't kill.
