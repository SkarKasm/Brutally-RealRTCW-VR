#!/bin/bash
# Packs the Quest APK from the native build (android/build_native.sh) without Gradle.
#   ANDROID_HOME=... NDK=... SDL3_SRC=... SDL3_ANDROID=... FFMPEG_ANDROID=... OPENXR_LOADER=... OPENAL_ANDROID=... \
#   MOD_GAME_DIR=<the PC download's "game" folder, for the mod's pk3s> android/build_apk.sh
set -e
cd "$(dirname "$0")/.."
ROOT=$PWD
: "${ANDROID_HOME:?}" "${NDK:?}" "${SDL3_SRC:?}" "${SDL3_ANDROID:?}" "${FFMPEG_ANDROID:?}" "${OPENXR_LOADER:?}" "${OPENAL_ANDROID:?}" "${MOD_GAME_DIR:?}"
BT=$ANDROID_HOME/build-tools/35.0.0
JAR=$ANDROID_HOME/platforms/android-34/android.jar
NATIVE=$ROOT/build/release-linux-arm64-nosteam
OUT=$ROOT/build/apk
rm -rf "$OUT"; mkdir -p "$OUT"/{java,classes,lib/arm64-v8a,assets,res}

# Java: SDL's activity classes and ours
cp -r "$SDL3_SRC/android-project/app/src/main/java/org" "$OUT/java/"
cp -r android/app/java/com "$OUT/java/"
javac -source 8 -target 8 -nowarn -encoding UTF-8 -classpath "$JAR" -d "$OUT/classes" $(find "$OUT/java" -name '*.java') 2>&1 | grep -v "^warning\|^Note" || true
( cd "$OUT/classes" && jar cf ../classes.jar . )
"$BT/d8" --release --min-api 29 --lib "$JAR" --output "$OUT" "$OUT/classes.jar"

# native libraries (Android only loads code from the APK)
L=$OUT/lib/arm64-v8a
cp "$NATIVE/libmain.so" "$L/"
cp "$NATIVE/main/cgame.sp.arm64.so" "$L/libcgame_sp.so"
cp "$NATIVE/main/qagame.sp.arm64.so" "$L/libqagame_sp.so"
cp "$NATIVE/main/ui.sp.arm64.so" "$L/libui_sp.so"
cp "$ROOT/build/android-gl4es/libs/arm64-v8a/libgl4es.so" "$L/"
cp "$SDL3_ANDROID/lib/libSDL3.so" "$L/"
for f in avformat avcodec avutil swscale swresample; do cp "$FFMPEG_ANDROID/lib/lib$f.so" "$L/"; done
cp "$OPENXR_LOADER" "$L/libopenxr_loader.so"
# OpenAL Soft (the PC's sound system: music, voices, fades; the engine's own mixer stubs
# them out), built for arm64 with its OpenSL ES backend, see android/README-BUILD.md
cp "$OPENAL_ANDROID/libopenal.so" "$L/"
cp "$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$L/"
"$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-strip" --strip-unneeded "$L"/*.so

# the mod's own files, unpacked to /sdcard/BrutallyRealRTCW/game on first start
INSTALL=$OUT/assets/install.txt
echo "# asset  destination under /sdcard/BrutallyRealRTCW" > "$INSTALL"
echo "# built $(date -u +%Y-%m-%dT%H:%M:%SZ) (a new value makes the app write every file again)" >> "$INSTALL"
for dir in main EE ET; do
	[ -d "$MOD_GAME_DIR/$dir" ] || continue
	for f in "$MOD_GAME_DIR/$dir"/*.pk3 "$MOD_GAME_DIR/$dir"/vr_controls.cfg; do
		[ -f "$f" ] || continue
		n=$(basename "$f")
		# the game never loads a pk3 named zz_* (files.c turns zz_ back into sp_, its own sort
		# trick for sp_pak*): downloads up to December 10 have zz_vr_bloodmatch.pk3
		[ "$n" = zz_vr_bloodmatch.pk3 ] && n=z_vr_zbloodmatch.pk3
		mkdir -p "$OUT/assets/$dir"
		cp "$f" "$OUT/assets/$dir/$n"
		echo "$dir/$n game/$dir/$n" >> "$INSTALL"
	done
done
cp android/README-QUEST.txt "$OUT/assets/README-QUEST.txt"
# the launcher's art: RealRTCW's own menu art and font, the same files as the PC launcher's
mkdir -p "$OUT/assets/launcher"
cp misc/launcher/res/*.png misc/launcher/res/*.jpg misc/launcher/res/font.dat "$OUT/assets/launcher/"
echo "README-QUEST.txt README-QUEST.txt" >> "$INSTALL"

# resources, manifest, then the package
"$BT/aapt2" compile --dir android/app/res -o "$OUT/res.zip"
"$BT/aapt2" link -I "$JAR" --manifest android/app/AndroidManifest.xml -o "$OUT/base.apk" \
	"$OUT/res.zip" -A "$OUT/assets" --min-sdk-version 29 --target-sdk-version 32
( cd "$OUT" && zip -q -r base.apk classes.dex lib )
"$BT/zipalign" -f -p 4 "$OUT/base.apk" "$OUT/aligned.apk"

KS=android/debug.keystore
[ -f "$KS" ] || keytool -genkeypair -keystore "$KS" -storepass android -keypass android -alias debug \
	-dname "CN=Brutally RealRTCW VR debug" -keyalg RSA -keysize 2048 -validity 10000 >/dev/null
"$BT/apksigner" sign --ks "$KS" --ks-pass pass:android --key-pass pass:android \
	--out "$ROOT/build/BrutallyRealRTCW-VR-Quest.apk" "$OUT/aligned.apk"
ls -la "$ROOT/build/BrutallyRealRTCW-VR-Quest.apk"
