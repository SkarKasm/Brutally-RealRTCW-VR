#!/bin/bash
# Runs the Quest-path Linux build (build_sim.sh) against the xrsim simulated Quest 3.
#   [CAP=frames] [CMDS=script] [SIMHOME=dir] run_sim.sh <name> <seconds> [engine args...]
# SIMROOT (default ~/sim) holds:
#   base/main      the game's Main folder (pak0.pk3, sp_pak1-4.pk3 and RealRTCW's pk3s and cfgs)
#   home/main      fs_homepath: the mod's pk3s, vr_controls.cfg and links to the built modules
#   xrsim.json     { "file_format_version": "1.0.0",
#                    "runtime": { "name": "xrsim", "library_path": "<path to libxrsim.so>" } }
#   out/<name>/    each run's console log, xrsim.log and captures (PPM: eye0, eye1, ui layer)
# CMDS script lines (see tests/): "sleep N" (seconds), "snap" (capture the next frame),
# "press <OpenXR input path> <value> <frames>", anything else is typed into the game console.
# Needs Xvfb, Mesa (EGL, GLES 3) and the libraries build_sim.sh was linked with.
NAME=$1; SECS=$2; shift 2
SIMROOT=${SIMROOT:-$HOME/sim}
OUT=$SIMROOT/out/$NAME; rm -rf "$OUT"; mkdir -p "$OUT"
rm -f /tmp/.X99-lock /tmp/.X11-unix/X99
Xvfb :99 -screen 0 1280x720x24 -nolisten tcp >"$OUT/xvfb.log" 2>&1 &
XPID=$!
sleep 1.5
export DISPLAY=:99 XR_RUNTIME_JSON=$SIMROOT/xrsim.json XRSIM_OUT="$OUT"
[ -n "$CAP" ] && export XRSIM_CAPTURE="$CAP"
export SDL_VIDEO_X11_FORCE_EGL=1 SDL_VIDEO_FORCE_EGL=1 SDL_AUDIO_DRIVER=dummy
BIN=$(cd "$(dirname "$0")/../.." && pwd)/build/release-linux-x86_64-nosteam/RealRTCW-questsim.x86_64
feed() {
  [ -n "$CMDS" ] || { sleep "$SECS"; return; }
  while IFS= read -r line; do
    case "$line" in
      sleep\ *) sleep "${line#sleep }" ;;
      snap) touch "$OUT/snap"; echo "[feed] snap at $(date +%T)" >> "$OUT/feed.log"; sleep 0.5 ;;
      press\ *) echo "${line#press }" >> "$OUT/input"; echo "[feed] $line at $(date +%T)" >> "$OUT/feed.log"; sleep 0.5 ;;
      ""|//*) ;;
      *) printf '%s\n' "$line"; echo "[feed] $line at $(date +%T)" >> "$OUT/feed.log"; sleep 0.7 ;;
    esac
  done < "$CMDS"
  sleep "$SECS"
}
cd "$SIMROOT"
HOMEP=${SIMHOME:-$SIMROOT/home}
timeout -s INT -k 10 "$SECS" "$BIN" +set fs_basepath "$SIMROOT/base" +set fs_homepath "$HOMEP" \
  +set vr_enable 1 +set developer 1 +set logfile 2 "$@" < <(feed) > "$OUT/stdout.txt" 2>&1
RC=$?
pkill -P $$ 2>/dev/null
kill $XPID 2>/dev/null; wait $XPID 2>/dev/null
echo "exit $RC" | tee -a "$OUT/stdout.txt"
