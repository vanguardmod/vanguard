#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# rig-down.sh — stop the client and the rig's own server (by pidfile). Always run it
# when you are done: a forgotten client keeps rendering on the shared
# display and burns CPU (software GL).
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/testserver/rig-env.sh
. "$SCRIPT_DIR/rig-env.sh"

vg_kill_client
# Only the rig's own server (pidfile, see rig-env.sh); other dedicated
# servers on the machine keep running.
vg_kill_server
echo "rig down: own server=$(vg_server_pid || echo stopped) clients=$(pgrep -cx etl.x86_64 || true)"
