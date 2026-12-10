# PPSSPP v1.19.3: baseline and Cortex-A35

Stage one is delivered. Installable debug-signed, arm64-only APKs, matching unstripped `libppsspp_jni.so`, exact per-file flags and verification receipts are in `baseline/` and `a35/`. Checksums: `SHA256SUMS`. No device was accessed and no game/performance measurement was run.

## Inputs and toolchains

Upstream tag `v1.19.3`, commit `e49c0bd8836a8a8f678565357773386f1174d3f5`, with the recursively pinned submodules in `submodules.txt`. The coordinator explicitly allowed read-only upstream downloads. There were no commits, pushes, issues, PRs or publishing. All work is in `/srv/ppsspp-a35`; `/andr36oid/src` was not edited. No `sync` command was run.

- Baseline: upstream Gradle `normalRelease`, NDK r21e **21.4.7075529**, Android Clang **9.0.9**, matching the compiler identity in the shipped APK. Its normal CMake configuration is **RelWithDebInfo**, not Release: the configured commands contain 1,006 `-O2` and four `-O3` entries.
- Tuned: NDK r28c **28.2.13676358**, Android Clang **19.0.1**. Clang 9 rejects `-fno-semantic-interposition`; the toolchain upgrade is therefore part of the tuned experiment. This is not a same-compiler isolation of `-mcpu` alone.
- Both: Gradle **8.14.3**, Android Gradle Plugin **8.11.1**, OpenJDK **21.0.9**, SDK/target **35**, CMake **3.22.1-g37088a8**, Ninja **1.10.2**, C++17 and static libc++. Exact version output is in `TOOL-VERSIONS.json`.
- Manifest minSdk stays upstream's 9. Native arm64 necessarily targets API **21** in both builds. The r28 build uses AGP's documented `android.ndk.suppressMinSdkVersionError=21` build option rather than changing emulator source or the manifest.

The baseline validates version, compiler identity, upstream settings, JNI and the build/packaging pipeline. Its APK cannot be byte-identical to stock because the package identity/signing/paths differ. Equal performance against stock remains the owner's on-console control measurement; it is not claimed from static checks.

## Exact tuning

All 1,010 configured native compilation entries have `-O3 -mcpu=cortex-a35+crypto+crc`. The 1,004 unique product object files actually built are all LLVM bitcode; five optional, unused glslang/SPIRV-Cross sources and one precompiled header explain the count difference. CMake's two compiler-ID probe objects are not product objects. See `ABI-AND-LTO.json`.

C/C++ flags add `-flto=thin -fno-plt -fno-semantic-interposition -fvisibility=hidden -ffunction-sections -fdata-sections -mno-outline-atomics -mno-fix-cortex-a53-835769`; C++ also uses `-fvisibility-inlines-hidden`. The target is ARMv8.0-A plus the RK3326's crypto/CRC, without relying on ARMv8.1 atomics. The requested A53-843419 negative linker spelling is unsupported by both LLD versions; specifying the actual A35 CPU suppresses Clang's automatic `--fix-cortex-a53-843419`. `a35/driver-link-check.txt` proves the emitted linker invocation has no such workaround. No nonexistent flag was silently accepted.

Linking uses LLD, `--gc-sections --icf=safe --lto-O3 --thinlto-jobs=8`. `-Bsymbolic-functions` applies to `ppsspp_jni` only, preserving the auxiliary driver-hook libraries' interposition contract. Safe ICF preserves address-significant functions. No new fast-math/Ofast or emulator configuration changes were made; upstream's own floating-point/aliasing flags remain.

The JNI wrapper TU has `-fvisibility=default` because upstream's 42 Java functions lack `JNIEXPORT`. All 42 exports are retained. Other TUs retain hidden defaults; no blanket export map hides the C++ runtime or driver-hook APIs. The old bundled FFmpeg NEON objects use direct references to global FFT tables; modern LLD requires those static archives to be local. The main link therefore adds `--exclude-libs,libavcodec.a:libavformat.a:libavutil.a:libswresample.a:libswscale.a`. This fixes their relocation binding without replacing the NEON code or changing C++/hook ABI.

`FLAGS.txt`, `compile_commands.json`, `link-command.txt` and `ninja-expanded-commands.json` in each result directory contain the actual commands, not just intended settings. No rebuilt source file had to remain at `-O2`.

## Source/build changes

There are **no native or Java emulator source patches**. `ABI-AND-LTO.json` checks the main repository and every recursive submodule for tracked source differences. The external build overlays in `build-support/` implement only:

1. App IDs `org.ppsspp.ppsspp.base` / `org.ppsspp.ppsspp.a35`, labels `PPSSPP base` / `PPSSPP A35`, arm64-only filtering and the throwaway signing key.
2. Explicit NDK/CMake paths, separate output directories, eight compile jobs / one link and the r28 minSdk diagnostic option.
3. The requested tuning, including upstream target-local `-O2` -> `-O3`, JNI visibility preservation and FFmpeg static-archive binding described above.

All four hook SOs are upstream `libadrenotools` outputs and are retained. They are not external injected libraries. Their required function exports, `DF_1_GLOBAL` and dependency on `libhook_impl.so` are checked for both APKs. An early checker incorrectly expected a single SO; it was corrected before either build was announced ready.

## Rebuild from scratch

These commands use the paths supplied in the brief. Read-only GitHub downloads are required for the pinned upstream source/submodules. Start with the supplied SDK/Gradle, and install missing SDK components with its `sdkmanager` if necessary:

```bash
REPORT=/andr36oid/work/reports/ppsspp-a35
WORK=/srv/ppsspp-a35
mkdir -p "$WORK/downloads" "$WORK/toolchains" "$WORK/logs" "$WORK/build-support"
cp -a "$REPORT/build-support/." "$WORK/build-support/"
/opt/android-sdk/cmdline-tools/latest/bin/sdkmanager --sdk_root=/opt/android-sdk \
  'platforms;android-35' 'build-tools;35.0.0' 'cmake;3.22.1' 'ndk;28.2.13676358'
curl -fL https://dl.google.com/android/repository/android-ndk-r21e-linux-x86_64.zip \
  -o "$WORK/downloads/android-ndk-r21e-linux-x86_64.zip"
printf '%s  %s\n' ad7ce5467e18d40050dc51b8e7affc3e635c85bd8c59be62de32352328ed467e \
  "$WORK/downloads/android-ndk-r21e-linux-x86_64.zip" | sha256sum -c -
unzip -q "$WORK/downloads/android-ndk-r21e-linux-x86_64.zip" -d "$WORK/toolchains"
env GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.hooksPath GIT_CONFIG_VALUE_0=/dev/null \
  git clone --branch v1.19.3 --depth 1 --recurse-submodules --shallow-submodules --jobs 4 \
  https://github.com/hrydgard/ppsspp.git "$WORK/upstream"
git -C "$WORK/upstream" rev-parse HEAD
# Must be e49c0bd8836a8a8f678565357773386f1174d3f5.
```

The bundled key is deliberately throwaway. To replace it, remove **only your fresh build-support debug.keystore**, then generate another:

```bash
keytool -genkeypair -keystore "$WORK/build-support/debug.keystore" \
  -storepass android -keypass android -alias androiddebugkey \
  -keyalg RSA -keysize 2048 -validity 3650 -dname 'CN=PPSSPP local test'
```

Build each separately. This preserves stock's package and data; no APK is installed by these commands:

```bash
cd "$WORK/upstream"
for MODE in baseline a35; do
  env ANDROID_HOME=/opt/android-sdk ANDROID_SDK_ROOT=/opt/android-sdk A36_MODE="$MODE" \
    GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.hooksPath GIT_CONFIG_VALUE_0=/dev/null \
    /opt/gradle-8.14.3/bin/gradle --no-daemon --max-workers=8 \
    -Dorg.gradle.jvmargs='-Xmx3g -XX:ActiveProcessorCount=8' \
    -I "$WORK/build-support/a36.init.gradle" :android:assembleNormalRelease \
    --console=plain > "$WORK/logs/$MODE-build.log" 2>&1
  python3 "$WORK/build-support/collect.py" "$MODE"
done
python3 "$WORK/build-support/audit-builds.py"
```

`collect.py` writes the result files under this report directory. It verifies APK signing/alignment, package/label/version/ABI, native symbol/debug data, equality of all loaded sections before/after stripping, backend code, actual compile/link flags and XXH3's selected NEON implementation. `audit-builds.py` checks dependency ABI, actual product bitcode, byte-identical assets and clean source/submodule content. No tests are added to any repository.

Builds on this loaded host: baseline full build 3m58s; first tuned full compilation/link pass 3m13s. Final conservative export/static-archive binding was relinked incrementally (1m21s). These are host build diagnostics, not emulation speed measurements.

## SIMD and prebuilt limitations

XXH3 preprocessing selects `XXH_VECTOR=XXH_NEON` in both builds; all A35 units advertise NEON, crypto and CRC. The handwritten God-of-War vertex decoder selects its NEON branch on arm64; the AArch64 vertex-decoder JIT emits NEON/FMLA explicitly. See `SIMD.md` and `PREBUILTS.json` for the recorded evidence.

FFmpeg's five supplied static archives are shared byte-for-byte between control and tuned builds. Their embedded configuration already uses **O3** and their AArch64 kernels include NEON FFT/video code. They are generic ARMv8 scheduling, built with old Clang 3.8/NDK r11c, and cannot participate in LTO as machine-code archives. The upstream rebuild script assumes obsolete Windows/GCC4.9 NDK layouts; porting it and revalidating the exact old codec feature set was not a cheap build-only change. They were retained, as allowed by the brief. The supplied thread profile attributes 0.79% to the ATRAC3p IPQF routine, versus 57.79% to the whole native library; no claim is made that every FFmpeg routine is tuned.

NDK libc++/libc++abi/compiler-rt static runtime objects and the device's dynamic Bionic libc also remain toolchain/system prebuilts. Other linked bundled source dependencies use the recorded A35/ThinLTO settings. Upstream intentionally defines `PNG_ARM_NEON_OPT=0` because of its PNG correctness issue; that remains unchanged. ARM64 SIMD is available to other code, but this is not a claim that every scalar loop vectorizes. The compiler flags do not retune runtime-generated PSP JIT instructions (29.24% of the supplied profile).

## Owner's comparison

Use the new app entries; neither APK replaces `org.ppsspp.ppsspp`. Fresh installs on Android 11 use upstream scoped-storage setup. Choose a separate Memory Stick directory/copy for each test and match the stock settings manually; explicitly choosing the stock public folder would share its saves/settings despite the distinct Android package IDs. No old INI or owner's data was copied or modified by this build.

Both GLES and Vulkan implementations are linked and retained, with JNI and dependency ABI checks passed. Their actual rendering, stability and FPS on the console are for the owner to test. The baseline is the control for separating build differences from the tuned result. PGO preparation follows stage-one delivery and has not been used to train either APK.

## Stage two ready

The instrumented APK is now prepared as `org.ppsspp.ppsspp.pgo` / `PPSSPP pgo`. It was compiled and audited but **never executed**. Exact device path, explicit dump command, owner-run collector, merge and profile-use rebuild instructions are in [pgo-instr/BUILD.md](pgo-instr/BUILD.md). `MANIFEST.json` and `pgo-instr/PGO-CHECKS.json` record the preparation; no training profile or profile-use APK exists yet. Owner stage-one measurements are recorded separately in HARDWARE-RESULTS.md.

## Owner-trained profile-use build

Delivered as `org.ppsspp.ppsspp.a35pgo` / `PPSSPP A35 PGO` in [a35-pgo/BUILD.md](a35-pgo/BUILD.md), using the owner-recorded 12-reload Vulkan God of War profile. Exact coverage and the two harmless unused-zlib-file diagnostics are reported there. No device was accessed by this worker.
