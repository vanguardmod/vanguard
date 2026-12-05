#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 VanguardMod Project Contributors
#
# This file is part of VanguardMod.
#
# smoke.sh — headless smoke test of the fun-mode map settings ("for
# mappers") in a real dedicated server: starts its OWN etlded on a
# private port with a throw-away fs_homepath and checks
#   - a sidecar maps/oasis.vgfun shipped inside a pk3 is read, rejected
#     lines are logged, the accepted values apply (vg_status) and the
#     operator's cvars are NOT written;
#   - vg_fun_mapsettings 0 ignores them at once, 1 brings them back;
#   - an operator change of one cvar during the map drops that map
#     setting (and only that one);
#   - worldspawn keys (fed through the engine's stock maps/<map>.ent
#     entity override, so no test map has to be compiled) are read, the
#     sidecar wins for the same key, "vg_fun" itself is refused;
#   - cup mode (vg_fun 0) ignores everything and says so;
#   - a map change to a map without settings leaves nothing behind.
#
# Not part of CI (needs a server build and the original WET assets);
# run by hand after changing the map settings:
#
#   tests/funmap/smoke.sh <etlded> <qagame.so> <mod-dir> <etmain-dir>
#
#   etlded     the dedicated server binary (ETLegacy 2.83.x)
#   qagame.so  the qagame module under test
#   mod-dir    a built mod directory (build/vanguard)
#   etmain-dir an etmain with the WET pak0-2.pk3
#
# Environment: PORT (default 27995, chosen not to collide with the
# usual 27960 and the other smoke tests), KEEP_WORK=1 keeps the temp
# dir. Only the server started here is ever stopped (by its PID).
# Exit code 0 = all checks passed.

set -euo pipefail

if [ $# -ne 4 ]; then
	sed -n '/^# smoke.sh/,/^# Exit code/p' "$0" | sed 's/^# \{0,1\}//'
	exit 2
fi
ETLDED="$(readlink -f "$1")"
QAGAME="$(readlink -f "$2")"
MODDIR="$(readlink -f "$3")"
ETMAIN="$(readlink -f "$4")"
PORT="${PORT:-27995}"
PASS="smoke$$"

if ss -lun 2>/dev/null | grep -q ":${PORT} "; then
	echo "port ${PORT} is in use; set PORT=... or stop that server" >&2
	exit 2
fi

WORK="$(mktemp -d)"
SRV_PID=""
stop_server() {
	if [ -n "${SRV_PID}" ] && kill -0 "${SRV_PID}" 2>/dev/null; then
		kill "${SRV_PID}" 2>/dev/null || true
		for _ in $(seq 1 20); do kill -0 "${SRV_PID}" 2>/dev/null || break; sleep 0.25; done
		kill -9 "${SRV_PID}" 2>/dev/null || true
	fi
	SRV_PID=""
}
cleanup() {
	stop_server
	if [ -n "${KEEP_WORK:-}" ]; then echo "work dir kept: ${WORK}"; else rm -rf "${WORK}"; fi
}
trap cleanup EXIT

FAILS=0
pass() { echo "PASS: $*"; }
fail() { echo "FAIL: $*"; FAILS=$((FAILS + 1)); }

rcon() {
	python3 - "${PORT}" "${PASS}" "$*" <<'EOF'
import socket, sys
port, pw, cmd = int(sys.argv[1]), sys.argv[2], sys.argv[3]
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.settimeout(1.0)
s.sendto(b"\xff\xff\xff\xffrcon " + pw.encode() + b" " + cmd.encode("latin1"), ("127.0.0.1", port))
out = []
try:
    while True:
        data, _ = s.recvfrom(65535)
        t = data[4:].decode("latin1")
        if t.startswith("print\n"):
            t = t[6:]
        out.append(t)
except socket.timeout:
    pass
sys.stdout.write("".join(out))
EOF
}
expect() { if printf '%s' "$1" | grep -Eq -- "$2"; then pass "$3"; else fail "$3"; printf '%s\n' "$1" | tail -n 15; fi; }
expect_not() { if printf '%s' "$1" | grep -Eq -- "$2"; then fail "$3"; printf '%s\n' "$1" | tail -n 15; else pass "$3"; fi; }

# --- private basepath: etmain + a mod dir whose qagame is the one under test
BASE="${WORK}/base"
HOME_="${WORK}/home"
mkdir -p "${BASE}/vanguard" "${HOME_}/vanguard/maps"
ln -s "${ETMAIN}" "${BASE}/etmain"
for e in "${MODDIR}"/*; do
	n="$(basename "$e")"
	case "$n" in
		qagame.mp.*|*.pk3) continue ;;
	esac
	ln -s "$e" "${BASE}/vanguard/$n"
done
ln -s "${QAGAME}" "${BASE}/vanguard/$(basename "${QAGAME}")"

# --- the sidecar, shipped the way a map author would: inside a pk3.
# Lines 5-7 must be rejected (master switch, operator switch, bad value).
mkdir -p "${WORK}/pk3/maps"
cat > "${WORK}/pk3/maps/oasis.vgfun" <<'EOF'
# smoke test sidecar for oasis
vg_fun_weaponwar sniper
vg_fun_gravity   400     // moon-ish
vg_fun_regen_health 5
vg_fun 1
vg_fun_mapsettings 0
vg_fun_knockback 2;quit
EOF
( cd "${WORK}/pk3" && python3 -c 'import zipfile; z=zipfile.ZipFile("../zz_oasis_vgfun.pk3","w"); z.write("maps/oasis.vgfun"); z.close()' )
cp "${WORK}/zz_oasis_vgfun.pk3" "${HOME_}/vanguard/"

cat > "${HOME_}/vanguard/smoke.cfg" <<EOF
set sv_hostname "vg funmap smoke"
set sv_maxclients 8
set g_gametype 2
set sv_pure 0
set bot_enable 0
set omnibot_enable 0
set g_warmup 5
EOF

# start_server <vg_fun> <map>
start_server() {
	: > "${WORK}/server.log"
	( cd "${BASE}" && exec "${ETLDED}" +set dedicated 1 +set net_port "${PORT}" \
		+set fs_basepath "${BASE}" +set fs_homepath "${HOME_}" +set fs_game vanguard \
		+set com_ansiColor 0 +set rconpassword "${PASS}" +exec smoke.cfg \
		+set vg_fun "$1" +map "$2" > "${WORK}/server.log" 2>&1 ) &
	SRV_PID=$!
	wait_map "$2"
}
# wait_map <map>: until rcon status reports that map.
wait_map() {
	local o
	for _ in $(seq 1 80); do
		o="$(rcon status)"
		if printf '%s' "$o" | grep -Eq "^map +: *$1"; then pass "server up on $1 (port ${PORT})"; return 0; fi
		sleep 0.5
	done
	fail "server up on $1 (port ${PORT})"
	tail -n 40 "${WORK}/server.log"
	exit 1
}

# ================= 1. fun mode, sidecar only =================
start_server 1 oasis
LOG="$(cat "${WORK}/server.log")"
expect "${LOG}" "VG_FunMap: map oasis settings applied for this map: vg_fun_weaponwar=sniper vg_fun_gravity=400 vg_fun_regen_health=5 \(from maps/oasis.vgfun\)" "sidecar from pk3 applied, one clear log line"
expect "${LOG}" "maps/oasis.vgfun line 5: \"vg_fun\" ignored: not a map-settable" "sidecar: vg_fun refused"
expect "${LOG}" "maps/oasis.vgfun line 6: \"vg_fun_mapsettings\" ignored: not a map-settable" "sidecar: vg_fun_mapsettings refused"
expect "${LOG}" "maps/oasis.vgfun line 7: \"vg_fun_knockback\" ignored: bad value" "sidecar: bad value refused"
expect_not "${LOG}" "whitelisted key .* is not a registered" "whitelist matches the registry"

R="$(rcon vg_status)"
expect "$R" "weapon war: sniper" "vg_status: weapon war active"
expect "$R" "gravity 400" "vg_status: gravity active"
expect "$R" "Map settings: +weapon war sniper, gravity 400, regen health 5 \(oasis\)" "vg_status: map settings line"
R="$(rcon vg_fun_weaponwar)"
expect "$R" "\"vg_fun_weaponwar\" is: *\"(\^7)?\"" "operator cvar vg_fun_weaponwar not written"
R="$(rcon vg_fun_gravity)"
expect "$R" "\"vg_fun_gravity\" is: *\"0(\^7)?\"" "operator cvar vg_fun_gravity not written"

# --- operator switch
rcon "vg_fun_mapsettings 0" > /dev/null
sleep 0.3
R="$(rcon vg_status)"
expect_not "$R" "weapon war: sniper" "mapsettings 0: weapon war gone"
expect "$R" "Map settings: +ignored \(vg_fun_mapsettings 0\)" "mapsettings 0: shown as ignored"
rcon "vg_fun_mapsettings 1" > /dev/null
sleep 0.3
R="$(rcon vg_status)"
expect "$R" "weapon war: sniper" "mapsettings 1: back"

# --- operator change of one cvar beats that one map setting only
rcon "vg_fun_gravity 900" > /dev/null
sleep 0.3
R="$(rcon vg_status)"
expect "$R" "gravity 900" "operator change wins (gravity 900)"
expect "$R" "Map settings: +weapon war sniper, regen health 5 \(oasis\)" "other map settings stay"
LOG="$(cat "${WORK}/server.log")"
expect "${LOG}" "VG_FunMap: vg_fun_gravity changed by the operator \(\"900\"\), map setting \"400\" no longer applies" "operator change logged"
# Undo the operator change: vg_fun_gravity is archived, and the later
# scenarios expect the default again.
rcon "vg_fun_gravity 0" > /dev/null
stop_server

# ================= 2. worldspawn keys (+ sidecar wins) =================
# Extract oasis' entity lump from pak0 and add our keys to the worldspawn;
# the engine loads maps/oasis.ent in place of the lump (stock feature).
python3 - "${ETMAIN}/pak0.pk3" "${HOME_}/vanguard/maps/oasis.ent" <<'EOF'
import struct, sys, zipfile
z = zipfile.ZipFile(sys.argv[1])
bsp = z.read("maps/oasis.bsp")
ofs, ln = struct.unpack_from("<ii", bsp, 8)          # lump 0 = entities
ents = bsp[ofs:ofs + ln].rstrip(b"\0").decode("latin1")
first = ents.index("{") + 1
keys = '\n"vg_fun_weaponwar" "panzer"\n"vg_fun_lowgrav" "0.5"\n"vg_fun" "1"\n"vg_fun_shove" "1 2"\n'
open(sys.argv[2], "w", encoding="latin1").write(ents[:first] + keys + ents[first:])
EOF
start_server 1 oasis
LOG="$(cat "${WORK}/server.log")"
expect "${LOG}" "Loaded entities from maps/oasis.ent" "engine used the .ent override"
expect "${LOG}" "worldspawn key \"vg_fun\" ignored: not a map-settable" "worldspawn: vg_fun refused"
expect "${LOG}" "worldspawn key \"vg_fun_shove\" ignored: bad value" "worldspawn: bad value refused"
expect "${LOG}" "settings applied for this map: vg_fun_weaponwar=sniper vg_fun_lowgrav=0.5 vg_fun_gravity=400 vg_fun_regen_health=5 \(from worldspawn \+ maps/oasis.vgfun\)" "worldspawn + sidecar, sidecar wins"
R="$(rcon vg_status)"
expect "$R" "low gravity x0.50" "worldspawn lowgrav active"
expect "$R" "gravity 400" "gravity base + lowgrav listed"
stop_server

# ================= 3. cup mode ignores everything =================
start_server 0 oasis
LOG="$(cat "${WORK}/server.log")"
expect "${LOG}" "VG_FunMap: map oasis suggests .* - ignored: cup mode \(vg_fun 0\)" "cup mode: ignored and logged"
R="$(rcon vg_status)"
expect "$R" "Active features: +\(none\)" "cup mode: nothing active"
expect_not "$R" "Map settings:" "cup mode: no map settings line"

# ================= 4. map change leaves nothing behind =================
rm -f "${HOME_}/vanguard/maps/oasis.ent"
rcon "vg_fun 1" > /dev/null
rcon "map battery" > /dev/null
wait_map battery
R="$(rcon vg_status)"
expect "$R" "Active features: +\(none\)" "battery: no fun features left over"
expect_not "$R" "Map settings:" "battery: no map settings"
stop_server

echo
if [ "${FAILS}" -eq 0 ]; then echo "ALL PASSED"; else echo "${FAILS} FAILED"; fi
[ "${FAILS}" -eq 0 ]
