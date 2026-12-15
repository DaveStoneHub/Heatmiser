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

# Licence-like files at the top of a source tree. Returns 1 if there are none.
grab() { # dir name
  found=1
  for f in "$1"/LICENSE* "$1"/LICENCE* "$1"/COPYING* "$1"/NOTICE* "$1"/COPYRIGHT*; do
    [ -f "$f" ] || continue
    mkdir -p "$D/build/$2"
    cp "$f" "$D/build/$2/"
    found=0
  done
  return $found
}

# Every component in the build, its version and licence. Some registry
# packages (the esp-bsp ones, for example) declare their licence in
# idf_component.yml but ship no licence file.
LIST="$D/build/COMPONENTS.txt"
mkdir -p "$D/build"
printf '%-40s %-14s %-14s %s\n' COMPONENT VERSION LICENCE "LICENCE TEXT" > "$LIST"
row() { # name version licence text
  printf '%-40s %-14s %-14s %s\n' "$1" "${2:--}" "${3:--}" "$4" >> "$LIST"
}
field() { # yml key
  [ -f "$1" ] || return 0
  sed -n "s/^$2: *[\"']\{0,1\}\([^\"']*\)[\"']\{0,1\} *\$/\1/p" "$1" | head -n 1
}

if [ -n "${IDF_PATH:-}" ] && [ -d "$IDF_PATH" ]; then
  grab "$IDF_PATH" esp-idf || echo "warning: no licence file in $IDF_PATH" >&2
  if [ -f "$IDF_PATH/docs/en/COPYRIGHT.rst" ]; then
    mkdir -p "$D/build/esp-idf"
    cp "$IDF_PATH/docs/en/COPYRIGHT.rst" "$D/build/esp-idf/"
  fi
  ver=$(cd "$IDF_PATH" && git describe --tags 2>/dev/null || true)
  row esp-idf "$ver" Apache-2.0 "build/esp-idf/ (component notices: COPYRIGHT.rst)"
else
  echo "warning: IDF_PATH not set; ESP-IDF's licence files not collected" >&2
fi

MC="$ROOT/managed_components"
if [ -d "$MC" ]; then
  for c in "$MC"/*/; do
    c=${c%/}; name=$(basename "$c")
    ver=$(field "$c/idf_component.yml" version)
    lic=$(field "$c/idf_component.yml" license)
    if [ -z "$lic" ]; then
      # No licence field: take it from the sources' SPDX headers. Example
      # code under CC0 or the Unlicense needs no notice, so leave it out.
      lic=$(grep -rhoE 'SPDX-License-Identifier: *[A-Za-z0-9.+-]+' \
              --include='*.c' --include='*.h' --include='*.cpp' "$c" 2>/dev/null |
            sed 's/.*: *//' | grep -vxE 'CC0-1.0|Unlicense' | sort -u | paste -sd, - || true)
    fi
    if grab "$c" "$name"; then
      row "$name" "$ver" "$lic" "build/$name/"
    elif [ "$lic" = Apache-2.0 ]; then
      row "$name" "$ver" "$lic" "LICENSE (the same Apache-2.0 text)"
    elif [ -n "$lic" ]; then
      row "$name" "$ver" "$lic" "none shipped; see THIRD_PARTY_NOTICES.md"
      echo "warning: $name is $lic but ships no licence text" >&2
    else
      row "$name" "$ver" "?" "none found"
      echo "warning: no licence file or licence field in $c" >&2
    fi
    # The Matter SDK, inside esp-matter.
    chip="$c/connectedhomeip/connectedhomeip"
    if [ -d "$chip" ]; then
      if grab "$chip" "$name/connectedhomeip"; then
        row "  connectedhomeip (Matter SDK)" "" Apache-2.0 "build/$name/connectedhomeip/"
      else
        row "  connectedhomeip (Matter SDK)" "" Apache-2.0 "LICENSE (the same Apache-2.0 text)"
      fi
    fi
  done
  # NOTICE files can sit below a component's top level.
  find "$MC" -mindepth 3 -maxdepth 6 -name 'NOTICE*' -type f 2>/dev/null |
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
