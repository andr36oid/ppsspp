#!/usr/bin/env bash
# Builds the optimised PPSSPP (A35 tuning + profile + local patches in the source tree) as package org.ppsspp.ppsspp.opt.
#   A36_SHIP=1 A36_APPID=org.ppsspp.ppsspp build-opt.sh ...   the build for images (label PPSSPP, lasting key in /andr36oid/keys)
#   build-opt.sh /abs/merged.profdata <name>     -> /andr36oid/work/reports/ppsspp-a35/<name>/{PPSSPP-<name>.apk,libppsspp_jni.so}
set -euo pipefail
profile=$(realpath -- "$1"); name=$2; work=/srv/ppsspp-a35; out=/andr36oid/work/reports/ppsspp-a35/$name
/opt/android-sdk/ndk/28.2.13676358/toolchains/llvm/prebuilt/linux-x86_64/bin/llvm-profdata show "$profile" >/dev/null
src=$work/${A36_SRC:-upstream}; tag=${A36_TREE:-}   # A36_SRC=upstream-1.20 A36_TREE=-120 A36_VNAME=1.20.4 A36_VCODE=...: another source tree, own build folders
[[ -n ${A36_SRC:-} ]] || [[ $(git -C "$src" rev-parse HEAD) == e49c0bd8836a8a8f678565357773386f1174d3f5 ]]
mkdir -p "$out"; git -C "$src" diff > "$out/source.patch"
cd "$src"
env ANDROID_HOME=/opt/android-sdk ANDROID_SDK_ROOT=/opt/android-sdk A36_MODE=pgo-use A36_PGO_DATA="$profile" A36_APPID=${A36_APPID:-org.ppsspp.ppsspp.opt} A36_SHIP=${A36_SHIP:-} A36_TREE=$tag A36_VNAME=${A36_VNAME:-} A36_VCODE=${A36_VCODE:-} \
  GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.hooksPath GIT_CONFIG_VALUE_0=/dev/null \
  ${A36_GRADLE:-/opt/gradle-8.14.3/bin/gradle} --no-daemon --max-workers=8 \
  -Dorg.gradle.jvmargs='-Xmx3g -XX:ActiveProcessorCount=8' \
  -I "$work/opt-build-support/opt.init.gradle" :android:assembleNormalRelease --console=plain
apk=$(find "$work/build/pgo-use$tag" -name '*.apk' -newer "$out/source.patch" | head -1); [[ -s $apk ]]
cp "$apk" "$out/PPSSPP-$name.apk"
lib=$(find "$work/native/pgo-use$tag" "$work/build/pgo-use$tag" -name libppsspp_jni.so -newer "$out/source.patch" -size +100M | head -1); [[ -z $lib ]] || cp "$lib" "$out/libppsspp_jni.so"
cp "$profile" "$out/training.profdata"; sha256sum "$out/PPSSPP-$name.apk"
