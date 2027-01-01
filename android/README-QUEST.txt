Brutally RealRTCW VR for standalone Quest 3 / 3S, version 0.23 (test build)
===========================================================================

The PC mod running on the headset itself, no PC or cable needed while you play.

This Quest build has the Jolt ragdoll physics with the muscle-driven hit reactions (active
ragdolls), the full blood system (Gore detail High: droplets, arterial streams, drips,
blood on clothes), RealBlood (the blood system from KUPOkinz's TTWVR mod for Fallout: New
Vegas VR: blood that runs down a wounded body and drips off it, runs down walls, and lands
on the people it hits) and the fix that keeps bodies from sliding down stairs. To fit the
headset's CPU it starts with:
  - the voxel gore off (bodies keep their skin whole, and   g_voxelGore 0
    RealBlood still bleeds from every wound)
  - physics at 62 Hz, at most 3 ms a frame                   vr_realWeights 0, vr_physicsBudget 3
If the game slows down in big fights, set Gore detail to Medium or Low in the launcher's
settings, or turn the hit reactions off with the extra console command
+set vr_activeRagdolls 0
or RealBlood's runs off with +set vr_bloodRuns 0

New in 0.23:
  - The PC's blood and gore on the headset: the voxel gore is on (wounds open the body, the
    real skeleton, skull and organs inside it, blood that runs down bodies and walls), with
    the PC's speed work: big wounds drawn in batches, wounds worked out on a thread of their
    own, less detail on bodies further off. Voxels are coarser than the PC's to fit the
    headset (vr_goreVoxel 0.6). Saved settings from older builds get g_voxelGore 1 once.
    If it's too slow: Gore detail Medium or Low in the launcher, or +set g_voxelGore 0.
  - The dead lie where they were thrown, not dragged back to where they died.

New in 0.22 (MoH Brutal Assault's newer features, as in the PC build of Dec 29):
  - Shot deaths act out the game's death animation as the body goes limp; a staggering man's
    free arm hangs or guards instead of sticking out; blasts throw bodies along the ground.
  - Organ damage (g_organDamage 1): a round through the spine at the neck kills at once; through
    the throat he goes down, voiceless, gurgling, and dies in 15-20 s; the heart, the low spine,
    both lungs, the liver, spleen and kidneys each have their own outcome, and a rifle round
    does more than a pistol's or a submachine gun's.
  - A man who gave up makes a run for it a few seconds later when you aren't aiming at him
    (g_surrenderFlee 1); cornered, his hands go up again; out of sight long enough, he's gone.
  - A round into the gun in an enemy's hands knocks it out of them (g_gunShootOut 1): he draws
    his pistol, or gives up if it was his pistol. A hand shot through: pistol in the other hand
    (g_handDisarm 1); both hands, he gives up.
  - The kill cam (g_killCam 1) is the flatscreen game's; in VR it's off unless cg_killCamVR 1.
  - vr_debug 9 logs all of these to the console.

New in 0.21 (looking for the three crashes: in Dark Army Uprising, Cursed Sands and Trondheim):
  - An animation frame a model doesn't have no longer reads past the model's data: it is drawn
    with its first frame instead. A campaign's own models, and poses this mod builds on them,
    could ask for one.
  - Everything the mod keeps about bodies, heads, limbs and models starts fresh on each map.
    On the headset the game's code may stay loaded from one map to the next (on the PC it is
    always loaded fresh), and what it kept pointed at the last map's models. If that happens,
    the console says "the game module stayed loaded from the last map".

New in 0.20:
  - A jaw that's shot off falls to the floor. Shot off next to a wall or with the head on the
    floor, it used to hang in the air where it came off.
  - Working the Mosin Nagant's bolt no longer drags its clip back through the rifle. If the
    rifle's bolt is its own part, the bolt moves; if not, nothing moves while the hand works
    it. The console command  vrweapparts  lists the held gun's parts, and  vr_boltPart <n>
    picks the part drawn as the bolt by hand (-2, the default: worked out by itself).
  - The launcher shows this build's version.
  - When the game crashes, it now writes where: crash-backtrace.txt in the game folder on the
    headset (next to crashlog.txt, the console's last lines). Both help find the cause.

New in 0.19:
  - Men catch their falls. Going down, a man looks where he will land and, just before he
    hits, puts his free hands out for the floor (or wall). His elbows give as he lands and
    his head turns away. Knocked down alive, he holds himself up on his arms a moment before
    he lies down; dying, his arms buckle. Going over backwards, the living put their hands
    down behind them. To go back to the old fixed "hands out" fall:  +set vr_ragCatchFall 0

New in 0.18:
  - Scopes work in the right eye too. With the shared scene (0.16) the right eye was shown
    the left eye's eyepiece, dark unless the left eye was behind the scope. Each eye now
    gets its own, and so do the binoculars' lenses and the comfort vignette.

New in 0.17:
  - Sound now uses OpenAL, like the PC version. Music comes back and gunfire is no longer
    muffled or silent after you die and load a checkpoint.
  - The menus use the full widescreen layout, so buttons on the right side (such as Load
    Game in the load menu) are in view, and the cursor sits exactly where you point.

Two speed-ups for big maps (new in 0.16), each with an extra console command to turn it off
if something looks wrong:
  - the game builds each frame's scene once and shows it to both eyes  +set vr_eyeReplay 0
  - on a map with distance fog, nothing past the fog's end is drawn    +set r_farCull 0
  - optional: a draw distance for maps without fog, in game units (the sky is still drawn,
    distant scenery pops in), e.g. +set r_farCullDist 6000 (0, the default: off)

Not in this build: the classic RealRTCW co-op mode (launcher 5 and 6 on the PC), Steam
friend joining and Steam achievements (there is no Steam on Quest).


What you need
-------------
- RealRTCW installed on your PC from Steam (it needs Return to Castle Wolfenstein).
  The game's files can't be shipped with the mod: you copy your own.
- The Quest in developer mode (Meta Horizon phone app: Devices > your headset >
  Headset settings > Developer mode), and Rookie Sideloader, SideQuest or adb on the PC
  to install the APK.
- Space on the headset: about 1.6 GB for Main and the original game's paks, plus
  0.9 GB for the HD packs, 1.5 GB for Cursed Sands, 3.4 GB for TDA, 6.5 GB for ETSP.


Install
-------
1. Plug the Quest into the PC (accept the "Allow USB debugging" prompt in the headset),
   then install BrutallyRealRTCW-VR-Quest.apk: drag it onto Rookie Sideloader or the
   SideQuest window, or:  adb install -r BrutallyRealRTCW-VR-Quest.apk
   If Rookie says "Object reference not set to an instance of an object", it has lost the
   headset: unplug and replug the cable, accept the prompt, and try again (or use adb).
   Updating: install the new APK over the old one the same way; your game files,
   settings and saves are kept.
2. Start "Brutally RealRTCW VR" once from Unknown Sources in the app library. The launcher
   asks for "access to all files" (the red bar at the bottom): click it and allow it.
3. Plug the Quest into the PC, and copy from your RealRTCW folder
   (Steam\steamapps\common\RealRTCW) to the headset's  BrutallyRealRTCW  folder:
      Main                      (needed, HD packs included if you have the space)
      EE                        (Cursed Sands, if you want it)
      ET                        (Enemy Territory single player)
      TDA                       (The Dark Army: Uprising)
      any add-on folder         (capuzzo, trondheim, ... see "Add-ons" below)
   The four HD packs in Main (z_realrtcw_textures_hd, z_realrtcw_models_hd,
   z_realrtcw_models_characters_hd, z_realrtcw_sounds_hd, 0.9 GB together) are optional:
   leave them out if the headset is short of space. Textures are compressed on the
   headset (ETC2), so the HD packs fit in its memory.
   If you made hand edits with the PC hand editor, copy  game\main\z_vr_zhandedits.pk3
   from your PC's RealRTCW folder into BrutallyRealRTCW/Main as well.
   With adb:  adb push "C:\...\RealRTCW\Main" /sdcard/BrutallyRealRTCW/
   Then also copy the original game's paks into that same BrutallyRealRTCW/Main folder:
   from Steam\steamapps\common\Return to Castle Wolfenstein\Main copy
      pak0.pk3, sp_pak1.pk3, sp_pak2.pk3, sp_pak3.pk3, sp_pak4.pk3
   (on the PC RealRTCW finds these by itself through Steam; on the headset it can't).
   If TDA is not in your RealRTCW folder, it is in the Steam Workshop folder:
      Steam\steamapps\workshop\content\1379630\2253494213  (copy it as TDA)
4. Start the app again and pick what to play. The launcher asks whether you're playing
   standing or seated (seated raises you to a standing height in the game), then the
   game starts in VR.

The mod's own VR files are unpacked by the app into BrutallyRealRTCW/game, where your
settings and saves are kept too (the same as the "game" folder of the PC download).


The launcher
------------
The same launcher as on the PC, as a flat panel: point with a controller, pull the
trigger to click, push the thumbstick up or down to scroll. Settings (gore detail,
turning, play stance, moving, shots follow the sights, music, extra console commands)
are kept between starts. A choice left on "Keep" does not touch your game settings.


Add-ons
-------
Every add-on folder that has pk3 files and sits next to Main shows on the launcher's
Add-ons page, by the name in its description.txt, with one of its level shots behind it.
Pick one and press PLAY: the game starts with that add-on loaded; start its campaign
from PLAY in the game's menu, as on the PC.
The game's own ADD-ONS menu works too: it lists the same folders, LAUNCH restarts the
game with the add-on, and "Unload mods" goes back to RealRTCW.


Co-op
-----
The host picks "Host RealRTCW Campaign" (or "Host Cursed Sands Campaign") and starts a
NEW GAME. The other player picks "Join a Friend" and types the host's address; the
host's launcher shows it when a Host button is picked (or Quest: Settings > Wi-Fi >
your network). Both need this same build. On the same Wi-Fi it
just works; over the internet the host's router has to forward UDP port 27960.


Loading
-------
The loading screen shows the mission's level shot and a loading bar. The first time
each map loads takes a little longer, while its textures are compressed.


If something goes wrong
-----------------------
The game writes its log to the Android log: adb logcat -s BRRTCW SDL OpenXR
and to BrutallyRealRTCW/game/main/rtcwconsole.log on the headset.
Texture compression can be turned off with the extra console command
+set r_vrTexCompress 0
