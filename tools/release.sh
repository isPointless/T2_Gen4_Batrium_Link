#!/bin/sh
# Build the release files for GitHub: release/t2link-<version>.bin and
# release/gen4boat-<version>.apk (version from ./VERSION).
#
#   tools/release.sh            build them
#   tools/release.sh --publish  also create the GitHub release v<version> (gh CLI)
#
# The app finds releases by their files: *.apk (the app), *.bin (T2 link firmware).
# Needs: PlatformIO, JDK 17 + Android SDK (Gen4_Android_App/local.properties), the
# signing key (private/android/keystore.properties: every version must use the same key).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
ver=$(cat "$root/VERSION")
publish=0
for a in "$@"; do
    case "$a" in
    --publish) publish=1 ;;
    *) echo "unknown option $a"; exit 1 ;;
    esac
done
[ -f "$root/private/android/keystore.properties" ] || { echo "no signing key (private/android/keystore.properties)"; exit 1; }
pio=${PIO:-$HOME/.platformio/penv/bin/pio}
export JAVA_HOME=${JAVA_HOME:-/opt/homebrew/opt/openjdk@17/libexec/openjdk.jdk/Contents/Home}
mkdir -p "$root/release"

echo "== firmware $ver"
cd "$root/Gen4_Batrium_T2LINK"
"$pio" run -t clean >/dev/null   # a changed VERSION is not always picked up by an incremental build
"$pio" run
cp .pio/build/t2can/firmware.bin "$root/release/t2link-$ver.bin"

echo "== app $ver"
cd "$root/Gen4_Android_App"
./gradlew --console=plain clean assembleRelease
cp app/build/outputs/apk/release/app-release.apk "$root/release/gen4boat-$ver.apk"

ls -l "$root/release"
if [ $publish = 1 ]; then
    gh release create "v$ver" "$root/release/t2link-$ver.bin" "$root/release/gen4boat-$ver.apk" \
        --title "v$ver" --notes "T2 link firmware and Gen4 Boat app $ver"
fi
