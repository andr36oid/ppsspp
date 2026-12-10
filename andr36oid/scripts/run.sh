#!/bin/bash
# usage: run.sh baseline|a35
MODE=$1; WORK=/srv/ppsspp-20
cd $WORK/upstream
date +%s > $WORK/logs/$MODE-start
env ANDROID_HOME=/opt/android-sdk ANDROID_SDK_ROOT=/opt/android-sdk A36_MODE="$MODE" \
  GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=core.hooksPath GIT_CONFIG_VALUE_0=/dev/null \
  ./gradlew --no-daemon --max-workers=8 \
  -Dorg.gradle.jvmargs='-Xmx3g -XX:ActiveProcessorCount=8' \
  -I $WORK/build-support/a36.init.gradle :android:assembleNormalRelease \
  --console=plain > $WORK/logs/$MODE-build.log 2>&1
echo "exit $?" >> $WORK/logs/$MODE-build.log
date +%s > $WORK/logs/$MODE-end
