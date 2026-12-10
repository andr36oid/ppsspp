#!/bin/bash
# Owner-run only. The agent has not run adb or touched a device.
set -euo pipefail
base=$(cd -- "$(dirname -- "$0")" && pwd)
out=${1:?Usage: record-bolt.sh HOST_OUTPUT_DIRECTORY [SECONDS]}
seconds=${2:-180}
[[ $seconds =~ ^[0-9]+$ && $seconds -ge 30 && $seconds -le 900 ]] || { echo 'Use 30..900 seconds' >&2; exit 2; }
mkdir -p -- "$out"
expected=$(python3 -c 'import json,sys;print(json.load(open(sys.argv[1]))["apk_sha256"])' "$base/CHECKS.json")
previous=675b029218d121c31592ec0f79930bc40e35a3e797d6cd9c949c5b64c10446e3
echo "Recording begins now for $seconds seconds; play the same Vulkan battle/reloads while this runs."
adb shell -T '/debug_ramdisk/su -c sh' > "$out/capture.log" 2>&1 <<SCRIPT
set -eu
pkg=org.ppsspp.ppsspp.a35pgo
apk=\$(pm path "\$pkg")
apk=\${apk#package:}
set -- \$(sha256sum "\$apk")
case "\$1" in
  "$expected"|"$previous") captured_apk=\$1;;
  *) echo 'Wrong APK: use the measured A35 PGO APK or the BOLT-ready APK'; exit 1;;
esac
pid=\$(pidof "\$pkg")
case "\$pid" in ''|*' '*) echo 'Start exactly one PPSSPP A35 PGO process before recording'; exit 1;; esac
dest=/data/local/tmp/a36-ppsspp-bolt
mkdir -p "\$dest"
printf '%s\n' "\$captured_apk" > "\$dest/apk-sha256.txt"
cat /proc/"\$pid"/maps > "\$dest/maps.before.txt"
cat /proc/cpuinfo > "\$dest/cpuinfo.txt"
uname -a > "\$dest/uname.txt"
echo "Recording PID \$pid for $seconds seconds. Play the same God of War Vulkan battle now."
/system/bin/simpleperf record -e cpu-clock:u -f 1000 -p "\$pid" --duration $seconds -o "\$dest/perf.data"
cat /proc/"\$pid"/maps > "\$dest/maps.after.txt"
sha256sum "\$dest/perf.data"
chmod 0644 "\$dest/perf.data" "\$dest/apk-sha256.txt" "\$dest/maps.before.txt" "\$dest/maps.after.txt" "\$dest/cpuinfo.txt" "\$dest/uname.txt"
SCRIPT
adb pull /data/local/tmp/a36-ppsspp-bolt/. "$out/"
printf 'Recorded raw CPU-clock samples in %s/perf.data; return that directory, not just a symbol report.\n' "$out"
