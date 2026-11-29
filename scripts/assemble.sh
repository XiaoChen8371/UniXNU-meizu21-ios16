#!/usr/bin/env bash
# Assemble a build workspace from this repository: fetch each upstream source at its pinned revision,
# apply the Meizu 21 patch and overlay, and lay the board code and scripts out where the build expects them.
#
#   scripts/assemble.sh [WORKSPACE]          (default: ./work)
#
# Environment:
#   IOS_ROOT_APFS   path of the iOS 16.5 (20F66) root APFS image you extracted yourself (see docs/building.md)
#   SKIP_FETCH=1    reuse upstream checkouts already present in WORKSPACE/.upstream
#
# Proprietary inputs (iOS image, SDK, vendor firmware) are not fetched; see proprietary-files.txt.
set -euo pipefail
REPO=$(cd "$(dirname "$0")/.." && pwd)
WS=$(mkdir -p "${1:-$REPO/work}" && cd "${1:-$REPO/work}" && pwd)
UP="$WS/.upstream"
mkdir -p "$UP" "$WS/native" "$WS/sources" "$WS/build"
lock="$REPO/sources.lock.json"

fetch() { # name url revision -> $UP/name at revision
  local d="$UP/$1"
  if [ "${SKIP_FETCH:-0}" = 1 ] && [ -d "$d/.git" ]; then return; fi
  rm -rf "$d"; git init -q "$d"
  git -C "$d" remote add origin "$2"
  local n; for n in 1 2 3 4 5; do git -C "$d" fetch -q --depth 1 origin "$3" && break; [ $n = 5 ] && { echo "fetch failed: $2" >&2; exit 1; }; sleep 5; done
  git -C "$d" -c advice.detachedHead=false checkout -q FETCH_HEAD
  [ "$(git -C "$d" rev-parse HEAD)" = "$3" ] || { echo "revision mismatch for $1" >&2; exit 1; }
}

# Patched upstream components -> native/<workspace>
python3 - "$lock" <<'EOF' > "$UP/components.txt"
import json, sys
lock = json.load(open(sys.argv[1]))
for name, c in lock.items():
    if name == 'external': continue
    print(name.replace('/', '_'), c['repository'], c['revision'], c['patch'], c['overlay'], c['workspace'])
EOF
while read -r id url rev patch overlay dest; do
  echo "== $id ($rev)"
  fetch "$id" "$url" "$rev"
  rm -rf "$WS/$dest"; mkdir -p "$WS/$dest"
  git -C "$UP/$id" archive HEAD | tar -x -C "$WS/$dest"
  (cd "$WS/$dest" && patch -s -p1 < "$REPO/$patch")
  [ -d "$REPO/$overlay" ] && cp -a "$REPO/$overlay/." "$WS/$dest/"
done < "$UP/components.txt"

# Third-party checkouts used in place, with the local changes this port made
python3 - "$lock" <<'EOF' > "$UP/external.txt"
import json, sys
for name, e in json.load(open(sys.argv[1]))['external'].items():
    print(name, e['repository'], e['revision'], e.get('patch', '-'))
EOF
while read -r name url rev patch; do
  echo "== sources/$name ($rev)"
  fetch "ext_$name" "$url" "$rev"
  rm -rf "$WS/sources/$name"; cp -a "$UP/ext_$name" "$WS/sources/$name"
  [ "$patch" != - ] && git -C "$WS/sources/$name" apply "$REPO/$patch"
done < "$UP/external.txt"

# Board code and build entry points
rm -rf "$WS/native/meizu21"; cp -a "$REPO/board" "$WS/native/meizu21"
cp "$REPO"/scripts/build-menu-firmware.py "$REPO"/scripts/meizu21-xnu-shim.S "$REPO"/scripts/package-xnu-test.py \
   "$REPO"/scripts/prepare-stock-io.py "$REPO"/scripts/decode-meizu-log.py "$WS/"
cp "$REPO"/scripts/build-release.sh "$REPO"/scripts/build-rust-bridge-v2.sh "$WS/build/"

# Machine paths
grep -rlI -e '@MEIZU21_ROOT@' -e '@IOS_ROOT_APFS@' "$WS/native" "$WS/build" "$WS"/*.py 2>/dev/null | while read -r f; do
  sed -i "s#@MEIZU21_ROOT@#$WS#g; s#@IOS_ROOT_APFS@#${IOS_ROOT_APFS:-/path/to/os16.apfs}#g" "$f"
done
echo "workspace ready: $WS"
echo "next: place the inputs from proprietary-files.txt, then: bash $WS/build/build-release.sh"
