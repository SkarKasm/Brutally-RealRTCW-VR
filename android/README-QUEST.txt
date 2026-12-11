Brutally RealRTCW VR for standalone Quest 3 / 3S (test build)
==============================================================

The PC mod running on the headset itself, no PC or cable needed while you play.

This first Quest build has the Jolt ragdoll physics and the fix that keeps bodies from
sliding down stairs. To fit the headset's CPU it starts with:
  - the voxel gore off (the older, lighter gore is on)      g_voxelGore 0
  - the muscle-driven hit reactions off                      vr_activeRagdolls 0
  - Gore detail (VR speed) on Low                            vr_goreLite 2
  - physics at 62 Hz, at most 3 ms a frame                   vr_realWeights 0, vr_physicsBudget 3
Each one can be turned back on in the console or with the launcher's "extra console
commands" box, for example: +set g_voxelGore 1

Not in this build: the classic RealRTCW co-op mode (launcher 5 and 6 on the PC), Steam
friend joining and Steam achievements (there is no Steam on Quest).


What you need
-------------
- RealRTCW installed on your PC from Steam (it needs Return to Castle Wolfenstein).
  The game's files can't be shipped with the mod: you copy your own.
- The Quest in developer mode, and SideQuest (or adb) on the PC to install the APK.


Install
-------
1. Install BrutallyRealRTCW-VR-Quest.apk with SideQuest (drag it onto the SideQuest window)
   or:  adb install -r BrutallyRealRTCW-VR-Quest.apk
2. Start "Brutally RealRTCW VR" once from Unknown Sources in the app library. The launcher
   panel asks for "access to all files": allow it.
3. Plug the Quest into the PC, and copy from your RealRTCW folder
   (Steam\steamapps\common\RealRTCW) to the headset's  BrutallyRealRTCW  folder:
      Main                      (needed, about 1.8 GB)
      EE                        (Cursed Sands, if you want it)
      ET                        (Enemy Territory single player)
      TDA                       (The Dark Army: Uprising, from the Steam Workshop folder)
   Any custom campaign folder can go there too.
   With adb:  adb push "C:\...\RealRTCW\Main" /sdcard/BrutallyRealRTCW/
   Then also copy the original game's paks into that same BrutallyRealRTCW/Main folder:
   from Steam\steamapps\common\Return to Castle Wolfenstein\Main copy
      pak0.pk3, sp_pak1.pk3, sp_pak2.pk3, sp_pak3.pk3, sp_pak4.pk3
   (on the PC RealRTCW finds these by itself through Steam; on the headset it can't).
4. Start the app again and pick what to play. The game starts in VR.

The mod's own VR files are unpacked by the app into BrutallyRealRTCW/game, where your
settings and saves are kept too (the same as the "game" folder of the PC download).


Co-op
-----
The host picks "Host the RealRTCW campaign" (or Cursed Sands) and starts a NEW GAME.
The other player types the host's IP address (Quest: Settings > Wi-Fi > your network)
and picks "Join a friend who is hosting". Both need this same build. On the same Wi-Fi it
just works; over the internet the host's router has to forward UDP port 27960.


If something goes wrong
-----------------------
The game writes its log to the Android log: adb logcat -s BRRTCW SDL OpenXR
