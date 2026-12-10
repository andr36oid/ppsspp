# PPSSPP v2.0 stock build on our A35 pipeline

Result: both APKs built first try, no source edits, no overlay fixes needed beyond the planned adaptations. Nothing installed, no adb, no git writes, nothing under /andr36oid/src touched.

Source: /srv/ppsspp-20/upstream, tag v2.0, commit 30ac244e064748164c2ea4a135a597761aa1ab63. All submodules were already initialised. `git status` is clean (only ignored files: .gradle/, android/versionname.txt, android/versioncode.txt, which upstream's build writes itself).

## APKs (arm64-v8a only, debug-signed with the throwaway keystore, v1+v2 signatures verify)

| mode | path | sha256 |
|---|---|---|
| base | /srv/ppsspp-20/out/ppsspp-v20base.apk | b05a6570a6fc562f46717118dd09df09681e92e2525738ddb24c8ad7c8ecfdbc |
| A35 | /srv/ppsspp-20/out/ppsspp-v20a35.apk | 6a4fbfdee8431b39d364c577459efb2af9687f085c77777f8495ca9bfc08675d |

- `org.ppsspp.ppsspp.v20base`, label "PPSSPP v20 base"; `org.ppsspp.ppsspp.v20a35`, label "PPSSPP v20 A35". Both versionName 2.0, versionCode 200000000, minSdk 21, targetSdk 37.
- Unstripped libs: /srv/ppsspp-20/build/{baseline,a35}/android/intermediates/cxx/RelWithDebInfo/*/obj/arm64-v8a/libppsspp_jni.so
- compile_commands.json: /srv/ppsspp-20/native/{baseline,a35}/RelWithDebInfo/*/arm64-v8a/

## Build times (gradle --no-daemon --max-workers=8, 8 compile / 1 link pools, otherwise idle host)

- Baseline: 4m52s wall (292 s). First run, so it includes the Gradle 9.9.2 download and dependency resolution (incl. protoc).
- A35 (ThinLTO, -O3, -mcpu=cortex-a35+crypto+crc): 4m10s wall (250 s), dependencies already cached.
- Logs: /srv/ppsspp-20/logs/{baseline,a35}-build.log. Free RAM stayed ~245 GB, no other heavy build seen.

## Verification

- Tune applied: in the A35 compile_commands.json, 1328 of 1328 entries have `-mcpu=cortex-a35+crypto+crc`, `-O3` and `-flto=thin`; zero `-O2`. Baseline: 1328 entries, none of the A35 flags, 1324 at `-O2` (4 upstream `-O3`). So the `CMAKE_PROJECT_PPSSPP_INCLUDE` hook fires.
- Link line (A35) has `-fuse-ld=lld --gc-sections --icf=safe --lto-O3 --thinlto-jobs=8` and `-Bsymbolic-functions` on ppsspp_jni only.
- GLES and Vulkan both linked in both builds, from symbols in the unstripped libppsspp_jni.so: GLRenderManager, GPU_GLES, GPU_Vulkan, VKContext and VulkanContext all present (baseline 65/18/26/82/208 symbols, A35 43/14/20/76/166, lower because of LTO inlining). The APK holds libppsspp_jni.so plus the four libadrenotools hook libs and libc++_shared.so. 47 `Java_*` JNI exports in both; FFmpeg `av_*`/`avcodec_*` symbols present in both.
- I did not run collect.py or audit-builds.py. They are copied into build-support but hardcode 1.19.3 paths and the old FFmpeg archives, so they need adapting before use.

## What differed from 1.19.3

1. **Gradle version.** Upstream now uses Gradle 9.9.2 with AGP 9.5.3 (1.19.3 used our /opt/gradle-8.14.3 with AGP 8.11.1). Gradle 8.14.3 cannot run AGP 9, so the build uses the in-tree `./gradlew`, which downloaded gradle-9.9.2-bin into ~/.gradle/wrapper/dists (network needed once). The repo also has an upstream daemon-JVM spec (JetBrains JDK 21); the matching toolchain was already in ~/.gradle/jdks. The system OpenJDK 21.0.9 is what launches the wrapper. run.sh is /srv/ppsspp-20/build-support/run.sh; it is the BUILD.md command with `./gradlew` in place of /opt/gradle-8.14.3/bin/gradle.
2. **Build script is android/build.gradle.kts, with the new DSL** (`android.newDsl=true`, compileSdk/targetSdk 37, protobuf plugin with protoc 4.36.2 from Maven, new platform android-37.0 which was already in the SDK). The old init script worked unchanged in structure (`finalizeDsl`, abiFilters, signingConfigs, sourceSets manifest overlay, cmake arguments all still accepted).
3. **init script changes:** work dir /srv/ppsspp-20, versionName 2.0 / versionCode 200000000, new app IDs and labels, and NDK 28.2.13676358 for both modes (upstream declares NDK 29.0.14206865; our init script overrides ndkVersion/ndkPath, so NDK 29 is not needed). Removed `experimentalProperties['android.ndk.suppressMinSdkVersionError']` because upstream's root gradle.properties already sets `android.ndk.suppressMinSdkVersionError=21`. Everything else (job pools, -DUSE_CCACHE=OFF, tune include only for a35, throwaway keystore) is as before. Versions are overridden in the init script; upstream's own git-derived "v2.0 / 200000000" happens to match.
4. **FFmpeg is vendored C source, no prebuilt archives.** ext/ffmpeg is FFmpeg 3.0.2 with PPSSPP patches, built by ext/ffmpeg-build/CMakeLists.txt as ONE static library `ffmpeg` from sources.mk (160 C files), with a hand-kept config.h and all asm and arch SIMD off (every ARCH_/SIMD HAVE_ is 0). It is built with the normal flags, so it now gets A35 flags, -O3 and ThinLTO bitcode in the tuned build and links through LTO. Consequences: the 1.19.3 `--exclude-libs libavcodec.a:...` hack and the notes about old Clang 3.8 NEON prebuilts in tune.cmake are obsolete and were removed (only `-Bsymbolic-functions` stays). Note the other side: 2.0's FFmpeg has no NEON assembly at all (before, the prebuilt archives had NEON FFT/video kernels), so FFmpeg audio/video decode (ATRAC3+, H.264 for video) runs on compiler-vectorised C. This matters for any later perf comparison against 1.19.3.
5. **CMake include hook.** Top-level `project(PPSSPP)` is unchanged, `cmake_minimum_required(3.16)`. `CMAKE_PROJECT_PPSSPP_INCLUDE` works as before, confirmed by the flags on all 1328 units. The DEFER-based -O2 to -O3 fixup and the `android/jni/app-android.cpp` visibility override still apply (the file still exists at that path).
6. **minSdk / NDK API.** minSdk = 21 in Gradle, native `-DANDROID_PLATFORM=android-21`; arm64 needs API 21 anyway, so no minSdk error on NDK 28. Manifest minSdk is now 21 (was 9 in 1.19.3). No special handling needed beyond upstream's gradle.properties line.
7. **Submodules / host tools.** Submodules are different from 1.19.3: ext/ffmpeg is gone as a submodule (now vendored), and new ones include ext/aemu_postoffice, ext/rcheevos, ext/lua, ext/zstd, ext/cpu_features, ext/nanosvg, ext/libchdr (see `git submodule status`). No new host tool was required, but the build needs network for Gradle 9.9.2, Maven artifacts (protoc, AGP 9.5.3) and Gradle toolchain download via foojay if the JDK is missing.
8. Other observations: NDK 28 links with 16 KB max page size automatically; the "Lint baseline" messages and 15 compiler warnings per build are upstream noise; "RELEASE_STORE_FILE is missing" is expected, our init script supplies the signing config.

## Source edits

None. No file in /srv/ppsspp-20/upstream was edited. All changes are in /srv/ppsspp-20/build-support (a36.init.gradle, tune.cmake, two manifests, run.sh; collect.py, audit-builds.py, audit-simd.py are unmodified 1.19.3 copies).

## Rebuild

```
/srv/ppsspp-20/build-support/run.sh baseline   # then: a35
```
APK lands in /srv/ppsspp-20/build/<mode>/android/outputs/apk/normal/release/android-normal-release.apk.
