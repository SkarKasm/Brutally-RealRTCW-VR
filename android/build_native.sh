#!/bin/bash
# Builds the engine (libmain.so, renderer linked in) and the game modules for Quest (arm64 Android).
# Needs: Android NDK, an SDL3 build for Android, an FFmpeg build for Android.
#   NDK=... SDL3_ANDROID=... FFMPEG_ANDROID=... android/build_native.sh [make args]
set -e
cd "$(dirname "$0")/.."
: "${NDK:?set NDK to the Android NDK folder}"
: "${SDL3_ANDROID:?set SDL3_ANDROID to the SDL3 Android install (lib/libSDL3.so)}"
: "${FFMPEG_ANDROID:?set FFMPEG_ANDROID to the FFmpeg Android install}"
API=29
# gl4es first (ndk-build): the renderer's GL runs through it
GL4ES_OUT=$PWD/build/android-gl4es
"$NDK/ndk-build" -C android/jni NDK_PROJECT_PATH="$PWD/android" APP_BUILD_SCRIPT=Android.mk \
  NDK_APPLICATION_MK=Application.mk NDK_OUT="$GL4ES_OUT/obj" NDK_LIBS_OUT="$GL4ES_OUT/libs" -j"$(nproc)"
GL4ES_LIBS=$GL4ES_OUT/libs/arm64-v8a
TC=$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin
make -j"$(nproc)" release \
  PLATFORM=linux ARCH=arm64 CROSS_COMPILING=1 \
  CC="$TC/aarch64-linux-android$API-clang" CXX="$TC/aarch64-linux-android$API-clang++" \
  BUILD_SERVER=0 BUILD_CLIENT=1 BUILD_GAME_SO=1 BUILD_GAME_QVM=0 BUILD_STANDALONE=0 \
  USE_RENDERER_DLOPEN=0 USE_OPENAL=1 USE_OPENAL_DLOPEN=1 USE_CURL=0 USE_MUMBLE=0 USE_VOIP=0 USE_JOLT=1 \
  USE_INTERNAL_LIBS=1 USE_LOCAL_HEADERS=1 \
  OPTIMIZE="-O2 -ffast-math" OPTIMIZEVM="-O2" \
  ANDROID_CFLAGS="-fPIC -fsigned-char -fno-omit-frame-pointer -gline-tables-only -DUSE_GL4ES -I$PWD/code/openxr-include" \
  SDL_CFLAGS="" SDL_LIBS="-L$SDL3_ANDROID/lib -lSDL3" \
  FFMPEG_CFLAGS="-I$FFMPEG_ANDROID/include" \
  FFMPEG_LIBS="-L$FFMPEG_ANDROID/lib -lavformat -lavcodec -lswscale -lswresample -lavutil" \
  CLIENTBIN=libmain FULLBINEXT=.so NOTSHLIBLDFLAGS="-shared -Wl,--no-undefined -L$GL4ES_LIBS -lgl4es -llog -landroid -lEGL" \
  B=build/android-arm64 "$@"
