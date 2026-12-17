#!/usr/bin/env bash
set -euo pipefail

cd -- "$(dirname -- "$0")"

sdk="${ANDROID_HOME:-$HOME/Android/Sdk}"
tools="$sdk/build-tools/35.0.0"
platform="$sdk/platforms/android-35/android.jar"
key="$HOME/.local/share/modulez-player/android-signing/preview.jks"

test -f "$key"

mkdir -p build/classes build/dex

javac -source 8 -target 8 \
    -bootclasspath "$platform:$tools/core-lambda-stubs.jar" \
    -d build/classes TvActivity.java TvNetwork.java

"$tools/d8" --min-api 24 --lib "$platform" \
    --output build/dex build/classes/org/modulez/tv/*.class

"$tools/aapt" package -f \
    -M AndroidManifest.xml \
    -A assets \
    -S res \
    -I "$platform" \
    -F build/unsigned.apk

(cd build/dex && zip -q ../unsigned.apk classes.dex)

"$tools/zipalign" -f 4 \
    build/unsigned.apk build/aligned.apk

"$tools/apksigner" sign \
    --ks "$key" --ks-pass pass:android \
    --out build/Modulez-TV-1.0.apk build/aligned.apk

"$tools/apksigner" verify --verbose build/Modulez-TV-1.0.apk

ls -lh build/Modulez-TV-1.0.apk
