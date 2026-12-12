#!/usr/bin/env sh
set -eu
# MIT KEMAR normal-pinna SOFA distributed by the libmysofa project.
# Dataset license: see https://github.com/hoene/libmysofa/blob/main/tests/LICENSE.MIT_KEMAR_pinnae
ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
OUT=${1:-"$ROOT/assets/hrtf/MIT_KEMAR_normal_pinna.sofa"}
mkdir -p "$(dirname -- "$OUT")"
URL="https://github.com/hoene/libmysofa/raw/refs/heads/main/share/MIT_KEMAR_normal_pinna.sofa"
if command -v curl >/dev/null 2>&1; then
  curl --fail --location --retry 3 --output "$OUT" "$URL"
else
  wget -O "$OUT" "$URL"
fi
[ -s "$OUT" ] || { echo "Downloaded SOFA file is empty" >&2; exit 1; }
printf 'Downloaded MIT KEMAR SOFA: %s\n' "$OUT"
