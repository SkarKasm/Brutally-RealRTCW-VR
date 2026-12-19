# Building the Quest (standalone Android) version

Built on Linux, no Gradle. Output: `build/BrutallyRealRTCW-VR-Quest.apk` (arm64, Quest 2/Pro/3/3S).
Install and play: see `README-QUEST.txt`.

## What it uses

| Part | From |
| --- | --- |
| Engine, renderer, cgame/qagame/ui | this repository, cross-compiled with the main `Makefile` (`android/build_native.sh`) |
| gl4es (desktop GL on GLES) | `android/jni/gl4es`, copied from [RTCWQuest](https://github.com/DrBeef/RTCWQuest) (MIT) |
| SDL 3.4.8 | libsdl.org release, built with CMake + NDK; its Java activity classes go in the APK |
| FFmpeg 8.0 | decoders for the intro video only (vp8/vp9, vorbis/opus, matroska), LGPL shared libraries |
| OpenXR loader 1.1.49 | Khronos `openxr_loader_for_android` AAR (Maven Central); headers in `code/openxr-include` |

## Steps

```sh
export NDK=~/android-ndk-r27c            # NDK r27
export ANDROID_HOME=~/android-sdk        # platforms;android-34, build-tools;35.0.0
export SDL3_SRC=~/SDL3-3.4.8
export SDL3_ANDROID=~/sdl3-android       # cmake -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 ... && cmake --install
export FFMPEG_ANDROID=~/ffmpeg-android   # ./configure --target-os=android --arch=aarch64 --enable-shared --disable-everything --enable-decoder=vp8,vp9,opus,vorbis ...
export OPENXR_LOADER=~/oxr/jni/arm64-v8a/libopenxr_loader.so
export OPENAL_ANDROID=~/openal-android     # OpenAL Soft 1.24.3: cmake -DCMAKE_TOOLCHAIN_FILE=$NDK/build/cmake/android.toolchain.cmake -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DALSOFT_UTILS=OFF -DALSOFT_EXAMPLES=OFF -DALSOFT_REQUIRE_OPENSL=ON, then libopenal.so here
export MOD_GAME_DIR="<the PC download>/game" # the mod's pk3s and vr_controls.cfg go in the APK

android/build_native.sh
android/build_apk.sh
```

`android/debug.keystore` signs the APK; it is made on the first build and kept out of Git.
Keep the same one between builds or the headset refuses to update the app over the old one.

## How the port works

- `code/sys/sys_android.c`: game files in `/sdcard/BrutallyRealRTCW`, settings, saves and the
  mod's pk3s (unpacked from the APK) in `/sdcard/BrutallyRealRTCW/game`, like the PC download.
- `code/qcommon/vm.c`: Android only loads code from the APK, so the game modules are
  `libcgame_sp.so`, `libqagame_sp.so` and `libui_sp.so` there.
- `code/sdl/sdl_glimp.c`: a GLES 3 context, with gl4es on top for the GL1 renderer.
- `code/client/cl_vr.c`: the same OpenXR code as on the PC, with the Android loader, the GLES
  binding, and the swapchain images attached through the driver directly (gl4es can't).
- Quest defaults (all can be changed in game): voxel gore off, active ragdolls off,
  `vr_realWeights 0`, `vr_physicsBudget 3`. Jolt ragdolls with the active (muscle-driven) hit reactions, the full blood (`vr_goreLite 0`) and the stairs fix are on; `vr_questDefaults` moves saved settings from older test builds over once.
- No Steam: co-op is by IP address (`hostcoop`, `connect`).
