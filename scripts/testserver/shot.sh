#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# shot.sh <name> — screenshot of the whole rig display into
# $VG_SHOT_DIR/<name>.png.
#
# xwd grabs the X root window (works with software GL, where the
# engine's own screenshot command is slow); xwd2png.py converts it with
# the Python stdlib only, because the rig box has neither PIL nor
# ImageMagick.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

[ $# -eq 1 ] || { echo "usage: $0 <name>" >&2; exit 2; }
mkdir -p "$VG_SHOT_DIR"
tmp="$(mktemp --suffix=.xwd)"
trap 'rm -f "$tmp"' EXIT
xwd -root -display "$VG_DISPLAY" -out "$tmp"
python3 "$SCRIPT_DIR/xwd2png.py" "$tmp" "$VG_SHOT_DIR/$1.png"
echo "$VG_SHOT_DIR/$1.png"
