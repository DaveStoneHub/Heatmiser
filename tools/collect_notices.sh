#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
# Gather the licence and notice files that go with a firmware build into one
# zip, for the release: this project's LICENSE and NOTICE, the third-party
# texts kept in the repo, and the licence and NOTICE files of the exact
# ESP-IDF and managed components the build used.
#
# Run after 'idf.py build', with ESP-IDF's environment exported:
#   tools/collect_notices.sh build/heatmiser_bridge_licenses.zip
set -eu
OUT=${1:?usage: collect_notices.sh OUT.zip}
case "$OUT" in /*) ;; *) OUT="$PWD/$OUT" ;; esac
ROOT=$(cd "$(dirname "$0")/.." && pwd)
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
D="$WORK/licenses"
mkdir -p "$D/third_party"

cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/THIRD_PARTY_NOTICES.md" "$D/"
cp "$ROOT"/LICENSES/*.txt "$D/third_party/"
cp "$ROOT/components/ui/fonts/OFL.txt" "$D/third_party/OFL-1.1-Manrope-BarlowCondensed.txt"
cp "$ROOT/components/ui/fonts/LICENSE-Lucide.txt" "$D/third_party/ISC-Lucide.txt"

# Licence-like files at the top of a source tree.
grab() { # dir name
  found=0
  for f in "$1"/LICENSE* "$1"/LICENCE* "$1"/COPYING* "$1"/NOTICE* "$1"/COPYRIGHT*; do
    [ -f "$f" ] || continue
    mkdir -p "$D/build/$2"
    cp "$f" "$D/build/$2/"
    found=1
  done
  [ "$found" = 1 ] || echo "warning: no licence file in $1" >&2
}

if [ -n "${IDF_PATH:-}" ] && [ -d "$IDF_PATH" ]; then
  grab "$IDF_PATH" esp-idf
  [ -f "$IDF_PATH/docs/en/COPYRIGHT.rst" ] && cp "$IDF_PATH/docs/en/COPYRIGHT.rst" "$D/build/esp-idf/"
else
  echo "warning: IDF_PATH not set; ESP-IDF's licence files not collected" >&2
fi

MC="$ROOT/managed_components"
if [ -d "$MC" ]; then
  for c in "$MC"/*/; do
    grab "${c%/}" "$(basename "$c")"
  done
  # The Matter SDK sits inside esp-matter, and NOTICE files can sit below a
  # component's top level.
  find "$MC" -maxdepth 6 \( -path '*/connectedhomeip/LICENSE' -o -name 'NOTICE*' \) \
       -type f -not -path '*/test*' 2>/dev/null |
  while read -r f; do
    rel=${f#"$MC"/}
    mkdir -p "$D/build/$(dirname "$rel")"
    cp "$f" "$D/build/$rel"
  done
else
  echo "warning: no managed_components; run 'idf.py build' first" >&2
fi

rm -f "$OUT"
(cd "$WORK" && python3 -c 'import shutil,sys; shutil.make_archive(sys.argv[1], "zip", ".", "licenses")' "${OUT%.zip}")
echo "wrote $OUT"
