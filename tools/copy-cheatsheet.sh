#!/bin/sh
# Copies the cheat sheet's PDF (tools/make-cheatsheet.sh) into a package folder. Without it a
# package is built anyway, with a warning, unless TWILL_REQUIRE_CHEATSHEET=1 (the release builds).
#
#     tools/copy-cheatsheet.sh <folder>
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
PDF="$ROOT/build/cheatsheet/Twill-Studio-Cheat-Sheet.pdf"
if [ -f "$PDF" ]; then
  cp "$PDF" "$1/"
elif [ "${TWILL_REQUIRE_CHEATSHEET:-0}" = 1 ]; then
  echo "$PDF is missing: run tools/make-cheatsheet.sh first" >&2
  exit 1
else
  echo "warning: no cheat sheet PDF (tools/make-cheatsheet.sh); packaging without it" >&2
fi
