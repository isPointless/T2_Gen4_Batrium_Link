#!/bin/sh
# Build the release files for GitHub: release/t2link-<version>.bin and
# release/gen4boat-<version>.apk (version from ./VERSION).
#
#   tools/release.sh            build them
#   tools/release.sh --publish  also create the GitHub release v<version> (gh CLI), remove the
#                               older releases (below) and deploy the website from main
#   tools/release.sh --prune    only remove the older releases
#
# Only the two newest versioned releases (vX.Y.Z) stay on GitHub: the app lists just those,
# and a T2 link refuses firmware older than the version before its newest (rollback
# limit). Older ones are deleted with their files; their git tags stay. The release "map"
# (the offline map) is not touched.
#
# The app finds releases by their files: *.apk (the app), *.bin (T2 link firmware).
# Needs: PlatformIO, JDK 17 + Android SDK (Gen4_Android_App/local.properties), the
# signing key (private/android/keystore.properties: every version must use the same key).
set -e
root=$(cd "$(dirname "$0")/.." && pwd)
ver=$(cat "$root/VERSION")
publish=0
prune_only=0
for a in "$@"; do
    case "$a" in
    --publish) publish=1 ;;
    --prune) prune_only=1 ;;
    *) echo "unknown option $a"; exit 1 ;;
    esac
done

# keep the two newest vX.Y.Z releases, delete the rest (not their tags, not "map")
prune() {
    old=$(gh release list --limit 200 --json tagName -q '.[].tagName' | grep -E '^v[0-9]+\.[0-9]+\.[0-9]+$' | sort -V -r | tail -n +3)
    if [ -z "$old" ]; then echo "== no older releases to remove"; return; fi
    for t in $old; do
        echo "== removing release $t (its tag stays)"
        gh release delete "$t" -y
    done
}
if [ $prune_only = 1 ]; then prune; exit 0; fi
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
    prune
    # the website: the github-pages environment only deploys from main, not from the tag
    echo "== deploying the website from main"
    gh workflow run pages.yml --ref main
fi
