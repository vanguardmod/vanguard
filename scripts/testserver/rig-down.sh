#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# rig-down.sh — stop the client and the server of the rig. Always run it
# when you are done: a forgotten client keeps rendering on the shared
# display and burns CPU (software GL).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

vg_kill_client
vg_kill_server
echo "rig down: server=$(pgrep -cx etlded.x86_64 || true) clients=$(pgrep -cx etl.x86_64 || true)"
