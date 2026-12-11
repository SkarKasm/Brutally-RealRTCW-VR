#!/bin/bash
# Linux test build of the Quest code paths (gl4es over GLES, OpenXR GLES binding, Jolt),
# run against tools/questsim/xrsim.c, a simulated Quest 3.
#   SDL3_LINUX=... FFMPEG_LINUX=... GL4ES_LINUX=<dir with libGL.so.1 from gl4es> tools/questsim/build_sim.sh
set -e
cd "$(dirname "$0")/../.."
JNI=$(dirname "$(readlink -f "$(which javac)")")/../include
make -j"$(nproc)" release \
  PLATFORM=linux ARCH=x86_64 \
  BUILD_SERVER=0 BUILD_CLIENT=1 BUILD_GAME_SO=1 BUILD_GAME_QVM=0 BUILD_STANDALONE=0 \
  USE_RENDERER_DLOPEN=0 USE_OPENAL=0 USE_CURL=0 USE_MUMBLE=0 USE_VOIP=0 USE_JOLT=1 \
  USE_INTERNAL_LIBS=1 USE_LOCAL_HEADERS=1 \
  ANDROID_CFLAGS="-DQUEST_SIM -DUSE_GL4ES -I$PWD/code/openxr-include -I$JNI -I$JNI/linux" \
  SDL_CFLAGS="" SDL_LIBS="-L$SDL3_LINUX/lib -lSDL3 -Wl,-rpath,$SDL3_LINUX/lib $GL4ES_LINUX/libGL.so.1 -Wl,-rpath,$GL4ES_LINUX -lEGL -ldl" \
  FFMPEG_CFLAGS="-I$FFMPEG_LINUX/include" \
  FFMPEG_LIBS="-L$FFMPEG_LINUX/lib -lavformat -lavcodec -lswscale -lswresample -lavutil -Wl,-rpath,$FFMPEG_LINUX/lib" \
  CLIENTBIN=RealRTCW-questsim \
  "$@"
